package httpd

import (
	"crypto/ed25519"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"

	"reticulum-lora-mesh/controller/internal/ingest"
	"reticulum-lora-mesh/controller/internal/keystore"
	"reticulum-lora-mesh/controller/internal/sign"
	"reticulum-lora-mesh/controller/internal/topo"
)

func TestServe(t *testing.T) {
	g := topo.New()
	g.Apply(ingest.Event{Kind: ingest.KindInfoHeader, ID: "GW000001"}, time.Now())

	var sent []string
	s := New(g, nil, func(line string) error { sent = append(sent, line); return nil }, "", "")

	h := s.Handler()

	// "/" serves the dashboard HTML.
	rr := httptest.NewRecorder()
	h.ServeHTTP(rr, httptest.NewRequest("GET", "/", nil))
	if rr.Code != 200 || !strings.Contains(rr.Body.String(), "AGN Controller") {
		t.Fatalf("/ -> %d, body has dashboard: %v", rr.Code, strings.Contains(rr.Body.String(), "AGN Controller"))
	}
	if !strings.Contains(rr.Body.String(), `<link rel="icon"`) {
		t.Fatal("the dashboard has no icon")
	}

	// "/api/state" serves the snapshot.
	rr2 := httptest.NewRecorder()
	h.ServeHTTP(rr2, httptest.NewRequest("GET", "/api/state", nil))
	if rr2.Code != 200 {
		t.Fatalf("/api/state -> %d", rr2.Code)
	}
	var st stateJSON
	if err := json.Unmarshal(rr2.Body.Bytes(), &st); err != nil {
		t.Fatal(err)
	}
	if st.Snapshot.Gateway != "GW000001" {
		t.Fatalf("gateway=%q", st.Snapshot.Gateway)
	}
}

func TestCmdAPI(t *testing.T) {
	var sent []string
	s := New(topo.New(), nil, func(l string) error { sent = append(sent, l); return nil }, "", "")
	h := s.Handler()

	// raw console line needs no key -> sent through.
	rr := httptest.NewRecorder()
	h.ServeHTTP(rr, httptest.NewRequest("POST", "/api/cmd", strings.NewReader(`{"action":"raw","line":"info"}`)))
	var resp map[string]any
	_ = json.Unmarshal(rr.Body.Bytes(), &resp)
	if resp["ok"] != true || len(sent) != 1 || sent[0] != "info" {
		t.Fatalf("raw cmd: ok=%v sent=%v", resp["ok"], sent)
	}

	// block needs a key -> rejected cleanly when there's none.
	rr2 := httptest.NewRecorder()
	h.ServeHTTP(rr2, httptest.NewRequest("POST", "/api/cmd", strings.NewReader(`{"action":"block","node":"AABBCCDD","victim":"11223344"}`)))
	var resp2 map[string]any
	_ = json.Unmarshal(rr2.Body.Bytes(), &resp2)
	if resp2["ok"] != false {
		t.Fatalf("block without key should fail, got %v", resp2)
	}
}

// The membership gate must reject a command to an unapproved node BEFORE advancing the
// replay counter (no counter burn on reject), and accept once the pubkey is approved.
func TestCmdACLGate(t *testing.T) {
	ks, err := keystore.Mint(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	g := topo.New()
	g.SetAllowFunc(ks.IsAllowed) // ACL now configured -> gate is live
	const id = "9828F51B1122334455667788990011AA"
	pub := strings.Repeat("AB", 32) // 64-hex pubkey
	g.Apply(ingest.Event{Kind: ingest.KindIdentity, ID: id, Pub: pub, SigOK: true}, time.Now())

	var sent []string
	s := New(g, ks, func(l string) error { sent = append(sent, l); return nil }, "", "")
	h := s.Handler()
	post := func(body string) map[string]any {
		rr := httptest.NewRecorder()
		h.ServeHTTP(rr, httptest.NewRequest("POST", "/api/cmd", strings.NewReader(body)))
		var resp map[string]any
		_ = json.Unmarshal(rr.Body.Bytes(), &resp)
		return resp
	}
	counter := func() uint32 { _, _, c, _ := ks.Export(); return c }

	// Verified but NOT approved -> rejected, counter unchanged, nothing sent.
	c0 := counter()
	if r := post(`{"action":"power","node":"` + id + `","dbm":14}`); r["ok"] != false {
		t.Fatalf("unapproved node: expected reject, got %v", r)
	}
	if counter() != c0 {
		t.Fatalf("counter advanced on a rejected command: %d -> %d", c0, counter())
	}
	if len(sent) != 0 {
		t.Fatalf("rejected command should send nothing, sent %v", sent)
	}

	// Approve the pubkey via /api/acl, then the same command must go through.
	rr := httptest.NewRecorder()
	h.ServeHTTP(rr, httptest.NewRequest("POST", "/api/acl", strings.NewReader(`{"action":"approve","pub":"`+pub+`"}`)))
	var aclResp map[string]any
	_ = json.Unmarshal(rr.Body.Bytes(), &aclResp)
	if aclResp["ok"] != true {
		t.Fatalf("approve failed: %v", aclResp)
	}
	if r := post(`{"action":"power","node":"` + id + `","dbm":14}`); r["ok"] != true {
		t.Fatalf("approved node: expected accept, got %v", r)
	}
	if counter() == c0 {
		t.Fatal("counter should advance after an accepted command")
	}
	if len(sent) != 1 || !strings.HasPrefix(sent[0], "ctrlsend ") {
		t.Fatalf("approved command should send one ctrlsend, sent %v", sent)
	}
}

// A network retune is tracked server-side: the send is recorded, the node's ACK (matched on
// cmd=6 + counter) is latched, and the gateway step is refused until every remote node has
// ACKed the same PHY — unless explicitly forced.
func TestRetuneTrackingAndGatewayGate(t *testing.T) {
	ks, err := keystore.Mint(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	g := topo.New()
	g.Apply(ingest.Event{Kind: ingest.KindInfoHeader, ID: "36C67CE5F7240229FD414B8115A0247E"}, time.Now())
	const id = "FE94E184243CE79DC2C2C622EECFBECB"
	g.Apply(ingest.Event{Kind: ingest.KindIdentity, ID: id, Pub: strings.Repeat("AB", 32), SigOK: true}, time.Now())

	var sent []string
	s := New(g, ks, func(l string) error { sent = append(sent, l); return nil }, "", "")
	h := s.Handler()
	post := func(body string) map[string]any {
		rr := httptest.NewRecorder()
		h.ServeHTTP(rr, httptest.NewRequest("POST", "/api/cmd", strings.NewReader(body)))
		var resp map[string]any
		_ = json.Unmarshal(rr.Body.Bytes(), &resp)
		return resp
	}
	const phy = `"freq_hz":906625000,"bw_hz":62500,"sf":7,"cr":5,"sync":77,"preamble":16`

	// Gateway first, nothing ACKed -> refused, nothing sent.
	if r := post(`{"action":"gwretune",` + phy + `}`); r["ok"] != false {
		t.Fatalf("gateway retune before any ACK: expected refusal, got %v", r)
	}
	if len(sent) != 0 {
		t.Fatalf("refused gateway retune sent %v", sent)
	}

	// Remote retune -> recorded with its counter, no ACK yet.
	if r := post(`{"action":"retune","node":"` + id + `",` + phy + `}`); r["ok"] != true {
		t.Fatalf("remote retune: %v", r)
	}
	rec, ok := s.retuneSnapshot()[id]
	if !ok || rec.Ack != nil || rec.Phy.SF != 7 || rec.Phy.BwHz != 62500 {
		t.Fatalf("retune not recorded as pending: %+v ok=%v", rec, ok)
	}

	// An ACK for another command or a stale counter must not count.
	s.Console(fmt.Sprintf("[ctrl] ack %s cmd=1 applied=11 provisional=0 counter=%d", id, rec.Ctr))
	s.Console(fmt.Sprintf("[ctrl] ack %s cmd=6 applied=1 provisional=0 counter=%d", id, rec.Ctr-1))
	if s.retuneSnapshot()[id].Ack != nil {
		t.Fatal("unrelated ACK was latched as the retune ACK")
	}
	if r := post(`{"action":"gwretune",` + phy + `}`); r["ok"] != false {
		t.Fatalf("gateway retune with node un-ACKed: expected refusal, got %v", r)
	}

	// The real ACK is latched (and survives the console ring scrolling past it).
	s.Console(fmt.Sprintf("[ctrl] ack %s cmd=6 applied=1 provisional=0 counter=%d", id, rec.Ctr))
	for i := 0; i < maxConsole+5; i++ {
		s.Console("[hb] filler")
	}
	if a := s.retuneSnapshot()[id].Ack; a == nil || *a != 1 {
		t.Fatalf("retune ACK not latched: %v", a)
	}

	// A different PHY than the one ACKed is still refused...
	if r := post(`{"action":"gwretune","freq_hz":906625000,"bw_hz":125000,"sf":7,"cr":5,"sync":77,"preamble":16}`); r["ok"] != false {
		t.Fatalf("gateway retune to an un-ACKed PHY: expected refusal, got %v", r)
	}
	// ...the ACKed one goes through, as console rf commands ending in apply.
	sent = nil
	if r := post(`{"action":"gwretune",` + phy + `}`); r["ok"] != true {
		t.Fatalf("gateway retune after ACK: %v", r)
	}
	want := []string{"rf freq 906625000", "rf bw 62.5", "rf sf 7", "rf cr 5", "rf sync 0x4D", "rf preamble 16", "rf apply", "rf show"}
	if strings.Join(sent, "|") != strings.Join(want, "|") {
		t.Fatalf("gateway retune lines:\n got %v\nwant %v", sent, want)
	}

}

// A gateway that refuses the ctrlsend (old firmware) marks the retune failed, not "awaiting ACK".
func TestRetuneRefusedByGateway(t *testing.T) {
	g := topo.New()
	g.Apply(ingest.Event{Kind: ingest.KindInfoHeader, ID: "36C67CE5F7240229FD414B8115A0247E"}, time.Now())
	s := New(g, nil, func(string) error { return nil }, "", "")
	const id = "A4473FC3984914F27C0E10D43CD7A6A1"
	s.retuneSent(id, phyJSON{FreqHz: 906625000, BwHz: 62500, SF: 7, CR: 5, Sync: 0x4D, Preamble: 16}, 42)
	s.Console("usage: ctrlsend <150 or 158 hex chars>")
	r := s.retuneSnapshot()[id]
	if r.Err == "" || r.Ack != nil {
		t.Fatalf("refused retune not marked failed: %+v", r)
	}
}

func TestGatewayRetuneForce(t *testing.T) {
	g := topo.New()
	g.Apply(ingest.Event{Kind: ingest.KindInfoHeader, ID: "36C67CE5F7240229FD414B8115A0247E"}, time.Now())
	g.Apply(ingest.Event{Kind: ingest.KindIdentity, ID: "A4473FC3984914F27C0E10D43CD7A6A1", Pub: strings.Repeat("CD", 32), SigOK: true}, time.Now())
	var sent []string
	s := New(g, nil, func(l string) error { sent = append(sent, l); return nil }, "", "")
	if _, err := s.issue(cmdReq{Action: "gwretune", FreqHz: 906625000, BwHz: 250000, SF: 9, CR: 5, Sync: 0x4D, Preamble: 16, Force: true}); err != nil {
		t.Fatalf("forced gateway retune: %v", err)
	}
	if len(sent) != 8 || sent[1] != "rf bw 250" {
		t.Fatalf("forced gateway retune sent %v", sent)
	}
}

// CTRL_SET over the HTTP API: each setting builds a verifiable signed command with the right
// key/value, a bad value is refused WITHOUT burning a counter, and key rotation needs an
// explicit confirmation.
// The dashboard's copy must be the set-up page's: both turn positions into the same cells.
func TestSixcellCopy(t *testing.T) {
	want, err := os.ReadFile("../../../web/sixcell.js")
	if err != nil || string(want) != string(sixcellJS) {
		t.Fatalf("sixcell.js differs from web/sixcell.js (%v)", err)
	}
}

func TestSetAPI(t *testing.T) {
	ks, err := keystore.Mint(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	g := topo.New()
	var sent []string
	s := New(g, ks, func(l string) error { sent = append(sent, l); return nil }, "", "")
	h := s.Handler()
	post := func(body string) map[string]any {
		rr := httptest.NewRecorder()
		h.ServeHTTP(rr, httptest.NewRequest("POST", "/api/cmd", strings.NewReader(body)))
		var resp map[string]any
		_ = json.Unmarshal(rr.Body.Bytes(), &resp)
		return resp
	}
	counter := func() uint32 { _, _, c, _ := ks.Export(); return c }
	const id = "9828F51B1122334455667788990011AA"
	pubRaw, _ := hex.DecodeString(ks.PubHex())
	pub := ed25519.PublicKey(pubRaw)
	last := func() sign.Command {
		t.Helper()
		raw, err := hex.DecodeString(strings.TrimPrefix(sent[len(sent)-1], "ctrlsend "))
		if err != nil {
			t.Fatal(err)
		}
		c, err := sign.VerifyControl(raw, pub, 0)
		if err != nil {
			t.Fatalf("sent SET does not verify: %v", err)
		}
		return c
	}
	n := 0
	ok := func(body string, key uint8, v0, v1 byte) {
		t.Helper()
		if r := post(body); r["ok"] != true {
			t.Fatalf("%s: %v", body, r)
		}
		n++
		if len(sent) != n {
			t.Fatalf("%s: sent %d lines, want %d", body, len(sent), n)
		}
		c := last()
		if c.Cmd != sign.CmdSet || c.Key != key || c.Val[0] != v0 || c.Val[1] != v1 || c.Target.Hex() != strings.ToLower(id) {
			t.Fatalf("%s: decoded %+v", body, c)
		}
	}
	pre := `{"action":"set","node":"` + id + `",`
	ok(pre+`"setting":"reboot"}`, sign.SetReboot, 0, 0)
	ok(pre+`"setting":"name","name":"Ridge"}`, sign.SetName, 'R', 'i')
	ok(pre+`"setting":"beacon","seconds":300}`, sign.SetBeacon, 0x2C, 0x01)
	ok(pre+`"setting":"sleep","on":false}`, sign.SetSleep, 0, 0)
	ok(pre+`"setting":"lowbatt","cut_mv":3300,"resume_mv":3700}`, sign.SetLowBatt, 0xE4, 0x0C)
	if c := last(); c.Val[2] != 0x74 || c.Val[3] != 0x0E {
		t.Fatalf("resume bytes: %v", c.Val[:4])
	}

	ok(pre+`"setting":"location","cell":"G22RD5"}`, sign.SetLoc, 0x80, 0x85)
	ok(pre+`"setting":"location","cell":""}`, sign.SetLoc, 0, 0)

	// Refusals: nothing sent, counter not advanced.
	c0, sentN := counter(), len(sent)
	for _, bad := range []string{
		`"setting":"beacon","seconds":3}`,
		`"setting":"name","name":"this name is far too long"}`,
		`"setting":"lowbatt","cut_mv":2000}`,
		`"setting":"location","cell":"37.8,-122.4"}`,
		`"setting":"bogus"}`,
		`"setting":"ctrlkey","new_key":"` + strings.Repeat("11", 32) + `"}`,                      // no confirmation
		`"setting":"ctrlkey","confirm_rekey":true,"new_key":"1234"}`,                             // short key
		`"setting":"ctrlkey","confirm_rekey":true,"new_key":"` + strings.Repeat("00", 32) + `"}`, // all-zero
	} {
		if r := post(pre + bad); r["ok"] != false {
			t.Fatalf("expected refusal for %s, got %v", bad, r)
		}
	}
	if counter() != c0 || len(sent) != sentN {
		t.Fatalf("refused SETs burned a counter (%d->%d) or sent (%d->%d)", c0, counter(), sentN, len(sent))
	}

	// Confirmed key rotation goes through.
	newKey := strings.Repeat("11", 32)
	if r := post(pre + `"setting":"ctrlkey","confirm_rekey":true,"new_key":"` + newKey + `"}`); r["ok"] != true {
		t.Fatalf("confirmed rotation: %v", r)
	}
	if c := last(); c.Key != sign.SetCtrlKey || hex.EncodeToString(c.Val[:]) != newKey {
		t.Fatalf("rotation decoded wrong: %+v", c)
	}
}
