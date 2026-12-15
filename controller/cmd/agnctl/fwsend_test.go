package main

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/x509"
	"encoding/base64"
	"encoding/hex"
	"os"
	"path/filepath"
	"testing"
)

func TestFwsendArgs(t *testing.T) {
	if fwsendMain(nil) != 2 {
		t.Fatal("missing flags must be a usage error")
	}
	if fwsendMain([]string{"-serial", "x", "-target", "nothex", "-image", "y"}) != 2 {
		t.Fatal("bad target id")
	}
	if fwsendMain([]string{"-serial", "x", "-target", "9828f51b1122334455667788990011aa", "-image", "/nonexistent/app.bin"}) != 1 {
		t.Fatal("missing image")
	}
}

// One key must work in both tools: the browser's backup JSON and a bare hex seed both load,
// and the replay counter is shared with the controller's own store when the key matches.
func TestFwsendKey(t *testing.T) {
	_, priv, _ := ed25519.GenerateKey(rand.Reader)
	dir := t.TempDir()
	der, _ := x509.MarshalPKCS8PrivateKey(priv)
	js := `{"controllerKey":{"priv":"` + base64.StdEncoding.EncodeToString(der) + `","pub":"x"},"controllerCounter":"3"}`
	jf := filepath.Join(dir, "backup.json")
	os.WriteFile(jf, []byte(js), 0o600)
	hf := filepath.Join(dir, "seed.hex")
	os.WriteFile(hf, []byte(hex.EncodeToString(priv.Seed())+"\n"), 0o600)

	kd := filepath.Join(dir, "state")
	ks, err := fwsendKey(jf, kd)
	if err != nil || !ks.Priv().Equal(priv) {
		t.Fatalf("backup json: %v", err)
	}
	c1, _ := ks.Next()
	ks2, err := fwsendKey(hf, kd)
	if err != nil || !ks2.Priv().Equal(priv) {
		t.Fatalf("hex seed: %v", err)
	}
	if c2, _ := ks2.Next(); c2 != c1+1 {
		t.Fatalf("counter %d then %d", c1, c2)
	}
	if _, err := fwsendKey("", filepath.Join(dir, "empty")); err == nil {
		t.Fatal("no key anywhere must fail")
	}
}
