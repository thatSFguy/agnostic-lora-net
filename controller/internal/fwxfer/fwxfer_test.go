package fwxfer

import (
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"reticulum-lora-mesh/controller/internal/commander"
	"reticulum-lora-mesh/controller/internal/sign"
)

var tgtID = func() sign.NodeID { id, _ := sign.ParseNodeID("9828f51b1122334455667788990011aa"); return id }()

func TestParseStatus(t *testing.T) {
	st, ok := ParseStatus("[fwx] 9828F51B1122334455667788990011AA state=2 have=10/1712 missing=10+5,40+1700")
	if !ok || st.ID != "9828F51B1122334455667788990011AA" || st.State != 2 || st.Have != 10 || st.Total != 1712 ||
		len(st.Missing) != 2 || st.Missing[0] != (Range{10, 5}) || st.Missing[1] != (Range{40, 1700}) {
		t.Fatalf("%+v %v", st, ok)
	}
	st, ok = ParseStatus("[fwx] 9828f51b1122334455667788990011aa state=3 have=1712/1712 missing=")
	if !ok || st.State != 3 || len(st.Missing) != 0 || st.ID != "9828F51B1122334455667788990011AA" {
		t.Fatalf("%+v %v", st, ok)
	}
	for _, bad := range []string{
		"", "[fwx] image complete, hash ok: staged", "[fwx] 9828F51B state=2 have=1/2 missing=",
		"[fwx] 9828F51B1122334455667788990011AA state=x have=1/2 missing=",
		"[fwx] 9828F51B1122334455667788990011AA state=2 have=1-2 missing=",
		"[fwx] 9828F51B1122334455667788990011AA state=2 have=1/2 missing=3",
		"[fwx] 9828F51B1122334455667788990011AA have=1/2 missing=",
	} {
		if _, ok := ParseStatus(bad); ok {
			t.Errorf("accepted %q", bad)
		}
	}
}

func TestChunkLine(t *testing.T) {
	img := make([]byte, 192+3)
	for i := range img {
		img[i] = byte(i)
	}
	l := ChunkLine(tgtID, img, 1)
	if l != "fwsend 9828f51b1122334455667788990011aa 1 c0c1c2" {
		t.Fatalf("%s", l)
	}
	if Chunks(0) != 0 || Chunks(192) != 1 || Chunks(193) != 2 || Chunks(329000) != 1714 {
		t.Fatal("chunk count")
	}
}

// fakeTarget simulates the gateway console plus the remote node behind it.
type fakeTarget struct {
	t    *testing.T
	pub  ed25519.PublicKey
	emit func(string)

	mu         sync.Mutex
	size       int
	total      int
	hash       [sign.FwHashBytes]byte
	state      int
	have       map[int]bool
	dropped    map[int]bool
	busyEvery  int
	attempts   int
	lastCtr    uint32
	installed  [sign.FwHashBytes]byte
	didInstall bool
	manifests  int
	queries    int
	wrongTotal bool // report total+1 (a different image)
	badHash    bool // complete -> state 4 instead of 3
	ignoreMan  bool // never act on the manifest
	chunkLines []string
	sentChunks int
}

func (f *fakeTarget) Send(line string) error {
	f.mu.Lock()
	defer f.mu.Unlock()
	fs := strings.Fields(line)
	switch fs[0] {
	case "ctrlsend":
		raw, err := hex.DecodeString(fs[1])
		if err != nil {
			f.t.Errorf("bad hex in ctrlsend")
			return nil
		}
		c, err := sign.VerifyControl(raw, f.pub, f.lastCtr) // also enforces strictly rising counters
		if err != nil {
			f.t.Errorf("node would drop the command: %v", err)
			return nil
		}
		f.lastCtr = c.Counter
		if c.Cmd != sign.CmdSet || c.Target != tgtID {
			f.t.Errorf("unexpected command %+v", c)
		}
		switch c.Key {
		case sign.SetFw:
			f.manifests++
			if f.ignoreMan {
				return nil
			}
			f.size = int(c.Val[0]) | int(c.Val[1])<<8 | int(c.Val[2])<<16 | int(c.Val[3])<<24
			copy(f.hash[:], c.Val[4:])
			f.total = Chunks(f.size)
			f.have = map[int]bool{}
			f.state = StatePreparing
			f.emit(fmt.Sprintf("[ctrl] ack %s cmd=7 applied=8 provisional=0 counter=%d", tgtID.Hex(), c.Counter))
		case sign.SetFwGo:
			if f.state != StateStaged || string(c.Val[:sign.FwHashBytes]) != string(f.hash[:]) {
				f.t.Errorf("install of the wrong image or in state %d", f.state)
			}
			f.didInstall = true
			copy(f.installed[:], c.Val[:])
			f.emit(fmt.Sprintf("[ctrl] ack %s cmd=7 applied=9 provisional=0 counter=%d", tgtID.Hex(), c.Counter))
		default:
			f.t.Errorf("unexpected SET key %d", c.Key)
		}
	case "fwquery":
		f.queries++
		if f.state == StatePreparing && f.queries > 1 {
			f.state = StateReceiving // erase finishes after the first query
		}
		if f.state == StateReceiving && len(f.have) == f.total {
			f.state = StateStaged
			if f.badHash {
				f.state = StateBadHash
			}
		}
		var miss []string
		for i := 0; i < f.total && len(miss) < 24; {
			if f.have[i] {
				i++
				continue
			}
			j := i
			for j < f.total && !f.have[j] {
				j++
			}
			miss = append(miss, fmt.Sprintf("%d+%d", i, j-i))
			i = j
		}
		total := f.total
		if f.wrongTotal {
			total++
		}
		if f.state != StateReceiving {
			miss = nil
		}
		f.emit(fmt.Sprintf("[fwx] %s state=%d have=%d/%d missing=%s", strings.ToUpper(tgtID.Hex()), f.state,
			len(f.have), total, strings.Join(miss, ",")))
	case "fwsend":
		f.attempts++
		if f.busyEvery > 0 && f.attempts%f.busyEvery == 0 {
			f.emit("busy")
			return nil
		}
		idx, _ := strconv.Atoi(fs[2])
		f.chunkLines = append(f.chunkLines, line)
		f.sentChunks++
		if idx%5 == 0 && !f.dropped[idx] { // lost on the way, once
			f.dropped[idx] = true
		} else {
			f.have[idx] = true
		}
		f.emit("ok " + fs[2])
	}
	return nil
}

func newFake(t *testing.T, pub ed25519.PublicKey, emit func(string)) *fakeTarget {
	return &fakeTarget{t: t, pub: pub, emit: emit, dropped: map[int]bool{}, busyEvery: 4}
}

func fastCfg() Config {
	return Config{QueryWait: 150 * time.Millisecond, QueryTries: 2, ChunkWait: 150 * time.Millisecond,
		BusyDelay: time.Millisecond, IdleDelay: time.Millisecond, AckWait: 50 * time.Millisecond, ManifestIdle: 3}
}

func testImage(n int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte(i*13 + 5)
	}
	return b
}

type rig struct {
	cfg  Config
	fake *fakeTarget
	pub  ed25519.PublicKey
	ch   chan string
}

func newRig(t *testing.T, img []byte) *rig {
	pub, priv, _ := ed25519.GenerateKey(rand.Reader)
	ch := make(chan string, 4096)
	f := newFake(t, pub, func(l string) { ch <- l })
	var ctr uint32 = 1000
	cfg := fastCfg()
	cfg.Target, cfg.Image = tgtID, img
	cfg.Send, cfg.Lines = f.Send, ch
	cfg.Sign = func(key uint8, val [sign.SetValBytes]byte) (string, error) {
		ctr++
		return commander.Set(tgtID, key, val, ctr, priv)
	}
	return &rig{cfg: cfg, fake: f, pub: pub, ch: ch}
}

func TestRunStagesAndInstalls(t *testing.T) {
	img := testImage(192*40 + 77) // 41 chunks
	r := newRig(t, img)
	res, err := Run(context.Background(), r.cfg)
	if err != nil {
		t.Fatal(err)
	}
	f := r.fake
	if res.Chunks != 41 || len(f.have) != 41 || f.state != StateStaged {
		t.Fatalf("chunks=%d have=%d state=%d", res.Chunks, len(f.have), f.state)
	}
	if res.Rounds < 2 || res.Sent <= 41 {
		t.Fatalf("dropped chunks needed a second round: rounds=%d sent=%d", res.Rounds, res.Sent)
	}
	if !f.didInstall || !res.Installed || !res.InstallAck || f.installed != Digest(img) {
		t.Fatalf("install: did=%v res=%+v", f.didInstall, res)
	}
	if f.manifests != 1 {
		t.Fatalf("manifest sent %d times", f.manifests)
	}
	// the last chunk is the short one
	last := ""
	for _, l := range f.chunkLines {
		if strings.Contains(l, " 40 ") {
			last = l
		}
	}
	if last == "" || len(strings.Fields(last)[3]) != 77*2 {
		t.Fatalf("last chunk line %q", last)
	}
}

func TestRunNoInstall(t *testing.T) {
	r := newRig(t, testImage(192*6))
	r.cfg.NoInstall = true
	res, err := Run(context.Background(), r.cfg)
	if err != nil || res.Installed || r.fake.didInstall {
		t.Fatalf("err=%v res=%+v", err, res)
	}
	if r.fake.state != StateStaged {
		t.Fatal("not staged")
	}
}

func TestRunDifferentImageFails(t *testing.T) {
	r := newRig(t, testImage(192*6))
	r.fake.wrongTotal = true
	_, err := Run(context.Background(), r.cfg)
	if err == nil || !strings.Contains(err.Error(), "different image") {
		t.Fatalf("err=%v", err)
	}
	if r.fake.sentChunks != 0 {
		t.Fatal("chunks sent to a node holding another image")
	}
}

func TestRunBadHashFails(t *testing.T) {
	r := newRig(t, testImage(192*6))
	r.fake.badHash = true
	_, err := Run(context.Background(), r.cfg)
	if err == nil || !strings.Contains(err.Error(), "wrong hash") || r.fake.didInstall {
		t.Fatalf("err=%v install=%v", err, r.fake.didInstall)
	}
}

func TestRunNoAnswerFails(t *testing.T) {
	r := newRig(t, testImage(192*2))
	r.cfg.Send = func(string) error { return nil } // gateway never answers
	_, err := Run(context.Background(), r.cfg)
	if err == nil || !strings.Contains(err.Error(), "no status") {
		t.Fatalf("err=%v", err)
	}
}

func TestRunResendsManifestThenGivesUp(t *testing.T) {
	r := newRig(t, testImage(192*2))
	r.fake.ignoreMan = true
	r.cfg.QueryWait = 20 * time.Millisecond
	// the fake answers queries with idle state 0 forever
	_, err := Run(context.Background(), r.cfg)
	if err == nil || !strings.Contains(err.Error(), "manifest") {
		t.Fatalf("err=%v", err)
	}
	if r.fake.manifests != 4 { // first + 3 resends, each with a fresh counter (the fake checks)
		t.Fatalf("manifests=%d", r.fake.manifests)
	}
}

func TestRunStops(t *testing.T) {
	r := newRig(t, testImage(192*400))
	ctx, cancel := context.WithCancel(context.Background())
	n := 0
	inner := r.cfg.Send
	r.cfg.Send = func(l string) error {
		if strings.HasPrefix(l, "fwsend") {
			if n++; n == 10 {
				cancel()
			}
		}
		return inner(l)
	}
	_, err := Run(ctx, r.cfg)
	if err != context.Canceled {
		t.Fatalf("err=%v", err)
	}
}

func TestRunIgnoresOtherLines(t *testing.T) {
	// unrelated console noise and a stale status for another node must not confuse the loop
	r := newRig(t, testImage(192*3))
	ch := r.ch
	for i := 0; i < 20; i++ {
		ch <- "[RX] type=0 src=abc"
		ch <- "[fwx] 00000000000000000000000000000001 state=3 have=1/1 missing="
		ch <- "ok 99"
	}
	if _, err := Run(context.Background(), r.cfg); err != nil {
		t.Fatal(err)
	}
}

func TestManager(t *testing.T) {
	pub, priv, _ := ed25519.GenerateKey(rand.Reader)
	var m *Manager
	f := newFake(t, pub, func(l string) { m.Feed(l) })
	var cmu sync.Mutex
	var ctr uint32 = 500
	m = NewManager(f.Send, func(tg sign.NodeID, key uint8, val [sign.SetValBytes]byte) (string, error) {
		cmu.Lock()
		defer cmu.Unlock()
		ctr++
		return commander.Set(tg, key, val, ctr, priv)
	})
	m.timing = fastCfg()
	img := testImage(192*12 + 5)

	if m.Active() || m.Status().State != "idle" {
		t.Fatal("not idle at start")
	}
	if err := m.Start(sign.NodeID{}, img, false); err == nil {
		t.Fatal("zero target accepted")
	}
	if err := m.Start(tgtID, nil, false); err == nil {
		t.Fatal("empty image accepted")
	}
	if err := m.Start(tgtID, img, true); err != nil {
		t.Fatal(err)
	}
	if err := m.Start(tgtID, img, true); err == nil {
		t.Fatal("second concurrent transfer accepted")
	}
	deadline := time.Now().Add(5 * time.Second)
	for m.Active() && time.Now().Before(deadline) {
		time.Sleep(5 * time.Millisecond)
	}
	st := m.Status()
	if st.State != "done" || !st.Staged || st.Installed || !st.CanInstall || st.Have != st.Total || st.Total != 13 || len(st.Log) == 0 {
		t.Fatalf("%+v", st)
	}
	if err := m.Install(); err != nil {
		t.Fatal(err)
	}
	st = m.Status()
	if !st.Installed || !st.InstallAck || st.CanInstall || !f.didInstall {
		t.Fatalf("%+v", st)
	}
	if err := m.Install(); err == nil {
		t.Fatal("second install accepted")
	}
}

func TestManagerStop(t *testing.T) {
	pub, priv, _ := ed25519.GenerateKey(rand.Reader)
	var m *Manager
	f := newFake(t, pub, func(l string) { m.Feed(l) })
	m = NewManager(f.Send, func(tg sign.NodeID, key uint8, val [sign.SetValBytes]byte) (string, error) {
		return commander.Set(tg, key, val, uint32(time.Now().UnixNano()/1000), priv)
	})
	m.timing = fastCfg()
	if err := m.Start(tgtID, testImage(192*3000%393216), false); err != nil {
		t.Fatal(err)
	}
	time.Sleep(30 * time.Millisecond)
	m.Stop()
	if m.Active() || m.Status().State != "stopped" {
		t.Fatalf("%+v", m.Status())
	}
	if !IsChunkNoise("ok 12") || !IsChunkNoise("busy") || IsChunkNoise("[fwx] x") {
		t.Fatal("noise filter")
	}
}

// A write that fails for a while (serial port away) must not end the transfer.
func TestSendRetriesWhileGatewayIsAway(t *testing.T) {
	fails := 3
	var got []string
	r := &runner{ctx: context.Background(), c: &Config{
		Send: func(l string) error {
			if fails > 0 {
				fails--
				return fmt.Errorf("input/output error")
			}
			got = append(got, l)
			return nil
		},
		SendRetry: time.Millisecond, SendPatience: time.Second,
	}}
	r.c.defaults()
	if err := r.send("fwquery x"); err != nil || len(got) != 1 {
		t.Fatalf("send after retries: err=%v got=%v", err, got)
	}
	r.c.Send = func(string) error { return fmt.Errorf("gone") }
	r.c.SendPatience = 5 * time.Millisecond
	if err := r.send("x"); err == nil {
		t.Fatal("send must give up when the patience runs out")
	}
}
