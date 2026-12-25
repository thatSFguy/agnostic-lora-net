package httpd

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"strings"

	"reticulum-lora-mesh/controller/internal/fwxfer"
	"reticulum-lora-mesh/controller/internal/sign"
)

// Firmware update over LoRa. The transfer runs in the controller process (fwxfer.Manager),
// not in the browser, so closing the page does not stop it. One transfer at a time.
//
//	POST /api/fw/start    multipart: target, image (file), no_install ("1")
//	                      or JSON: {"target":"<32 hex>","path":"/path/app.bin","no_install":false}
//	GET  /api/fw/status   progress + log tail
//	POST /api/fw/stop     stop (the target keeps what it has; start again to resume)
//	POST /api/fw/install  signed install of the staged image (after a stage-only transfer)

const maxImageUpload = sign.FwMaxImage + 4096

// SetFirmware attaches the transfer manager (nil leaves the routes answering "not available").
func (s *Server) SetFirmware(m *fwxfer.Manager) { s.fw = m }

func (s *Server) fwStart(r *http.Request) (string, error) {
	if s.fw == nil || s.ks == nil {
		return "", errNoKey
	}
	var target, path string
	var noInstall bool
	var image []byte
	ct := r.Header.Get("Content-Type")
	if strings.HasPrefix(ct, "multipart/form-data") {
		if err := r.ParseMultipartForm(maxImageUpload); err != nil {
			return "", fmt.Errorf("upload: %w", err)
		}
		target = r.FormValue("target")
		noInstall = r.FormValue("no_install") == "1" || r.FormValue("no_install") == "true"
		f, _, err := r.FormFile("image")
		if err != nil {
			return "", errors.New("no image file in the request")
		}
		defer f.Close()
		if image, err = io.ReadAll(io.LimitReader(f, maxImageUpload)); err != nil {
			return "", err
		}
	} else {
		var q struct {
			Target    string `json:"target"`
			Path      string `json:"path"`
			NoInstall bool   `json:"no_install"`
		}
		if err := decodeJSON(r, &q); err != nil {
			return "", err
		}
		target, path, noInstall = q.Target, q.Path, q.NoInstall
		if path == "" {
			return "", errors.New("give an uploaded image or a path")
		}
		var err error
		if image, err = os.ReadFile(path); err != nil {
			return "", err
		}
	}
	id, err := sign.ParseNodeID(strings.TrimSpace(target))
	if err != nil {
		return "", err
	}
	// Same membership gate as every other signed command.
	if pub, ok := s.graph.CommandAllowed(id.Hex()); !ok {
		if pub == "" {
			return "", fmt.Errorf("node %s is not a verified member (no valid signed announce seen yet)", target)
		}
		return "", fmt.Errorf("node %s is verified but not approved — approve it in the Security tab", target)
	}
	if err := s.fw.Start(id, image, noInstall); err != nil {
		return "", err
	}
	return fmt.Sprintf("sending %d bytes to %s", len(image), strings.ToUpper(id.Hex())), nil
}

func (s *Server) handleFw(w http.ResponseWriter, r *http.Request) {
	if s.fw == nil {
		writeJSON(w, map[string]any{"ok": false, "msg": "firmware transfer not available (no controller key / serial link)"})
		return
	}
	switch strings.TrimPrefix(r.URL.Path, "/api/fw/") {
	case "status":
		writeJSON(w, s.fw.Status())
		return
	case "start", "stop", "install":
	default:
		http.NotFound(w, r)
		return
	}
	if r.Method != http.MethodPost {
		http.Error(w, "POST only", http.StatusMethodNotAllowed)
		return
	}
	var msg string
	var err error
	switch strings.TrimPrefix(r.URL.Path, "/api/fw/") {
	case "start":
		msg, err = s.fwStart(r)
	case "stop":
		s.fw.Stop()
		msg = "stopped"
	case "install":
		if err = s.fw.Install(); err == nil {
			msg = "install command sent"
		}
	}
	if err != nil {
		writeJSON(w, map[string]any{"ok": false, "msg": err.Error()})
		return
	}
	writeJSON(w, map[string]any{"ok": true, "msg": msg})
}

func decodeJSON(r *http.Request, v any) error {
	if err := json.NewDecoder(io.LimitReader(r.Body, 1<<16)).Decode(v); err != nil {
		return fmt.Errorf("bad json: %w", err)
	}
	return nil
}
