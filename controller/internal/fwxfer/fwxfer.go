// Package fwxfer sends a firmware image to a node over the mesh through the console of the
// gateway node on USB. It is a port of scripts/fw_send.py (see lib/mesh/fwxfer.h for the
// messages): a signed manifest, chunks pushed one at a time, the target asked what it still
// misses until it reports the image staged, then an optional signed install.
//
// Run is independent of the transport: it needs a way to write console lines and a channel
// of the lines the gateway prints. The dashboard's Manager feeds that channel from the
// controller's single serial reader; the fwsend command hands it the source's own channel.
package fwxfer

import (
	"context"
	"errors"
	"fmt"
	"regexp"
	"strconv"
	"strings"
	"time"

	"reticulum-lora-mesh/controller/internal/blake2b"
	"reticulum-lora-mesh/controller/internal/sign"
)

// Target states reported by [fwx] status lines (lib/mesh/fwxfer.h FwxState).
const (
	StateIdle      = 0
	StatePreparing = 1 // erasing the slot
	StateReceiving = 2
	StateStaged    = 3 // complete, hash verified
	StateBadHash   = 4 // complete, hash does not match
)

// Range is a run of missing chunks.
type Range struct{ Start, Count int }

// TargetStatus is one parsed `[fwx]` line.
type TargetStatus struct {
	ID      string // upper-case 32 hex
	State   int
	Have    int
	Total   int
	Missing []Range
}

var reFwx = regexp.MustCompile(`^\[fwx\] ([0-9A-Fa-f]{32}) (.*)$`)

// ParseStatus parses `[fwx] <ID> state=<n> have=<h>/<t> missing=<s>+<c>,...`.
func ParseStatus(line string) (TargetStatus, bool) {
	m := reFwx.FindStringSubmatch(strings.TrimSpace(line))
	if m == nil {
		return TargetStatus{}, false
	}
	st := TargetStatus{ID: strings.ToUpper(m[1])}
	var gotState, gotHave bool
	for _, f := range strings.Fields(m[2]) {
		k, v, ok := strings.Cut(f, "=")
		if !ok {
			continue
		}
		switch k {
		case "state":
			n, err := strconv.Atoi(v)
			if err != nil {
				return TargetStatus{}, false
			}
			st.State, gotState = n, true
		case "have":
			h, t, ok := strings.Cut(v, "/")
			hn, e1 := strconv.Atoi(h)
			tn, e2 := strconv.Atoi(t)
			if !ok || e1 != nil || e2 != nil {
				return TargetStatus{}, false
			}
			st.Have, st.Total, gotHave = hn, tn, true
		case "missing":
			for _, r := range strings.Split(v, ",") {
				if r == "" {
					continue
				}
				a, b, ok := strings.Cut(r, "+")
				s, e1 := strconv.Atoi(a)
				c, e2 := strconv.Atoi(b)
				if !ok || e1 != nil || e2 != nil || s < 0 || c < 0 {
					return TargetStatus{}, false
				}
				st.Missing = append(st.Missing, Range{s, c})
			}
		}
	}
	return st, gotState && gotHave
}

// Signer returns the `ctrlsend <hex>` console line for a signed SET to the target. It owns
// the replay counter: every call must use a fresh one.
type Signer func(key uint8, val [sign.SetValBytes]byte) (string, error)

// Progress is a snapshot handed to Config.OnProgress.
type Progress struct {
	Phase       string // manifest | query | wait | sending | install | done
	TargetState int
	Have, Total int
	Sent        int // chunks sent so far (including repeats)
	Rounds      int
	Message     string
}

// Config describes one transfer.
type Config struct {
	Target     sign.NodeID
	Image      []byte
	NoInstall  bool
	Send       func(line string) error // write one console line
	Lines      <-chan string           // console lines read back from the gateway
	Sign       Signer
	OnProgress func(Progress)
	Logf       func(format string, a ...any)

	// Timing; zero values take the defaults below (tests shrink them).
	QueryWait    time.Duration // per query attempt (default 12 s)
	QueryTries   int           // default 8
	ChunkWait    time.Duration // wait for ok/busy (default 3 s)
	BusyDelay    time.Duration // pause before resending after busy (default 60 ms)
	IdleDelay    time.Duration // pause while the target is idle/erasing (default 3 s)
	AckWait      time.Duration // wait for the manifest/install ack (default 4 s / 8 s)
	ManifestIdle int           // consecutive idle answers before the manifest is resent (default 5)
	SendPatience time.Duration // how long a failing write is retried, e.g. while the serial port is away (default 10 min)
	SendRetry    time.Duration // pause between those retries (default 1 s)
}

// Result summarises a finished transfer.
type Result struct {
	Digest     [sign.FwHashBytes]byte
	Chunks     int
	Sent       int
	Rounds     int
	Elapsed    time.Duration
	Installed  bool // install command sent
	InstallAck bool
}

func (c *Config) defaults() {
	if c.QueryWait == 0 {
		c.QueryWait = 12 * time.Second
	}
	if c.QueryTries == 0 {
		c.QueryTries = 8
	}
	if c.ChunkWait == 0 {
		c.ChunkWait = 3 * time.Second
	}
	if c.BusyDelay == 0 {
		c.BusyDelay = 60 * time.Millisecond
	}
	if c.IdleDelay == 0 {
		c.IdleDelay = 3 * time.Second
	}
	if c.AckWait == 0 {
		c.AckWait = 4 * time.Second
	}
	if c.ManifestIdle == 0 {
		c.ManifestIdle = 5
	}
	if c.SendPatience == 0 {
		c.SendPatience = 10 * time.Minute
	}
	if c.SendRetry == 0 {
		c.SendRetry = time.Second
	}
	if c.Logf == nil {
		c.Logf = func(string, ...any) {}
	}
	if c.OnProgress == nil {
		c.OnProgress = func(Progress) {}
	}
}

// Digest is the manifest hash of an image.
func Digest(img []byte) [sign.FwHashBytes]byte { return blake2b.Sum224(img) }

// Chunks is the number of 192-byte chunks in an image of n bytes.
func Chunks(n int) int { return (n + sign.FwChunk - 1) / sign.FwChunk }

// ChunkLine is the console line that sends one chunk.
func ChunkLine(target sign.NodeID, img []byte, idx int) string {
	lo := idx * sign.FwChunk
	hi := lo + sign.FwChunk
	if hi > len(img) {
		hi = len(img)
	}
	return fmt.Sprintf("fwsend %s %d %x", target.Hex(), idx, img[lo:hi])
}

type runner struct {
	ctx context.Context
	c   *Config
	p   Progress
}

// wait reads gateway lines until match returns true, the timeout passes, or ctx ends.
func (r *runner) wait(d time.Duration, match func(string) bool) (string, bool, error) {
	t := time.NewTimer(d)
	defer t.Stop()
	for {
		select {
		case <-r.ctx.Done():
			return "", false, r.ctx.Err()
		case <-t.C:
			return "", false, nil
		case l, ok := <-r.c.Lines:
			if !ok {
				return "", false, errors.New("gateway console closed")
			}
			if match != nil && match(strings.TrimSpace(l)) {
				return l, true, nil
			}
		}
	}
}

// send writes one console line. A write error (the serial port dropped, the gateway is
// restarting) does not end the transfer: it is retried until SendPatience runs out, since
// the target keeps what it has and the next query shows what to send.
func (r *runner) send(line string) error {
	var deadline time.Time
	for {
		err := r.c.Send(line)
		if err == nil {
			if !deadline.IsZero() {
				r.c.Logf("gateway is back, continuing")
			}
			return nil
		}
		if deadline.IsZero() {
			deadline = time.Now().Add(r.c.SendPatience)
			r.c.Logf("cannot write to the gateway (%v); retrying for up to %s", err, r.c.SendPatience)
		} else if time.Now().After(deadline) {
			return fmt.Errorf("gateway unreachable for %s: %w", r.c.SendPatience, err)
		}
		select {
		case <-r.ctx.Done():
			return r.ctx.Err()
		case <-time.After(r.c.SendRetry):
		}
	}
}

func (r *runner) report(phase, msg string) {
	r.p.Phase, r.p.Message = phase, msg
	r.c.OnProgress(r.p)
}

func (r *runner) ackMatcher(applied int) func(string) bool {
	id := strings.ToLower(r.c.Target.Hex())
	return func(l string) bool {
		if strings.HasPrefix(l, "usage: ctrlsend") {
			return true // gateway refused the blob; surfaced by the caller
		}
		f := strings.Fields(l)
		return len(f) >= 5 && f[0] == "[ctrl]" && f[1] == "ack" && strings.ToLower(f[2]) == id &&
			f[3] == "cmd="+strconv.Itoa(sign.CmdSet) && f[4] == "applied="+strconv.Itoa(applied)
	}
}

// sendSigned sends a signed SET and waits for its ack. A missing ack is not an error (the
// ack travels the mesh back and can be lost); a gateway refusal is.
func (r *runner) sendSigned(key uint8, val [sign.SetValBytes]byte, wait time.Duration) (acked bool, err error) {
	line, err := r.c.Sign(key, val)
	if err != nil {
		return false, err
	}
	if err := r.send(line); err != nil {
		return false, err
	}
	l, ok, err := r.wait(wait, r.ackMatcher(int(key)))
	if err != nil || !ok {
		return false, err
	}
	if strings.HasPrefix(strings.TrimSpace(l), "usage: ctrlsend") {
		return false, errors.New("gateway refused the command: " + strings.TrimSpace(l))
	}
	return true, nil
}

func (r *runner) query() (TargetStatus, error) {
	id := strings.ToUpper(r.c.Target.Hex())
	for try := 1; try <= r.c.QueryTries; try++ {
		if err := r.send("fwquery " + r.c.Target.Hex()); err != nil {
			return TargetStatus{}, err
		}
		l, ok, err := r.wait(r.c.QueryWait, func(l string) bool {
			st, ok := ParseStatus(l)
			return ok && st.ID == id
		})
		if err != nil {
			return TargetStatus{}, err
		}
		if ok {
			st, _ := ParseStatus(l)
			return st, nil
		}
		r.c.Logf("no status from the target (try %d/%d)", try, r.c.QueryTries)
	}
	return TargetStatus{}, errors.New("no status from the target")
}

// sendChunk sends one chunk until the gateway says ok (retrying on busy or silence).
func (r *runner) sendChunk(idx int) error {
	line := ChunkLine(r.c.Target, r.c.Image, idx)
	want := "ok " + strconv.Itoa(idx)
	for {
		if err := r.send(line); err != nil {
			return err
		}
		l, ok, err := r.wait(r.c.ChunkWait, func(l string) bool { return l == want || l == "busy" })
		if err != nil {
			return err
		}
		if ok && strings.TrimSpace(l) == want {
			return nil
		}
		// busy or no reply: pause, then send the same chunk again.
		if _, _, err := r.wait(r.c.BusyDelay, nil); err != nil {
			return err
		}
	}
}

// Run performs the whole transfer. It returns ctx's error if stopped.
func Run(ctx context.Context, cfg Config) (Result, error) {
	cfg.defaults()
	img := cfg.Image
	var res Result
	if len(img) == 0 || len(img) > sign.FwMaxImage {
		return res, fmt.Errorf("image must be 1..%d bytes, got %d", sign.FwMaxImage, len(img))
	}
	if cfg.Target.IsZero() || cfg.Send == nil || cfg.Lines == nil || cfg.Sign == nil {
		return res, errors.New("fwxfer: incomplete config")
	}
	res.Digest = Digest(img)
	res.Chunks = Chunks(len(img))
	manifest, err := sign.SetFwValue(len(img), res.Digest)
	if err != nil {
		return res, err
	}
	r := &runner{ctx: ctx, c: &cfg}
	r.p.Total = res.Chunks
	t0 := time.Now()
	cfg.Logf("image %d bytes, %d chunks, blake2b-224 %x", len(img), res.Chunks, res.Digest)

	r.report("manifest", "sending the signed manifest")
	if acked, err := r.sendSigned(sign.SetFw, manifest, cfg.AckWait); err != nil {
		return res, err
	} else if acked {
		cfg.Logf("manifest acked")
	} else {
		cfg.Logf("manifest sent (no ack seen yet)")
	}

	idle, resends := 0, 0
	for {
		r.report("query", "asking the target what it has")
		st, err := r.query()
		if err != nil {
			return res, err
		}
		r.p.TargetState, r.p.Have = st.State, st.Have
		cfg.Logf("target state %d, has %d/%d, sent %d", st.State, st.Have, st.Total, r.p.Sent)
		switch st.State {
		case StateStaged:
			res.Sent, res.Rounds, res.Elapsed = r.p.Sent, r.p.Rounds, time.Since(t0)
			r.report("staged", "image staged on the target, hash verified")
			if cfg.NoInstall {
				return res, nil
			}
			return res, r.install(&res)
		case StateBadHash:
			return res, errors.New("the target has a complete image with the wrong hash; start again to restart it")
		case StateIdle, StatePreparing:
			if st.State == StateIdle {
				idle++
				if idle >= cfg.ManifestIdle {
					if resends >= 3 {
						return res, errors.New("the target ignores the manifest (is it provisioned with this controller key?)")
					}
					resends++
					idle = 0
					cfg.Logf("target still idle, resending the manifest")
					if _, err := r.sendSigned(sign.SetFw, manifest, cfg.AckWait); err != nil {
						return res, err
					}
				}
			}
			r.report("wait", "target is preparing (erasing its slot)")
			if _, _, err := r.wait(cfg.IdleDelay, nil); err != nil {
				return res, err
			}
			continue
		}
		idle = 0
		if st.Total != res.Chunks {
			return res, fmt.Errorf("the target is receiving a different image (%d chunks there, %d here)", st.Total, res.Chunks)
		}
		r.p.Rounds++
		before := r.p.Sent
		for _, rg := range st.Missing {
			for idx := rg.Start; idx < rg.Start+rg.Count && idx < res.Chunks; idx++ {
				r.report("sending", fmt.Sprintf("chunk %d", idx))
				if err := r.sendChunk(idx); err != nil {
					return res, err
				}
				r.p.Sent++
				if r.p.Have < res.Chunks { // optimistic until the next query corrects it
					r.p.Have++
				}
			}
		}
		if r.p.Sent == before { // receiving, but nothing listed as missing yet: give it a moment
			if _, _, err := r.wait(cfg.IdleDelay, nil); err != nil {
				return res, err
			}
		}
	}
}

func (r *runner) install(res *Result) error {
	r.report("install", "sending the signed install command")
	acked, err := r.sendSigned(sign.SetFwGo, sign.SetFwGoValue(res.Digest), 2*r.c.AckWait)
	if err != nil {
		return err
	}
	res.Installed, res.InstallAck = true, acked
	r.report("done", "install command sent")
	return nil
}
