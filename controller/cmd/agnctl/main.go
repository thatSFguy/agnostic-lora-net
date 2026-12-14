// Command agnctl is the Phase 4 controller (Go, laptop-first). It reads a tethered
// node's console stream (or replays a saved log), builds the live topology, passively
// records RF-utilisation/chattiness data, and — with a controller key — signs and pushes
// POWER/BLOCK commands into the mesh. See controller/README.md.
//
//	# live: collect + capture + issue signed commands (interactive, on stdin):
//	agnctl -port /dev/ttyACM0 -csv capture.csv
//	# reuse the browser controller key from a map-app backup (one time):
//	agnctl -port /dev/ttyACM0 -import-backup agnlora-controller-backup.json
//	# production: mint a fresh controller key:
//	agnctl -port /dev/ttyACM0 -mint
//	# replay a saved console log (no hardware, no commands):
//	agnctl -file session.log
//
// Interactive commands (serial mode): power <id> <dbm> | confirm <id> <dbm> |
// block <recip> <victim> [ttlMin] | unblock <recip> <victim> | pub | help
package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"
	"os/signal"
	"strconv"
	"strings"
	"syscall"
	"time"

	"net/http"
	"path/filepath"

	"agnostic-lora-net/controller/internal/capture"
	"agnostic-lora-net/controller/internal/commander"
	"agnostic-lora-net/controller/internal/httpd"
	"agnostic-lora-net/controller/internal/ingest"
	"agnostic-lora-net/controller/internal/keystore"
	"agnostic-lora-net/controller/internal/policy"
	"agnostic-lora-net/controller/internal/sign"
	"agnostic-lora-net/controller/internal/topo"
)

func main() {
	var (
		port      = flag.String("port", "", "serial device of the tethered node (e.g. /dev/ttyACM0)")
		file      = flag.String("file", "", "replay console lines from a file ('-' = stdin) instead of serial")
		baud      = flag.Int("baud", 115200, "serial baud (USB-CDC usually ignores this)")
		csvPath   = flag.String("csv", "capture.csv", "passive-capture CSV output path")
		poll      = flag.Bool("poll", true, "on serial: send `trace on` then poll info/nbrdump")
		pollBase  = flag.Duration("poll-base", 15*time.Second, "telemetry poll interval right after a node changes (adaptive poller floor)")
		pollMax   = flag.Duration("poll-max", 5*time.Minute, "max telemetry poll interval a stable (unchanging) node backs off to")
		pollBusy  = flag.Duration("poll-busy-quiet", 8*time.Second, "pause telemetry polling until the mesh has been this quiet of messaging (PKT_DATA/ACK)")
		summary   = flag.Duration("summary", 10*time.Second, "how often to print a chattiness summary")
		pruneAge  = flag.Duration("prune-unverified", 10*time.Minute, "auto-remove unverified, non-gateway nodes (e.g. phantoms from a garbled id) not seen for this long; 0 = off")
		snapshot  = flag.String("snapshot", "", "on exit, write the final topology JSON here")
		keydir    = flag.String("keydir", "state", "directory holding the controller key + replay counter")
		importBak = flag.String("import-backup", "", "adopt the controller key from a map-app backup JSON (reuse the browser key)")
		mint      = flag.Bool("mint", false, "mint a fresh controller key (production) instead of loading/importing")

		optimize  = flag.Bool("optimize", false, "run the autonomous RF power-optimisation loop")
		apply     = flag.Bool("apply", false, "with -optimize: actually send commands (default is dry-run, log only)")
		polLog    = flag.String("policy-log", "policy.jsonl", "policy decision audit trail (JSONL)")
		polEvery  = flag.Duration("policy-interval", 15*time.Second, "optimisation cycle interval")
		settle    = flag.Duration("settle", 3*time.Minute, "serialise power changes: apply at most ONE node's change per this window, letting the RF settle between (so neighbours never retune at once). 0 = off (all changes each cycle)")
		marginLo  = flag.Float64("margin-low", 6, "raise power below this SNR margin (dB)")
		marginHi  = flag.Float64("margin-high", 12, "lower power above this SNR margin (dB)")
		maxStep   = flag.Int("max-step", 3, "max dBm power change per cycle")
		connFloor = flag.Int("conn-floor", 0, "EXPERIMENTAL connectivity-floor governor: keep each node's best N gateway-ward uplinks (+ any link a dependent peer needs) and let redundant weak links a repeater already covers fade (0 = off / classic worst-neighbour; 1 = single best uplink; 2 = keep one backup)")
		critical  = flag.Bool("criticality", false, "harden links proportional to routed traffic (backbone links carrying many all-pairs shortest paths get extra margin and resist trimming)")
		reserveDB = flag.Float64("reserve-db", 8, "with -criticality: max extra margin (dB) added to a fully-loaded backbone link (scales with the link's routed load)")
		heartbeat = flag.Duration("heartbeat", 2*time.Hour, "re-assert held nodes this often (keeps their flash-default watchdog fresh; must be < the node's 6h window)")
		httpAddr  = flag.String("http", "", "serve the live dashboard on this address (e.g. :8080)")
		fwDir     = flag.String("fwdir", "../web/fw", "directory of firmware packages to serve at /fw/ for the dashboard Flash tab")
		export    = flag.String("export", "", "write a map-app-compatible controller backup (key+counter+aliases+positions) to this file and exit")
		restore   = flag.String("restore", "", "restore a controller backup (key + aliases + positions) into -keydir and exit (fresh install)")
	)
	flag.Parse()

	// Standalone restore: write the key + nodes from a backup into keydir, then exit. Run
	// this on a fresh install before starting normally.
	if *restore != "" {
		b, err := os.ReadFile(*restore)
		if err != nil {
			fmt.Fprintf(os.Stderr, "-restore: %v\n", err)
			os.Exit(1)
		}
		pub, err := httpd.RestoreToDisk(*keydir, filepath.Join(*keydir, "ui.json"), b)
		if err != nil {
			fmt.Fprintf(os.Stderr, "-restore: %v\n", err)
			os.Exit(1)
		}
		fmt.Fprintf(os.Stderr, "restored controller key %s + nodes → %s/ (replay counter re-seeded). Start normally to run.\n", pub, *keydir)
		os.Exit(0)
	}

	// Standalone export: dump the controller key + nodes and exit (no node needed).
	if *export != "" {
		ks, err := keystore.Open(*keydir)
		if err != nil {
			fmt.Fprintf(os.Stderr, "-export: no controller key in %s (%v)\n", *keydir, err)
			os.Exit(1)
		}
		b, err := httpd.ExportBackup(ks, filepath.Join(*keydir, "ui.json"))
		if err != nil {
			fmt.Fprintf(os.Stderr, "-export: %v\n", err)
			os.Exit(1)
		}
		if err := os.WriteFile(*export, b, 0o600); err != nil {
			fmt.Fprintf(os.Stderr, "-export: write %s: %v\n", *export, err)
			os.Exit(1)
		}
		fmt.Fprintf(os.Stderr, "wrote controller backup → %s (pub %s) — contains the WRITE key, keep it secret\n", *export, ks.PubHex())
		os.Exit(0)
	}

	if *port == "" && *file == "" {
		fmt.Fprintln(os.Stderr, "need -port <dev> or -file <log|->. see -h")
		os.Exit(2)
	}

	src, serial, err := openSource(*port, *file, *baud)
	if err != nil {
		fmt.Fprintf(os.Stderr, "open source: %v\n", err)
		os.Exit(1)
	}
	defer src.Close()

	logger, err := capture.NewLogger(*csvPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "open capture csv: %v\n", err)
		os.Exit(1)
	}
	defer logger.Close()

	graph := topo.New()

	// Resolve the controller key (commands need it; pure collection/replay doesn't).
	ks, err := resolveKey(*keydir, *importBak, *mint, serial)
	if err != nil {
		fmt.Fprintf(os.Stderr, "controller key: %v\n", err)
		os.Exit(1)
	}
	if ks != nil {
		fmt.Fprintf(os.Stderr, "controller key %s — provision nodes with:  ctrlkey %s\n", ks.PubHex(), ks.PubHex())
		graph.SetAllowFunc(ks.IsAllowed) // membership gate: only verified+approved nodes are managed/commandable
	}

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	act := &activity{}
	if serial && *poll {
		pcfg := defaultPollCfg()
		pcfg.base, pcfg.max, pcfg.busyQuiet = *pollBase, *pollMax, *pollBusy
		go pollLoop(ctx, src, graph, act, pcfg)
		fmt.Fprintf(os.Stderr, "telemetry poll: adaptive %s→%s (×%.1f, mobile≤%s), pause while messaging until %s quiet\n",
			pcfg.base, pcfg.max, pcfg.factor, pcfg.mobileMax, pcfg.busyQuiet)
	}
	if serial && ks != nil {
		go commandREPL(ctx, src, ks, graph)
	}

	// Live web dashboard (read-only): topology + the streaming decision feed.
	var dash *httpd.Server
	if *httpAddr != "" {
		dash = httpd.New(graph, ks, src.Send, filepath.Join(*keydir, "ui.json"), *fwDir)
		go func() {
			if err := http.ListenAndServe(*httpAddr, dash.Handler()); err != nil {
				fmt.Fprintf(os.Stderr, "http: %v\n", err)
			}
		}()
		fmt.Fprintf(os.Stderr, "dashboard: http://localhost%s\n", *httpAddr)
	}

	var eng *policy.Engine
	if *optimize {
		if *apply && !serial {
			fmt.Fprintln(os.Stderr, "-apply needs a tethered node (-port); -optimize alone previews on a replay (dry-run)")
			os.Exit(2)
		}
		if *apply && ks == nil {
			fmt.Fprintln(os.Stderr, "-apply needs a controller key (use -mint or -import-backup)")
			os.Exit(2)
		}
		plog, err := policy.NewLogger(*polLog)
		if err != nil {
			fmt.Fprintf(os.Stderr, "policy log: %v\n", err)
			os.Exit(1)
		}
		defer plog.Close()
		if dash != nil {
			plog.Subscribe(dash.Sink) // stream decisions to the web feed
		}
		cfg := policy.DefaultConfig()
		cfg.MarginLow, cfg.MarginHigh, cfg.MaxStep = *marginLo, *marginHi, int8(*maxStep)
		cfg.ConnFloor = *connFloor
		cfg.Settle = *settle
		cfg.Criticality, cfg.ReserveDB = *critical, *reserveDB
		eng = policy.NewEngine(cfg, plog, ks, src.Send, *apply, 3*(*polEvery), *heartbeat)
		if dash != nil {
			dash.SetEngine(eng) // let the dashboard read/switch the governor at runtime
		}
		mode := "dry-run (log only)"
		if *apply {
			mode = "APPLY"
		}
		governor := "worst-neighbour"
		if *connFloor > 0 {
			governor = fmt.Sprintf("connectivity-floor (keep %d uplink(s))", *connFloor)
		}
		serial := "off (all changes each cycle)"
		if *settle > 0 {
			serial = fmt.Sprintf("one change per %s", *settle)
		}
		fmt.Fprintf(os.Stderr, "optimiser: %s, band [%.0f,%.0f] dB, ≤%d dB/cycle every %s, governor=%s, serialise=%s → %s\n",
			mode, *marginLo, *marginHi, *maxStep, *polEvery, governor, serial, *polLog)
		go func() {
			t := time.NewTicker(*polEvery)
			defer t.Stop()
			for {
				select {
				case <-ctx.Done():
					return
				case <-t.C:
					eng.Tick(graph.Snapshot(), time.Now())
				}
			}
		}()
	}

	srcName := *file
	if serial {
		srcName = *port
	}
	fmt.Fprintf(os.Stderr, "agnctl: reading %s → capture %s (Ctrl-C to stop)\n", srcName, *csvPath)

	lines := src.Lines()
	sumTick := time.NewTicker(*summary)
	defer sumTick.Stop()
	// Auto-prune stale unverified phantom nodes (garbled ids over weak links) so they don't clutter
	// the graph. Verified nodes + the gateway are never pruned. 0 disables.
	pruneTick := time.NewTicker(time.Minute)
	defer pruneTick.Stop()

loop:
	for {
		select {
		case <-ctx.Done():
			break loop
		case <-pruneTick.C:
			if gone := graph.Prune(time.Now(), *pruneAge); len(gone) > 0 {
				for _, id := range gone {
					fmt.Fprintf(os.Stderr, "pruned unverified phantom node %s (not seen for %s)\n", id, *pruneAge)
				}
			}
		case <-sumTick.C:
			fmt.Fprintln(os.Stderr, logger.Summary())
		case line, ok := <-lines:
			if !ok {
				break loop // stream ended (e.g. end of replay file)
			}
			now := time.Now()
			e, _ := ingest.ParseLine(line)
			graph.Apply(e, now)
			act.record(e, now) // track messaging so the poller can yield the channel
			logger.Log(e, now)
			if dash != nil {
				dash.Console(line) // raw console line -> dashboard console pane
			}
			if eng != nil && e.Kind == ingest.KindCtrlAck && e.Num["cmd"] != sign.CmdSet { // a SET ack carries the key number, not dBm
				eng.NoteAck(now, e.ID, e.Num["applied"], e.Num["provisional"])
			}
		}
	}

	if eng != nil {
		eng.Tick(graph.Snapshot(), time.Now()) // final evaluation — drives the no-hardware replay preview
	}
	fmt.Fprintln(os.Stderr, "\n"+logger.Summary())
	if *snapshot != "" {
		if err := writeSnapshot(*snapshot, graph.Snapshot()); err != nil {
			fmt.Fprintf(os.Stderr, "snapshot: %v\n", err)
		} else {
			fmt.Fprintf(os.Stderr, "wrote topology snapshot → %s\n", *snapshot)
		}
	}
}

// resolveKey loads/imports/mints the controller key. Returns nil (no key) only for a
// read-only replay with no explicit key request.
func resolveKey(keydir, importBak string, mint, serial bool) (*keystore.Store, error) {
	switch {
	case importBak != "":
		return keystore.ImportBrowserBackup(keydir, importBak)
	case mint:
		return keystore.Mint(keydir)
	default:
		ks, err := keystore.Open(keydir)
		if err == nil {
			return ks, nil
		}
		if !os.IsNotExist(err) {
			return nil, err
		}
		if serial {
			ks, err := keystore.Mint(keydir)
			if err != nil {
				return nil, err
			}
			fmt.Fprintln(os.Stderr, "no keystore found — minted a fresh controller key (use -import-backup to reuse the browser key)")
			return ks, nil
		}
		return nil, nil // replay mode: commands not available, that's fine
	}
}

func openSource(port, file string, baud int) (ingest.Source, bool, error) {
	if file != "" {
		if file == "-" {
			return ingest.NewReaderSource(os.Stdin), false, nil
		}
		f, err := os.Open(file)
		if err != nil {
			return nil, false, err
		}
		return ingest.NewReaderSource(f), false, nil
	}
	// Resilient: reconnects across node reboots / USB re-enumeration instead of exiting,
	// and starts even if the gateway isn't attached yet — so the dashboard (incl. the
	// Configure/Flash tabs, which don't use the gateway) stays up across node blips.
	s := ingest.NewReconnectingSerial(port, baud, func(m string) { fmt.Fprintln(os.Stderr, m) })
	return s, true, nil
}

// commandREPL reads controller commands from stdin and pushes signed control messages to
// the tethered node. Acks come back through the normal console stream (KindCtrlAck).
func commandREPL(ctx context.Context, src ingest.Source, ks *keystore.Store, graph *topo.Graph) {
	fmt.Fprintln(os.Stderr, "commands: power <id> <dbm> | confirm <id> <dbm> | block <recip> <victim> [ttlMin] | unblock <recip> <victim> | retune <id> <freqHz> <bwHz> <sf> <cr> <syncHex> <preamble> | set <id> reboot|name <text>|beacon <s>|mobile <0|1>|sleep <0|1>|lowbatt <cutMV> [resumeMV] | acl list|pending|approve <pub>|revoke <pub> | pub | help")
	sc := bufio.NewScanner(os.Stdin)
	for sc.Scan() {
		if ctx.Err() != nil {
			return
		}
		handleCommand(strings.TrimSpace(sc.Text()), src, ks, graph)
	}
}

func parseID(s string) (sign.NodeID, error) {
	return sign.ParseNodeID(s)
}

func handleCommand(line string, src ingest.Source, ks *keystore.Store, graph *topo.Graph) {
	f := strings.Fields(line)
	if len(f) == 0 {
		return
	}
	warn := func(s string) { fmt.Fprintf(os.Stderr, "  ! %s\n", s) }
	send := func(consoleLine string, err error) {
		if err != nil {
			warn(err.Error())
			return
		}
		if err := src.Send(consoleLine); err != nil {
			warn("send: " + err.Error())
			return
		}
		fmt.Fprintln(os.Stderr, "  → command pushed (watch for [ctrl] ack)")
	}

	// gate refuses a command to a non-member BEFORE ks.Next() so a reject never burns a counter.
	gate := func(idStr string) bool {
		pub, ok := graph.CommandAllowed(idStr)
		if !ok {
			if pub == "" {
				warn("node " + idStr + " is not a verified member (no valid signed announce seen) — see `acl pending`")
			} else {
				warn("node " + idStr + " is verified but not approved — run `acl approve " + pub + "`")
			}
		}
		return ok
	}

	switch f[0] {
	case "pub":
		fmt.Fprintf(os.Stderr, "  controller pub = %s\n", ks.PubHex())
	case "help":
		fmt.Fprintln(os.Stderr, "  power <id> <dbm> | confirm <id> <dbm> | block <recip> <victim> [ttlMin] | unblock <recip> <victim> | retune <id> <freqHz> <bwHz> <sf> <cr> <syncHex> <preamble> | set <id> reboot|name <text>|beacon <s>|mobile <0|1>|sleep <0|1>|lowbatt <cutMV> [resumeMV] | acl list|pending|approve <pub>|revoke <pub> | pub")
	case "acl":
		handleACL(f, ks, graph, warn)
	case "retune":
		if len(f) != 8 {
			warn("usage: retune <id> <freqHz> <bwHz> <sf> <cr> <syncHex> <preamble>")
			return
		}
		id, e1 := parseID(f[1])
		freq, e2 := strconv.ParseUint(f[2], 10, 32)
		bw, e3 := strconv.ParseUint(f[3], 10, 32)
		sf, e4 := strconv.Atoi(f[4])
		cr, e5 := strconv.Atoi(f[5])
		sync, e6 := strconv.ParseUint(strings.TrimPrefix(f[6], "0x"), 16, 8)
		pre, e7 := strconv.ParseUint(f[7], 10, 16)
		if e1 != nil || e2 != nil || e3 != nil || e4 != nil || e5 != nil || e6 != nil || e7 != nil {
			warn("bad args (freq/bw=Hz decimal, sync=hex, sf/cr/preamble=decimal)")
			return
		}
		if !gate(f[1]) {
			return
		}
		ctr, err := ks.Next()
		if err != nil {
			warn(err.Error())
			return
		}
		send(commander.Retune(id, sign.RetuneCfg{
			FreqHz: uint32(freq), BwHz: uint32(bw), SF: uint8(sf), CR: uint8(cr),
			Sync: uint8(sync), Preamble: uint16(pre),
		}, ctr, ks.Priv()))
	case "set":
		// set <id> <setting> [arg...] — signed CTRL_SET. Key rotation is deliberately not
		// offered here (use the HTTP API with its explicit confirmation).
		if len(f) < 3 {
			warn("usage: set <id> reboot | name <text> | beacon <s> | mobile <0|1> | sleep <0|1> | lowbatt <cutMV> [resumeMV]")
			return
		}
		id, e1 := parseID(f[1])
		if e1 != nil {
			warn("bad id")
			return
		}
		var key uint8
		var val [sign.SetValBytes]byte
		var verr error
		atoi := func(i int) int {
			if i >= len(f) {
				verr = errors.New("missing argument")
				return 0
			}
			n, err := strconv.Atoi(f[i])
			if err != nil {
				verr = err
			}
			return n
		}
		switch f[2] {
		case "reboot":
			key = sign.SetReboot
		case "name":
			key = sign.SetName
			val, verr = sign.SetNameValue(strings.Join(f[3:], " "))
		case "beacon":
			key = sign.SetBeacon
			if n := atoi(3); verr == nil {
				val, verr = sign.SetBeaconValue(n)
			}
		case "mobile", "sleep":
			key = sign.SetMobile
			if f[2] == "sleep" {
				key = sign.SetSleep
			}
			if n := atoi(3); verr == nil {
				val = sign.SetBoolValue(n != 0)
			}
		case "lowbatt":
			key = sign.SetLowBatt
			cut, resume := atoi(3), 0
			if len(f) > 4 {
				resume = atoi(4)
			}
			if verr == nil {
				val, verr = sign.SetLowBattValue(cut, resume)
			}
		default:
			verr = errors.New("unknown setting " + f[2])
		}
		if verr != nil {
			warn("set: " + verr.Error())
			return
		}
		if !gate(f[1]) {
			return
		}
		ctr, err := ks.Next()
		if err != nil {
			warn(err.Error())
			return
		}
		send(commander.Set(id, key, val, ctr, ks.Priv()))
	case "power", "confirm":
		if len(f) != 3 {
			warn("usage: " + f[0] + " <hexid> <dbm>")
			return
		}
		id, e1 := parseID(f[1])
		dbm, e2 := strconv.Atoi(f[2])
		if e1 != nil || e2 != nil {
			warn("bad args")
			return
		}
		if !gate(f[1]) {
			return
		}
		ctr, err := ks.Next()
		if err != nil {
			warn(err.Error())
			return
		}
		if f[0] == "power" {
			send(commander.Power(id, int8(dbm), ctr, ks.Priv()))
		} else {
			send(commander.Confirm(id, int8(dbm), ctr, ks.Priv()))
		}
	case "block", "unblock":
		if len(f) < 3 {
			warn("usage: " + f[0] + " <recipientHex> <victimHex>" + map[string]string{"block": " [ttlMin]"}[f[0]])
			return
		}
		recip, e1 := parseID(f[1])
		victim, e2 := parseID(f[2])
		if e1 != nil || e2 != nil {
			warn("bad args")
			return
		}
		if !gate(f[1]) { // the recipient (who applies the block) must be a member
			return
		}
		ctr, err := ks.Next()
		if err != nil {
			warn(err.Error())
			return
		}
		if f[0] == "block" {
			ttl := 0
			if len(f) >= 4 {
				ttl, _ = strconv.Atoi(f[3])
			}
			send(commander.Block(recip, victim, int8(ttl), ctr, ks.Priv()))
		} else {
			send(commander.Unblock(recip, victim, ctr, ks.Priv()))
		}
	default:
		warn("unknown command " + f[0] + " (try help)")
	}
}

// handleACL runs the membership subcommands: list (approved pubkeys + when), pending
// (verified-but-unapproved nodes from the live graph), approve/revoke <pubhex>.
func handleACL(f []string, ks *keystore.Store, graph *topo.Graph, warn func(string)) {
	if len(f) < 2 {
		warn("usage: acl list | pending | approve <pubhex> | revoke <pubhex>")
		return
	}
	switch f[1] {
	case "list":
		al := ks.Allowlist()
		if len(al) == 0 {
			fmt.Fprintln(os.Stderr, "  (no approved nodes)")
			return
		}
		for pub, ts := range al {
			fmt.Fprintf(os.Stderr, "  approved %s  (since %s)\n", pub, time.Unix(ts, 0).Format(time.RFC3339))
		}
	case "pending":
		any := false
		for _, n := range graph.Snapshot().Nodes {
			if n.Verified && n.ACL == "pending" {
				fmt.Fprintf(os.Stderr, "  pending id=%s pub=%s\n", n.ID, n.Pub)
				any = true
			}
		}
		if !any {
			fmt.Fprintln(os.Stderr, "  (no pending nodes)")
		}
	case "approve":
		if len(f) != 3 {
			warn("usage: acl approve <pubhex>")
			return
		}
		if err := ks.Approve(f[2], time.Now().Unix()); err != nil {
			warn(err.Error())
			return
		}
		fmt.Fprintf(os.Stderr, "  approved %s\n", strings.ToUpper(f[2]))
	case "revoke":
		if len(f) != 3 {
			warn("usage: acl revoke <pubhex>")
			return
		}
		if err := ks.Revoke(f[2]); err != nil {
			warn(err.Error())
			return
		}
		fmt.Fprintf(os.Stderr, "  revoked %s\n", strings.ToUpper(f[2]))
	default:
		warn("unknown acl subcommand " + f[1])
	}
}

func writeSnapshot(path string, s topo.Snapshot) error {
	s.At = time.Now().UnixMilli()
	b, err := json.MarshalIndent(s, "", "  ")
	if err != nil {
		return err
	}
	return os.WriteFile(path, b, 0o644)
}
