package keystore

import (
	"testing"
	"time"
)

// A store last used long ago must not sign below what the web page has used since.
func TestNextCatchesUpWithTheClock(t *testing.T) {
	ks, err := Mint(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	ks.counter = 1000
	now := uint32(time.Now().Unix())
	c1, err := ks.Next()
	if err != nil || c1 < now {
		t.Fatalf("counter %d is behind the clock %d (err %v)", c1, now, err)
	}
	ks.counter = now + 5000 // already ahead: keep counting, never go back
	if c2, _ := ks.Next(); c2 != now+5001 {
		t.Fatalf("counter went to %d, want %d", c2, now+5001)
	}
}
