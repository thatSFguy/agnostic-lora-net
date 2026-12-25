package httpd

import (
	"bytes"
	"encoding/json"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	"reticulum-lora-mesh/controller/internal/commander"
	"reticulum-lora-mesh/controller/internal/fwxfer"
	"reticulum-lora-mesh/controller/internal/keystore"
	"reticulum-lora-mesh/controller/internal/sign"
	"reticulum-lora-mesh/controller/internal/topo"
)

const fwTarget = "9828f51b1122334455667788990011aa"

func TestFwAPI(t *testing.T) {
	ks, err := keystore.Mint(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	var mu sync.Mutex
	var sent []string
	send := func(l string) error { mu.Lock(); sent = append(sent, l); mu.Unlock(); return nil }
	s := New(topo.New(), ks, send, "", "")

	// no manager attached: a clean refusal, not a panic
	rr := httptest.NewRecorder()
	s.Handler().ServeHTTP(rr, httptest.NewRequest("GET", "/api/fw/status", nil))
	if !strings.Contains(rr.Body.String(), "not available") {
		t.Fatalf("no manager: %s", rr.Body.String())
	}

	m := fwxfer.NewManager(send, func(tg sign.NodeID, key uint8, val [sign.SetValBytes]byte) (string, error) {
		ctr, err := ks.Next()
		if err != nil {
			return "", err
		}
		return commander.Set(tg, key, val, ctr, ks.Priv())
	})
	s.SetFirmware(m)
	h := s.Handler()
	call := func(req *http.Request) map[string]any {
		rr := httptest.NewRecorder()
		h.ServeHTTP(rr, req)
		var out map[string]any
		if err := json.Unmarshal(rr.Body.Bytes(), &out); err != nil {
			t.Fatalf("%s: %v", rr.Body.String(), err)
		}
		return out
	}

	var body bytes.Buffer
	mw := multipart.NewWriter(&body)
	_ = mw.WriteField("target", strings.ToUpper(fwTarget))
	_ = mw.WriteField("no_install", "1")
	fw, _ := mw.CreateFormFile("image", "app.bin")
	fw.Write(bytes.Repeat([]byte{0xAB}, 192*5+1))
	mw.Close()
	req := httptest.NewRequest("POST", "/api/fw/start", &body)
	req.Header.Set("Content-Type", mw.FormDataContentType())
	if r := call(req); r["ok"] != true {
		t.Fatalf("start: %v", r)
	}
	// a second start while running is refused
	if r := call(httptest.NewRequest("POST", "/api/fw/start", strings.NewReader(`{"target":"`+fwTarget+`","path":"/nonexistent"}`))); r["ok"] != false {
		t.Fatalf("second start: %v", r)
	}
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		mu.Lock()
		n := len(sent)
		mu.Unlock()
		if n > 0 {
			break
		}
		time.Sleep(5 * time.Millisecond)
	}
	mu.Lock()
	first := sent[0]
	mu.Unlock()
	if !strings.HasPrefix(first, "ctrlsend ") {
		t.Fatalf("first line %q", first) // the signed manifest goes out first
	}
	rr = httptest.NewRecorder()
	h.ServeHTTP(rr, httptest.NewRequest("GET", "/api/fw/status", nil))
	var st fwxfer.Status
	_ = json.Unmarshal(rr.Body.Bytes(), &st)
	if st.State != "running" || st.Total != 6 || st.Target != strings.ToUpper(fwTarget) {
		t.Fatalf("status %+v", st)
	}
	if r := call(httptest.NewRequest("POST", "/api/fw/stop", nil)); r["ok"] != true {
		t.Fatalf("stop: %v", r)
	}
	if m.Active() || m.Status().State != "stopped" {
		t.Fatalf("not stopped: %+v", m.Status())
	}
	// install with nothing staged, bad id, bad path, GET on a POST route
	if r := call(httptest.NewRequest("POST", "/api/fw/install", nil)); r["ok"] != false {
		t.Fatalf("install: %v", r)
	}
	if r := call(httptest.NewRequest("POST", "/api/fw/start", strings.NewReader(`{"target":"zz","path":"x"}`))); r["ok"] != false {
		t.Fatalf("bad id: %v", r)
	}
	p := filepath.Join(t.TempDir(), "app.bin")
	os.WriteFile(p, bytes.Repeat([]byte{1}, 300), 0o600)
	if r := call(httptest.NewRequest("POST", "/api/fw/start", strings.NewReader(`{"target":"`+fwTarget+`","path":"`+p+`","no_install":true}`))); r["ok"] != true {
		t.Fatalf("path start: %v", r)
	}
	m.Stop()
}
