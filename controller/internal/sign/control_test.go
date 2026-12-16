package sign

import (
	"bytes"
	"crypto/ed25519"
	"encoding/hex"
	"testing"
)

// interopSeed matches test/test_control + test/test_ctrl_interop on-device:
// seed[i] = i*7+1. Same seed -> same keypair -> (RFC 8032) same signatures.
func interopSeed() []byte {
	s := make([]byte, 32)
	for i := range s {
		s[i] = byte(i*7 + 1)
	}
	return s
}

func pubOf(priv ed25519.PrivateKey) ed25519.PublicKey {
	return priv.Public().(ed25519.PublicKey)
}

// v2 test ids: full 16-byte (32-hex) self-certifying NodeIds.
var (
	idTarget = mustID("9828f51b1122334455667788990011aa")
	idVictim = mustID("1fae0dbdfeedfacecafebabe00ff0102")
)

func mustID(s string) NodeID {
	id, err := ParseNodeID(s)
	if err != nil {
		panic(err)
	}
	return id
}

func TestRoundTrip(t *testing.T) {
	priv := KeyFromSeed(interopSeed())
	msg, err := BuildControl(CmdPower, idTarget, 10, 42, priv)
	if err != nil {
		t.Fatal(err)
	}
	if len(msg) != MsgBytes {
		t.Fatalf("len=%d want %d", len(msg), MsgBytes)
	}
	c, err := VerifyControl(msg, pubOf(priv), 41)
	if err != nil {
		t.Fatal(err)
	}
	if c.Cmd != CmdPower || c.Target != idTarget || c.Arg != 10 || c.Counter != 42 {
		t.Fatalf("decoded wrong: %+v", c)
	}
}

func TestReplayRejected(t *testing.T) {
	priv := KeyFromSeed(interopSeed())
	pub := pubOf(priv)
	msg, _ := BuildControl(CmdPower, idTarget, 22, 100, priv)
	if _, err := VerifyControl(msg, pub, 100); err != ErrReplay { // floor == counter
		t.Fatalf("floor==counter: got %v want ErrReplay", err)
	}
	if _, err := VerifyControl(msg, pub, 500); err != ErrReplay { // floor > counter
		t.Fatalf("floor>counter: got %v want ErrReplay", err)
	}
	if _, err := VerifyControl(msg, pub, 99); err != nil { // floor < counter -> ok
		t.Fatalf("floor<counter: got %v want nil", err)
	}
}

func TestTamperRejected(t *testing.T) {
	priv := KeyFromSeed(interopSeed())
	msg, _ := BuildControl(CmdPower, idTarget, -3, 7, priv)
	msg[2] ^= 0x01 // flip a target byte (signed region) -> signature must fail
	if _, err := VerifyControl(msg, pubOf(priv), 0); err != ErrBadSig {
		t.Fatalf("tamper: got %v want ErrBadSig", err)
	}
}

// The 23-byte v2 unsigned header is pure layout (no crypto) — assert it exactly so a wire
// regression is caught here, not just on-device. ver|cmd|target(16)|arg|counter(LE).
func TestHeaderLayout(t *testing.T) {
	priv := KeyFromSeed(interopSeed())
	msg, _ := BuildControl(CmdPower, idTarget, 10, 42, priv)
	if msg[0] != CtrlVer || msg[1] != CmdPower {
		t.Fatalf("ver/cmd = %02x %02x", msg[0], msg[1])
	}
	if !bytes.Equal(msg[2:2+IDBytes], idTarget[:]) {
		t.Fatalf("target bytes = %s", hex.EncodeToString(msg[2:2+IDBytes]))
	}
	if int8(msg[2+IDBytes]) != 10 {
		t.Fatalf("arg = %d", int8(msg[2+IDBytes]))
	}
	if got := hex.EncodeToString(msg[3+IDBytes : unsignedBytes]); got != "2a000000" { // LE(42)
		t.Fatalf("counter LE = %s want 2a000000", got)
	}
}

func TestBlockRoundTrip(t *testing.T) {
	priv := KeyFromSeed(interopSeed())
	pub := pubOf(priv)
	// recipient (target) blocks victim (aux), TTL 30 min, counter 7.
	msg, err := BuildBlock(CmdBlock, idTarget, idVictim, 30, 7, priv)
	if err != nil {
		t.Fatal(err)
	}
	if len(msg) != BlkBytes {
		t.Fatalf("len=%d want %d", len(msg), BlkBytes)
	}
	c, err := VerifyControl(msg, pub, 0)
	if err != nil {
		t.Fatal(err)
	}
	if c.Cmd != CmdBlock || c.Target != idTarget || c.Aux != idVictim || c.Arg != 30 || c.Counter != 7 {
		t.Fatalf("decoded wrong: %+v", c)
	}
	// Tampering a victim byte must break the signature.
	msg[3+IDBytes] ^= 0x01
	if _, err := VerifyControl(msg, pub, 0); err != ErrBadSig {
		t.Fatalf("tampered victim: got %v want ErrBadSig", err)
	}
}

func TestBleRoundTrip(t *testing.T) {
	priv := KeyFromSeed(interopSeed())
	pub := pubOf(priv)
	for _, tc := range []struct {
		on  bool
		arg int8
	}{{true, 1}, {false, 0}} {
		msg, err := BuildBle(idTarget, tc.on, 9, priv)
		if err != nil {
			t.Fatal(err)
		}
		if len(msg) != MsgBytes { // BLE uses the short POWER/CONFIRM layout
			t.Fatalf("on=%v len=%d want %d", tc.on, len(msg), MsgBytes)
		}
		c, err := VerifyControl(msg, pub, 8)
		if err != nil {
			t.Fatal(err)
		}
		if c.Cmd != CmdBle || c.Target != idTarget || c.Arg != tc.arg || c.Counter != 9 {
			t.Fatalf("on=%v decoded wrong: %+v", tc.on, c)
		}
	}
	if _, err := BuildBle(NodeID{}, true, 1, priv); err != ErrBadTarget {
		t.Fatalf("zero target: got %v want ErrBadTarget", err)
	}
}

func TestRetuneRoundTrip(t *testing.T) {
	priv := KeyFromSeed(interopSeed())
	pub := pubOf(priv)
	cfg := RetuneCfg{FreqHz: 906625000, BwHz: 250000, SF: 9, CR: 5, Sync: 0x4D, Preamble: 16}
	msg, err := BuildRetune(idTarget, cfg, 11, priv)
	if err != nil {
		t.Fatal(err)
	}
	if len(msg) != RtnBytes {
		t.Fatalf("len=%d want %d", len(msg), RtnBytes)
	}
	c, err := VerifyControl(msg, pub, 10)
	if err != nil {
		t.Fatal(err)
	}
	if c.Cmd != CmdRetune || c.Target != idTarget || c.Counter != 11 {
		t.Fatalf("retune decoded wrong: %+v", c)
	}
	if got := DecodeRetuneCfg(c.Cfg); got != cfg {
		t.Fatalf("PHY blob round-trip: %+v want %+v", got, cfg)
	}
	// Tampering a cfg byte must break the signature.
	msg[2+IDBytes] ^= 0x01
	if _, err := VerifyControl(msg, pub, 10); err != ErrBadSig {
		t.Fatalf("tampered cfg: got %v want ErrBadSig", err)
	}
}

func TestParseNodeID(t *testing.T) {
	if _, err := ParseNodeID("9828f51b"); err == nil { // 8 hex = v1 width, rejected as a 16-byte id
		t.Fatal("8-hex id should fail ParseNodeID")
	}
	id, err := ParseNodeID("0X9828F51B1122334455667788990011AA") // 0x + uppercase tolerated
	if err != nil || id != idTarget {
		t.Fatalf("parse upper/0x: id=%v err=%v", id, err)
	}
	if got := idTarget.Hex(); got != "9828f51b1122334455667788990011aa" {
		t.Fatalf("Hex()=%s", got)
	}
}

// TestEmitVector prints the v2 POWER + BLOCK vectors (message + pubkey) to paste into the
// on-device interop test. Run: go test ./internal/sign -run EmitVector -v
func TestEmitVector(t *testing.T) {
	priv := KeyFromSeed(interopSeed())
	pw, _ := BuildControl(CmdPower, idTarget, 10, 42, priv)
	blk, _ := BuildBlock(CmdBlock, idTarget, idVictim, 30, 7, priv)
	t.Logf("GO_MSG  (%d) = %s", len(pw), hex.EncodeToString(pw))
	t.Logf("GO_BLK  (%d) = %s", len(blk), hex.EncodeToString(blk))
	t.Logf("GO_PUB  (%d) = %s", len(pubOf(priv)), hex.EncodeToString(pubOf(priv)))
}

const goldenSet = "020722222222000000000000000000000000025269646765204e6f72746800000000000000000000000000000000000000000009000000f62b65defe536ced6a1697078488725e5edd5ce04e89310650113b81c2160582707f38b6e99703954c932ffcecf9d853b50f29a1a56b6a95b1477b21508b5b08"

func goldenTarget() NodeID {
	var id NodeID
	copy(id[:], []byte{0x22, 0x22, 0x22, 0x22})
	return id
}

// The firmware-generated golden SET vector must be reproduced byte for byte.
func TestBuildSetGolden(t *testing.T) {
	priv := KeyFromSeed(interopSeed())
	val, err := SetNameValue("Ridge North")
	if err != nil {
		t.Fatal(err)
	}
	msg, err := BuildSet(goldenTarget(), SetName, val, 9, priv)
	if err != nil {
		t.Fatal(err)
	}
	if got := hex.EncodeToString(msg); got != goldenSet {
		t.Fatalf("golden mismatch:\n got %s\nwant %s", got, goldenSet)
	}
	if len(msg) != SetBytes {
		t.Fatalf("len %d", len(msg))
	}
}

func TestSetLocValue(t *testing.T) {
	for text, want := range map[string][4]byte{ // same vectors as test/test_telemetry
		"G22RD5": {0x80, 0x85, 0x86, 0x94}, "91v09h": {0x48, 0x76, 0x04, 0xC4}, "P000EV": {0xB0, 0x00, 0x07, 0x6C}, "": {},
	} {
		v, err := SetLocValue(text)
		if err != nil || [4]byte(v[:4]) != want || [28]byte(v[4:]) != ([28]byte{}) {
			t.Fatalf("%q: % X %v", text, v[:4], err)
		}
	}
	for _, bad := range []string{"G22RD", "G22RD55", "G22RD4", "G22RDU", "Z22RD5", "none", "G22éD5"} {
		if _, err := SetLocValue(bad); err == nil {
			t.Fatalf("%q accepted", bad)
		}
	}
}

func TestSetRoundTripAndTamper(t *testing.T) {
	priv := KeyFromSeed(interopSeed())
	pub := pubOf(priv)
	val, _ := SetLowBattValue(3300, 3700)
	msg, err := BuildSet(idTarget, SetLowBatt, val, 12, priv)
	if err != nil {
		t.Fatal(err)
	}
	c, err := VerifyControl(msg, pub, 11)
	if err != nil {
		t.Fatal(err)
	}
	if c.Cmd != CmdSet || c.Target != idTarget || c.Key != SetLowBatt || c.Val != val || c.Counter != 12 {
		t.Fatalf("decoded wrong: %+v", c)
	}
	if _, err := VerifyControl(msg, pub, 12); err != ErrReplay {
		t.Fatalf("replay: %v", err)
	}
	for _, off := range []int{1, 2, 18, 19, 40, 51, 80} { // cmd, target, key, value, counter, sig
		bad := append([]byte(nil), msg...)
		bad[off] ^= 0x01
		if _, err := VerifyControl(bad, pub, 0); err == nil {
			t.Fatalf("tampered byte %d accepted", off)
		}
	}
	if _, err := VerifyControl(msg[:SetBytes-1], pub, 0); err == nil {
		t.Fatal("truncated SET accepted")
	}
	if _, err := BuildSet(NodeID{}, SetName, val, 1, priv); err != ErrBadTarget {
		t.Fatalf("zero target: %v", err)
	}
	for _, k := range []uint8{0, 11, 255} {
		if _, err := BuildSet(idTarget, k, val, 1, priv); err != ErrBadKey {
			t.Fatalf("key %d: %v", k, err)
		}
	}
}

func TestSetValueHelpers(t *testing.T) {
	if v, err := SetNameValue("Ridge North"); err != nil || string(bytes.TrimRight(v[:], "\x00")) != "Ridge North" {
		t.Fatalf("name: %v", err)
	}
	if v, err := SetNameValue(""); err != nil || v != ([32]byte{}) {
		t.Fatal("empty name must clear")
	}
	if _, err := SetNameValue("12345678901234567890"); err != nil { // exactly 20
		t.Fatal(err)
	}
	for _, bad := range []string{"123456789012345678901", "a\nb", "a\x7fb", "\x01", "bad\xff"} {
		if _, err := SetNameValue(bad); err == nil {
			t.Fatalf("name %q accepted", bad)
		}
	}
	if _, err := SetNameValue("é"); err != nil { // multi-byte UTF-8 is fine
		t.Fatal(err)
	}

	for _, s := range []int{0, 5, 600} {
		if v, err := SetBeaconValue(s); err != nil || int(v[0])|int(v[1])<<8 != s {
			t.Fatalf("beacon %d: %v %v", s, err, v[:2])
		}
	}
	for _, s := range []int{-1, 1, 4, 601, 70000} {
		if _, err := SetBeaconValue(s); err == nil {
			t.Fatalf("beacon %d accepted", s)
		}
	}

	if SetBoolValue(true)[0] != 1 || SetBoolValue(false)[0] != 0 {
		t.Fatal("bool")
	}

	if v, err := SetLowBattValue(3300, 3700); err != nil || v[0] != 0xE4 || v[1] != 0x0C || v[2] != 0x74 || v[3] != 0x0E {
		t.Fatalf("lowbatt: %v %v", err, v[:4])
	}
	if v, err := SetLowBattValue(3300, 0); err != nil || v[2] != 0 || v[3] != 0 {
		t.Fatalf("lowbatt auto-resume: %v", err)
	}
	if v, err := SetLowBattValue(0, 0); err != nil || v != ([32]byte{}) {
		t.Fatal("lowbatt disable")
	}
	for _, c := range [][2]int{{0, 3700}, {2799, 0}, {4001, 0}, {-1, 0}, {3300, 3400}, {3300, 70000}} {
		if _, err := SetLowBattValue(c[0], c[1]); err == nil {
			t.Fatalf("lowbatt %v accepted", c)
		}
	}

	pub := pubOf(KeyFromSeed(interopSeed()))
	if v, err := SetKeyValue(pub); err != nil || !bytes.Equal(v[:], pub) {
		t.Fatal("key value")
	}
	if _, err := SetKeyValue(pub[:31]); err == nil {
		t.Fatal("short key accepted")
	}
	if _, err := SetKeyValue(make([]byte, 32)); err == nil {
		t.Fatal("all-zero key accepted")
	}
}

func TestFwValues(t *testing.T) {
	var d [FwHashBytes]byte
	for i := range d {
		d[i] = byte(i + 1)
	}
	v, err := SetFwValue(329000, d)
	if err != nil {
		t.Fatal(err)
	}
	if v[0] != 0x28 || v[1] != 0x05 || v[2] != 0x05 || v[3] != 0 || v[4] != 1 || v[31] != 28 {
		t.Fatalf("manifest layout: % x", v)
	}
	for _, n := range []int{0, -1, FwMaxImage + 1} {
		if _, err := SetFwValue(n, d); err != ErrBadValue {
			t.Fatalf("size %d: %v", n, err)
		}
	}
	if _, err := SetFwValue(FwMaxImage, d); err != nil {
		t.Fatal(err)
	}
	g := SetFwGoValue(d)
	if g[27] != 28 || g[28] != 0 || g[31] != 0 || g[0] != 1 {
		t.Fatalf("install layout: % x", g)
	}
	_, priv, _ := ed25519.GenerateKey(nil)
	tgt := idTarget
	for _, k := range []uint8{SetFw, SetFwGo} {
		if _, err := BuildSet(tgt, k, v, 5, priv); err != nil {
			t.Fatalf("key %d: %v", k, err)
		}
	}
}
