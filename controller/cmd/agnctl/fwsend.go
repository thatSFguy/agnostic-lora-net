package main

import (
	"context"
	"crypto/ed25519"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/signal"
	"path/filepath"
	"syscall"
	"time"

	"agnostic-lora-net/controller/internal/commander"
	"agnostic-lora-net/controller/internal/fwxfer"
	"agnostic-lora-net/controller/internal/ingest"
	"agnostic-lora-net/controller/internal/keystore"
	"agnostic-lora-net/controller/internal/sign"
)

const fwsendUsage = `usage: agnctl fwsend -serial <port> -target <32 hex id> -image <app.bin> [-key <file>] [-keydir state] [-no-install] [-kiss-exit]

  -key      controller key: a backup JSON ("Back up key to a file" in the web page, or agnctl -export)
            or a file of 64 hex characters (the Ed25519 seed). Default: the key in -keydir.
  -kiss-exit  first send C0 FF C0 0A, which takes a gateway out of RNode/KISS mode back to the console.`

// fwsendMain is the one-shot "send a firmware image to a node over LoRa" mode. Returns the
// process exit code.
func fwsendMain(args []string) int {
	fs := flag.NewFlagSet("fwsend", flag.ContinueOnError)
	var (
		port      = fs.String("serial", "", "serial device of the gateway node")
		target    = fs.String("target", "", "target node id (32 hex)")
		image     = fs.String("image", "", "application image (.pio/build/<env>/app.bin)")
		keyFile   = fs.String("key", "", "controller key file (backup JSON or 64-hex seed); default is the key in -keydir")
		keydir    = fs.String("keydir", "state", "directory holding the controller key + replay counter")
		noInstall = fs.Bool("no-install", false, "stage the image on the target but do not install it")
		kiss      = fs.Bool("kiss-exit", false, "send C0 FF C0 0A first (leave RNode/KISS mode)")
		baud      = fs.Int("baud", 115200, "serial baud (USB-CDC usually ignores this)")
	)
	fs.Usage = func() { fmt.Fprintln(os.Stderr, fwsendUsage) }
	if err := fs.Parse(args); err != nil {
		return 2
	}
	if *port == "" || *target == "" || *image == "" {
		fs.Usage()
		return 2
	}
	id, err := sign.ParseNodeID(*target)
	if err != nil {
		fmt.Fprintln(os.Stderr, "fwsend:", err)
		return 2
	}
	img, err := os.ReadFile(*image)
	if err != nil {
		fmt.Fprintln(os.Stderr, "fwsend:", err)
		return 1
	}
	ks, err := fwsendKey(*keyFile, *keydir)
	if err != nil {
		fmt.Fprintln(os.Stderr, "fwsend: controller key:", err)
		return 1
	}
	// Fail at once on a wrong port name; after that the port is reopened whenever it drops
	// (a USB glitch, the gateway restarting), and the transfer carries on.
	probe, err := ingest.OpenSerial(*port, *baud)
	if err != nil {
		fmt.Fprintln(os.Stderr, "fwsend: open serial:", err)
		return 1
	}
	probe.Close()
	rs := ingest.NewReconnectingSerial(*port, *baud, func(m string) { fmt.Println("        ", m) })
	defer rs.Close()
	var src ingest.Source = rs
	if *kiss {
		src = &kissExitSource{Source: rs, down: true}
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	if err := fwsendRun(ctx, src, ks, id, img, *noInstall, os.Stdout); err != nil {
		fmt.Fprintln(os.Stderr, "fwsend:", err)
		return 1
	}
	return 0
}

// kissExitSource sends C0 FF C0 0A (leave RNode/KISS mode, back to the console) before the
// first line after every connect, since a gateway that restarted is in RNode mode again.
type kissExitSource struct {
	ingest.Source
	down bool
}

func (k *kissExitSource) Send(line string) error {
	if k.down {
		if err := k.Source.Send("\xc0\xff\xc0"); err != nil { // + '\n' = C0 FF C0 0A
			return err
		}
		k.down = false
		time.Sleep(500 * time.Millisecond)
	}
	err := k.Source.Send(line)
	if err != nil {
		k.down = true
	}
	return err
}

// fwsendKey resolves the signing key: -key file (reusing a store for that key so the replay
// counter only ever rises), or the store already in keydir.
func fwsendKey(keyFile, keydir string) (*keystore.Store, error) {
	if keyFile == "" {
		return keystore.Open(keydir)
	}
	b, err := os.ReadFile(keyFile)
	if err != nil {
		return nil, err
	}
	priv, err := keystore.ParseKeyFile(b)
	if err != nil {
		return nil, err
	}
	ks, used, err := keystore.OpenForKey(keydir, priv)
	if err != nil {
		return nil, err
	}
	if used != keydir {
		fmt.Fprintf(os.Stderr, "note: %s holds a different key; replay counter for this key kept in %s\n", filepath.Join(keydir, "controller.json"), used)
	}
	return ks, nil
}

// fwsendRun drives the transfer over an already-open source and prints progress to out.
func fwsendRun(ctx context.Context, src ingest.Source, ks *keystore.Store, id sign.NodeID, img []byte, noInstall bool, out io.Writer) error {
	if ks == nil {
		return errors.New("no controller key")
	}
	fmt.Fprintf(out, "controller key %s, target %s\n", ks.PubHex(), id.Hex())
	t0 := time.Now()
	lastSent := -1
	cfg := fwxfer.Config{
		Target: id, Image: img, NoInstall: noInstall,
		Send: src.Send, Lines: src.Lines(),
		Sign: func(key uint8, val [sign.SetValBytes]byte) (string, error) {
			ctr, err := ks.Next()
			if err != nil {
				return "", err
			}
			return commander.Set(id, key, val, ctr, ed25519.PrivateKey(ks.Priv()))
		},
		Logf: func(f string, a ...any) {
			fmt.Fprintf(out, "%6.0f s  %s\n", time.Since(t0).Seconds(), fmt.Sprintf(f, a...))
		},
		OnProgress: func(p fwxfer.Progress) {
			if p.Phase == "sending" && p.Sent != lastSent && p.Sent%100 == 0 && p.Sent > 0 {
				lastSent = p.Sent
				el := time.Since(t0).Seconds()
				fmt.Fprintf(out, "%6.0f s  sent %d chunks, target has about %d/%d (%.0f bytes/s)\n", el, p.Sent, p.Have, p.Total, float64(p.Sent*sign.FwChunk)/el)
			}
		},
	}
	res, err := fwxfer.Run(ctx, cfg)
	if err != nil {
		return err
	}
	fmt.Fprintf(out, "staged in %.0f s: %d chunks sent for %d (%d extra), %d rounds\n",
		res.Elapsed.Seconds(), res.Sent, res.Chunks, res.Sent-res.Chunks, res.Rounds)
	if res.Installed {
		ack := "no ack seen (the node restarts, so it may be lost)"
		if res.InstallAck {
			ack = "acked"
		}
		fmt.Fprintf(out, "install command sent, %s\n", ack)
	} else {
		fmt.Fprintln(out, "image staged; install later with a signed SET key 9 (dashboard Install button)")
	}
	return nil
}
