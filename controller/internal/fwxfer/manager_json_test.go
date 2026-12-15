package fwxfer

import (
	"encoding/json"
	"strings"
	"testing"
)

// The dashboard card prints these counts as they are, so zero must be sent, not left out.
func TestStatusSendsZeroCounts(t *testing.T) {
	b, err := json.Marshal(Status{State: "running", Total: 10})
	if err != nil {
		t.Fatal(err)
	}
	for _, k := range []string{`"have":0`, `"sent":0`, `"rounds":0`} {
		if !strings.Contains(string(b), k) {
			t.Errorf("status lacks %s: %s", k, b)
		}
	}
}

func TestChunkNoise(t *testing.T) {
	for l, want := range map[string]bool{"ok 12": true, "busy": true, "> fwsend 3b48 40 0024": true,
		"> fwquery 3b48": false, "[fwx] X state=2": false, "ok then": false} {
		if IsChunkNoise(l) != want {
			t.Errorf("IsChunkNoise(%q) != %v", l, want)
		}
	}
}
