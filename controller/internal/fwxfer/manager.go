package fwxfer

import (
	"context"
	"errors"
	"fmt"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"

	"reticulum-lora-mesh/controller/internal/sign"
)

// Manager runs at most one transfer at a time inside the controller process, so closing a
// browser tab does not stop it. The controller's main loop passes every console line to
// Feed; while a transfer runs they are routed to it.
type Manager struct {
	send func(string) error
	sign func(target sign.NodeID, key uint8, val [sign.SetValBytes]byte) (string, error)
	logf func(string, ...any)

	// Timing overrides for tests (zero = defaults).
	timing Config

	mu    sync.Mutex
	cur   *job
	st    Status
	last  *finished // the last transfer that reached "staged", kept for a manual Install
	lines chan string
}

type finished struct {
	target sign.NodeID
	digest [sign.FwHashBytes]byte
}

type job struct {
	cancel context.CancelFunc
	done   chan struct{}
}

// Status is what the API reports.
type Status struct {
	State       string   `json:"state"` // idle | running | done | failed | stopped
	Phase       string   `json:"phase,omitempty"`
	Message     string   `json:"message,omitempty"`
	Target      string   `json:"target,omitempty"`
	Size        int      `json:"size,omitempty"`
	Total       int      `json:"total,omitempty"`
	Have        int      `json:"have"` // chunks the target holds, from its last answer
	Sent        int      `json:"sent"`
	Rounds      int      `json:"rounds"`
	TargetState int      `json:"target_state"`
	Staged      bool     `json:"staged"`    // target holds the complete, verified image
	Installed   bool     `json:"installed"` // install command was sent
	InstallAck  bool     `json:"install_ack"`
	CanInstall  bool     `json:"can_install"`
	Err         string   `json:"err,omitempty"`
	StartedMs   int64    `json:"started_ms,omitempty"`
	ElapsedS    int      `json:"elapsed_s"`
	BytesPerSec int      `json:"bytes_per_s"`
	Log         []string `json:"log"`
}

const maxLog = 40

// NewManager builds a Manager. send writes a console line to the gateway; signSet returns
// the `ctrlsend` line for a signed SET (and advances the replay counter).
func NewManager(send func(string) error, signSet func(target sign.NodeID, key uint8, val [sign.SetValBytes]byte) (string, error)) *Manager {
	return &Manager{send: send, sign: signSet, st: Status{State: "idle", Log: []string{}}}
}

// Active reports whether a transfer is running (the poller holds its radio queries then).
func (m *Manager) Active() bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.cur != nil
}

var reNoise = regexp.MustCompile(`^(ok \d+|busy|> fwsend .*)$`)

// IsChunkNoise reports the per-chunk lines (the replies, and the gateway's echo of the command), which the console pane need not show.
func IsChunkNoise(line string) bool { return reNoise.MatchString(strings.TrimSpace(line)) }

// Feed hands one console line to the running transfer (non-blocking; dropped if idle).
func (m *Manager) Feed(line string) {
	m.mu.Lock()
	ch := m.lines
	active := m.cur != nil
	// An install acked after the transfer ended (manual Install button).
	if !active && m.last != nil && m.st.Installed && !m.st.InstallAck {
		if f := strings.Fields(line); len(f) >= 5 && f[0] == "[ctrl]" && f[1] == "ack" &&
			strings.EqualFold(f[2], m.last.target.Hex()) && f[4] == "applied="+strconv.Itoa(sign.SetFwGo) {
			m.st.InstallAck = true
			m.logLocked("install acked by the target")
		}
	}
	m.mu.Unlock()
	if !active || ch == nil {
		return
	}
	select {
	case ch <- line:
	default:
	}
}

func (m *Manager) logLocked(format string, a ...any) {
	m.st.Log = append(m.st.Log, time.Now().Format("15:04:05")+"  "+fmt.Sprintf(format, a...))
	if len(m.st.Log) > maxLog {
		m.st.Log = m.st.Log[len(m.st.Log)-maxLog:]
	}
}

// Start begins a transfer. It fails if one is already running.
func (m *Manager) Start(target sign.NodeID, image []byte, noInstall bool) error {
	if target.IsZero() {
		return errors.New("bad target id")
	}
	if len(image) == 0 || len(image) > sign.FwMaxImage {
		return fmt.Errorf("image must be 1..%d bytes, got %d", sign.FwMaxImage, len(image))
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.cur != nil {
		return errors.New("a firmware transfer is already running")
	}
	ctx, cancel := context.WithCancel(context.Background())
	j := &job{cancel: cancel, done: make(chan struct{})}
	m.cur = j
	m.lines = make(chan string, 512)
	start := time.Now()
	m.last = nil
	m.st = Status{State: "running", Phase: "manifest", Target: strings.ToUpper(target.Hex()),
		Size: len(image), Total: Chunks(len(image)), StartedMs: start.UnixMilli(), Log: []string{}}
	lines := m.lines

	cfg := m.timing
	cfg.Target, cfg.Image, cfg.NoInstall = target, image, noInstall
	cfg.Send, cfg.Lines = m.send, lines
	cfg.Sign = func(key uint8, val [sign.SetValBytes]byte) (string, error) { return m.sign(target, key, val) }
	cfg.Logf = func(f string, a ...any) {
		m.mu.Lock()
		m.logLocked(f, a...)
		m.mu.Unlock()
		if m.logf != nil {
			m.logf(f, a...)
		}
	}
	cfg.OnProgress = func(p Progress) {
		m.mu.Lock()
		m.st.Phase, m.st.Message = p.Phase, p.Message
		m.st.Sent, m.st.Rounds, m.st.TargetState = p.Sent, p.Rounds, p.TargetState
		m.st.Have = p.Have
		m.mu.Unlock()
	}
	go func() {
		defer close(j.done)
		res, err := Run(ctx, cfg)
		m.mu.Lock()
		defer m.mu.Unlock()
		m.cur = nil
		m.lines = nil
		cancel()
		m.st.ElapsedS = int(time.Since(start).Seconds())
		switch {
		case err == nil:
			m.st.State, m.st.Phase, m.st.Staged = "done", "done", true
			m.st.Have = m.st.Total
			m.st.Installed, m.st.InstallAck = res.Installed, res.InstallAck
			m.last = &finished{target: target, digest: res.Digest}
			m.st.CanInstall = !res.Installed
			if res.Installed {
				m.st.Message = "install command sent; the node restarts onto the new image"
			} else {
				m.st.Message = "image staged; press Install to switch the target onto it"
			}
			m.logLocked("%s", m.st.Message)
		case errors.Is(err, context.Canceled):
			m.st.State, m.st.Message = "stopped", "stopped by the operator"
			m.logLocked("stopped")
		default:
			m.st.State, m.st.Err = "failed", err.Error()
			m.logLocked("FAILED: %v", err)
		}
		if secs := time.Since(start).Seconds(); secs > 0 {
			m.st.BytesPerSec = int(float64(m.st.Sent*sign.FwChunk) / secs)
		}
	}()
	return nil
}

// Stop cancels the running transfer and waits for it to end. The target keeps what it has,
// so a later Start with the same image resumes.
func (m *Manager) Stop() {
	m.mu.Lock()
	j := m.cur
	m.mu.Unlock()
	if j != nil {
		j.cancel()
		<-j.done
	}
}

// Install sends the signed install for the last staged image (when it was started with
// noInstall).
func (m *Manager) Install() error {
	m.mu.Lock()
	if m.cur != nil {
		m.mu.Unlock()
		return errors.New("a transfer is still running")
	}
	if m.last == nil || m.st.Installed {
		m.mu.Unlock()
		return errors.New("no staged image waiting to be installed")
	}
	target, digest := m.last.target, m.last.digest
	m.mu.Unlock()
	line, err := m.sign(target, sign.SetFwGo, sign.SetFwGoValue(digest))
	if err != nil {
		return err
	}
	m.mu.Lock()
	m.st.Installed, m.st.CanInstall = true, false // before sending, so the ack is not missed
	m.mu.Unlock()
	if err := m.send(line); err != nil {
		m.mu.Lock()
		m.st.Installed, m.st.CanInstall = false, true
		m.mu.Unlock()
		return err
	}
	m.mu.Lock()
	m.st.Message = "install command sent; the node restarts onto the new image"
	m.logLocked("install command sent")
	m.mu.Unlock()
	return nil
}

// Status returns a snapshot, with the elapsed time and rate of a running transfer filled in.
func (m *Manager) Status() Status {
	m.mu.Lock()
	defer m.mu.Unlock()
	s := m.st
	s.Log = append([]string{}, m.st.Log...)
	if m.cur != nil && s.StartedMs > 0 {
		secs := time.Since(time.UnixMilli(s.StartedMs)).Seconds()
		s.ElapsedS = int(secs)
		if secs > 1 {
			s.BytesPerSec = int(float64(s.Sent*sign.FwChunk) / secs)
		}
	}
	return s
}
