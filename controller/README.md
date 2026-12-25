# rlmctl — Tier-1 controller

The Tier-1 controller, written in Go so it runs on a laptop and deploys to a small
SBC (e.g. an RPi Zero 2 W) unchanged. It stays **optional** — kill it and the Tier-0
mesh keeps running, and every connectivity-reducing command has an on-device auto-revert.
See the **Control plane** section of the [top-level README](../README.md) for the wider design.

It reads a tethered node's console stream into a **live global topology**, logs chattiness
data to CSV, serves a **web dashboard**, and —
with a controller key — signs and pushes control commands (POWER/CONFIRM/BLOCK/UNBLOCK)
into the mesh. **No external deps (Go stdlib only)** — builds offline; Ed25519 signing is
`crypto/ed25519`.

> ⚠️ **Alpha**, like the rest of the project — flags, the console grammar it drives, and the
> controller protocol can change between commits. See the top-level README for the full status.

## Layout

```
controller/
  cmd/rlmctl/         CLI entrypoint + interactive command REPL
  internal/ingest/    serial/file sources + the console line parser (Go port of web/map.html)
  internal/topo/      live global graph (nodes + per-direction links)
  internal/capture/   passive airtime/chattiness recorder → CSV
  internal/sign/      Ed25519 control codec — byte-exact mirror of lib/mesh/control.*
  internal/keystore/  controller key + monotonic replay counter (import browser / mint)
  internal/blake2b/   BLAKE2b (RFC 7693) for the firmware manifest hash — stdlib has none
  internal/fwxfer/    firmware transfer state machine + one-at-a-time manager
  internal/commander/ build POWER/BLOCK/… as the node's `ctrlsend <hex>` line
  internal/httpd/     live web dashboard (topology, map, manual signed commands, Configure/Flash)
  testdata/           a sample console log for replay (no hardware needed)
```

## Run

```bash
# Replay the bundled sample — no hardware, proves the pipeline:
go run ./cmd/rlmctl -file testdata/session.log -summary 1s -snapshot topo.json

# Live, against a tethered node (enables `trace on` + polls info/nbrdump):
go run ./cmd/rlmctl -port /dev/ttyACM0 -csv capture.csv

# Pipe any console log in:
cat session.log | go run ./cmd/rlmctl -file -

go test ./...    # parser, codec, keystore, commander unit tests
```

## Issuing signed commands

With a tethered node, the controller signs and pushes commands. Pick key custody once:

```bash
# reuse the browser controller key (export a backup from the map app first):
go run ./cmd/rlmctl -port /dev/ttyACM0 -import-backup rlm-controller-backup.json
# or mint a fresh production key (prints the pubkey + the `ctrlkey` line to provision):
go run ./cmd/rlmctl -port /dev/ttyACM0 -mint
```

The key + replay counter persist under `-keydir` (default `state/`). Provision each node
once with the printed `ctrlkey <pubhex>`. Then type commands on stdin:

```
power <id> <dbm>            # set a node's TX power (a decrease is provisional: reverts in 60s unless confirmed)
confirm <id> <dbm>          # make a provisional power decrease permanent (same dBm)
block <recip> <victim> [m]  # tell <recip> to drop its link to <victim> for [m] min (default 30)
unblock <recip> <victim>    # clear that block
pub                         # print the controller pubkey
```

Acks (`[ctrl] ack …`) come back through the normal console stream. The replay counter is
seeded from wall-clock seconds, so it always clears a node's existing floor — even when
reusing a key the browser already used.

## Firmware update over LoRa

Sends an application image (`.pio/build/<env>/app.bin`, at most 393216 bytes) to one node
through the gateway on USB: a signed manifest (size + BLAKE2b-224), 192-byte chunks one at a
time, a status query after each round to repeat what the target missed, then a signed install.
It is the same flow as `scripts/fw_send.py` and the web page, but unattended (about 36 min for
330 kB). The target must hold this controller's key (`ctrlkey`). A stopped or failed transfer
resumes when started again with the same image.

```bash
# one shot; prints progress, exits 0 when the image is staged and the install command was sent
rlmctl fwsend -serial /dev/ttyACM0 -target <32 hex id> -image ../.pio/build/rak-4631-nrf52840/app.bin \
      [-key backup.json|seed.hex] [-keydir state] [-no-install] [-kiss-exit]
```

`-key` takes the browser's "Back up key to a file" JSON (or `rlmctl -export` output) or a file
of 64 hex characters (the Ed25519 seed), so one key works in both tools; without it the key in
`-keydir` is used. The replay counter is shared with that key's store (a different key gets its
own store under `<keydir>/key-<prefix>/`). `-no-install` leaves the image staged. `-kiss-exit`
sends `C0 FF C0 0A` first, for a gateway left in RNode/KISS mode (rlmctl does not send it on
its own).

In the running controller (`-http`), the dashboard has a card "Firmware update over LoRa" under
Nodes: pick the target, the `app.bin`, press **Send firmware**; **Stop** and **Install**
(for a stage-only transfer) sit beside it. The transfer runs in the rlmctl process, so closing
the browser does not stop it, and the remote-node telemetry poll (`status <id>`) pauses while it
runs. One transfer at a time. API (localhost only, like the rest):

| Route | |
| --- | --- |
| `POST /api/fw/start` | multipart `target`, `image` (file), `no_install=1`; or JSON `{"target","path","no_install"}` |
| `GET /api/fw/status` | state, phase, have/total chunks, sent, rounds, bytes/s, log tail |
| `POST /api/fw/stop` | stop; the target keeps what it has |
| `POST /api/fw/install` | signed install of the image staged by a `no_install` transfer |

## Web dashboard

Add `-http :8080` and open **http://localhost:8080** for the live topology, map, per-node
controls (TX power **Set** / **Confirm**, block, BLE, node settings), the Retune tab,
Configure/Flash tabs and the gateway console. Setting a lower power is provisional on the
node and reverts after 60 s, so press **Confirm** (same dBm) once the node is still
reachable; raising power needs no confirm. There is no automatic power tuning: power is
set by hand.

```bash
go run ./cmd/rlmctl -port /dev/ttyACM0 -http :8080
```

Outputs: `capture.csv` (one row per console event; `airframe=1` marks real on-air
frames — beacon TX/RX, forwards — visible with `trace on`) and an optional topology
`-snapshot` JSON. The periodic `[capture]` summary on stderr is the first-order
chattiness read (airframes/sec, broken down by class).

## Honest scope

- **Capture today = frame counts/classes, not true time-on-air.** Real ToA-by-class
  needs the node-side instrumentation in plan §8; this is the harness that data plugs
  into. Counts already surface beacon overhead, forward volume, and retransmit pressure.
- **Signing + send: done for POWER/CONFIRM/BLOCK/UNBLOCK.** `internal/sign` builds them
  byte-identical to the firmware (gold-standard gate in `test/test_ctrl_interop`);
  `keystore`+`commander` push them via the node's `ctrlsend` bridge. Every connectivity-
  reducing command has an auto-revert rail (power 60 s; block TTL), so killing the
  controller returns the mesh to a safe state. **Remote PHY retune** (signed `CTRL_RETUNE`)
  is driven from the dashboard's **Retune** tab (farthest-first, per-node ACK tracking, gateway
  last) or the `retune` console command — it has **no** auto-revert. **ROUTE override is
  deferred** (optional; needs a Router override API).
- **The `state/` dir holds the secret controller key — gitignored, never commit it.** It
  is the network's write credential; back it up like one.
- **Serial source is Linux/WSL/RPi** (raw tty via best-effort `stty`, USB-CDC ignores
  baud). For other hosts, swap in a serial library behind `ingest.Source`.

## Toolchain

Needs a Go toolchain (stdlib only — no module downloads):

```bash
# Debian/Ubuntu/WSL:
sudo apt install golang-go        # or grab the latest from https://go.dev/dl/
go version
```
