# Connecting apps to agnostic-LoRa-Net — the TCP bridge & tunnel protocol

This guide is for **app developers**. It explains how to get an application sending
and receiving data across an agnostic-LoRa-Net mesh: a Reticulum app like Sideband
(the node acts as an RNode), or your own custom app (a **tunnel** and a **TCP bridge**).

The backbone is *app-agnostic*: it moves opaque, addressed payloads between nodes and
never inspects them. Your app supplies its own format and encryption; the mesh just
delivers bytes from node A to node B (multi-hop, with link-layer retransmission). This
doc gives you exactly what you need to plug in.

---

## 1. The big picture

There are **two integration paths**, depending on what your app speaks:

| Your app | Path | How it connects |
|---|---|---|
| **Reticulum** (Sideband, MeshChat, `rnsd`, the Reticulum web client) | A | The node is an RNode (`kiss auto`). Use Reticulum's own `RNodeInterface` over USB or BLE. No bridge, no custom interface. |
| **Anything else** (your own protocol) | B | A node **tunnel** (USB serial or BLE) carrying `[destination-node][payload]` frames, optionally re-exposed over TCP by a bridge |

Path A needs **no protocol code in your app and nothing installed in Reticulum**. The
node reads each Reticulum packet's header and routes it across the mesh itself. Path B
gives you a raw, language-agnostic pipe, and sections 2 and 4 describe it.

For Path B, a node exposes a **tunnel**: a byte pipe (over USB serial *or* BLE) that
carries framed `[destination-node][payload]` messages into the mesh, and hands back
`[source-node][payload]` messages that arrive for it. A **TCP bridge** is a small host
program that connects to a node's tunnel and re-exposes it over TCP, so apps on the
network (including a phone over Wi-Fi) can reach the mesh.

```
   your app  ──TCP (Wi-Fi/LAN)──►  bridge host  ──USB serial or BLE──►  LoRa node ──► mesh ──► …
  (phone/PC)                      (RPi / PC / Termux)                  (RAK4631, XIAO, …)
```

> **Reality check — bandwidth.** This is LoRa: ~0.7–1 kbit/s at the default PHY
> (SF11/BW250). It's built for small, addressed messages (chat, telemetry, control),
> not bulk transfer. A 2 KB payload takes ~50 s. Design accordingly.

---

## 2. The tunnel protocol (Path B)

### 2.1 Transports

A node's tunnel runs over either:

- **USB serial** — 115200 8N1. Send the text line `tunnel\n` once to switch the node's
  console into binary tunnel mode. (The node keeps emitting human-readable log lines;
  see framing below — they're harmless.)
- **BLE** — the Nordic UART Service (NUS). Service `6e400001-…`, write char
  `6e400002-…`, notify char `6e400003-…`. Tunnel mode is automatic once connected. BLE
  is **PIN-paired** — see §5.

The framing is identical over both.

### 2.2 Framing: HDLC

Messages are delimited with HDLC (the same framing Reticulum's `PipeInterface` uses):

- Frame boundary byte: `FLAG = 0x7E`
- Escape byte: `ESC = 0x7D`, escape mask `0x20`
- To encode a frame: emit `FLAG`, then each payload byte (replacing `0x7E`→`0x7D 0x5E`
  and `0x7D`→`0x7D 0x5D`), then `FLAG`.
- To decode: sync on `FLAG`; collect until the next `FLAG`; un-escape. **Bytes that
  appear outside a frame are ignored** — this is why the node's log lines (plain ASCII,
  never containing `0x7E`/`0x7D`) don't corrupt the stream.

### 2.3 Frame contents

Inside each HDLC frame is a **typed, length-prefixed address** followed by the opaque
payload:

```
frame body := [ u8 addr_type ][ u8 addr_len ][ addr bytes … ][ payload bytes … ]

  addr_type 0x01 = LOCATOR   node id (the mesh address). addr_len = 4 today; it becomes
                             16 when node ids widen to a pub-key hash (see
                             docs/identity-vs-locator.md §6) — same frame, longer addr.
  addr_type 0x02 = IDENTITY  reserved — send to an app identity and let the node resolve
                             it to a locator. NOT live yet; do not emit.

outbound (host → node):  addr = dst_node_id  → mesh delivers to that node
inbound  (node → host):  addr = src_node_id  ← arrived from that node
```

> **Why typed + length-prefixed:** the address width can grow (4→16 B) without a
> flag-day, and identity-addressed delivery can be added as a *type*, not a redesign.
> Always read `addr_len` rather than assuming 4 bytes.

- **Node ids** are the mesh addresses (4 bytes today). Each node prints its own id in its
  serial banner/heartbeat (`node=9828F51B`) and advertises BLE as `AgnLoRa-<id>`. You
  address a peer by its id; discovering ids is your app's concern (announce, directory,
  config).
- **Payload size:** keep it under ~178 bytes to ride one LoRa frame. The node will
  **automatically fragment & reassemble** larger payloads (up to 8 KB) using its internal
  SAR layer with a CRC + missing-fragment retransmit — transparent to you, just slower.

### 2.4 Reliability

The mesh does **per-hop** ARQ (each LoRa hop is acked + retried). It does **not**
provide end-to-end delivery guarantees for a single raw packet — a packet lost beyond
the hop-retry limit is dropped. So:

- If you use **Reticulum** (Path A), you get RNS's end-to-end reliability on top.
- If you build a **custom** app (Path B), add your own acknowledgment/retry for anything
  that must arrive.

---

## 3. Path A: Reticulum apps (the node is an RNode)

With KISS RNode mode on, the node presents itself to the host as a stock RNode.
Reticulum's built-in `RNodeInterface` talks to it unmodified. The mesh still does the
routing (multi-hop, per-hop ARQ); the host just sees an RNode.

### 3.1 Turn it on

From the node's console (USB serial or BLE console):

```
kiss auto        # persisted; the node boots into RNode mode
kiss             # show the current setting
kiss off         # back to the normal console (persisted)
```

In `kiss auto` the node reads each Reticulum packet's header and routes it by
destination: unicast to the node a destination was learned from, link traffic to the
node that sent the LINKREQUEST, proofs back along the reverse route. Announces and
plain packets are sent by unicast to every node that has sent Reticulum traffic
and to one other node in turn, under an airtime budget, and
the latest announces are replayed to a host that connects later. The console command
`rns` shows what the node has learned. The mesh's own radio settings stay in force.

Ahead of each packet the node reports RSSI and SNR, as a stock RNode does. They are for the
last radio hop: for a relayed packet that is the relay nearest to you, not the sender. A packet
that came in several fragments has the values of the last one to arrive.

It also sends one frame of our own, command `0xE1`, with one byte: the number of radio hops the
packet took, 1 when it was heard from its origin. RNS skips commands it does not know. This is
not the RNS hop count. RNS sees the mesh as a single link, and a packet whose RNS hop count
included our relays would be dropped or misdirected.

While KISS mode is on, USB console text is silenced (the host must see only KISS
frames). To get the USB console back send KISS command `0xFF`; RNode mode resumes when the port is
closed or the node restarts;
`kiss off` over the BLE console clears the persisted setting.

### 3.2 USB: `rnsd` or any Reticulum app on the host

Add an `RNodeInterface` to `~/.reticulum/config`:

```ini
[[Mesh Node]]
  type              = RNodeInterface
  interface_enabled = yes
  port              = /dev/ttyACM0
  frequency         = 906625000
  bandwidth         = 62500
  txpower           = 14
  spreadingfactor   = 7
  codingrate        = 5
```

The radio values are not applied. The node echoes frequency, bandwidth, TX power and
spreading factor back so Reticulum accepts the interface, and uses the mesh's own PHY.
Reticulum aborts if the echo differs from what it sent, so there is nothing to tune
here; the node answers whatever is configured. The coding rate is not checked.

### 3.3 BLE: Sideband, the web client, other phone apps

With BLE enabled (`ble on`, PIN from `blepin`) and `kiss auto` set, the node advertises
as `RNode <node name>` (`RNode <first 4 hex of the node id>` if it has no name), which
RNode-capable apps look for. An app set to the exact old name must be changed after a rename. Pair it in
the phone's Bluetooth settings with the node's 6-digit PIN first, then pick the RNode
in the app (Sideband, or the Reticulum web client at
https://thatsfguy.github.io/reticulum-webclient/ over Web Bluetooth). For `rnsd` on a
host with Bluetooth, set `port = ble://RNode <node name>` in the `RNodeInterface` section.

A USB host and a BLE host are not served at once: a BLE host that has completed the
RNode handshake takes delivery. Run the node you attach to a host on its own, and use
a different node for the bridge in section 4.

### 3.4 Fixed-peer TNC mode: `kiss <node-id>`

`kiss <node-id>` (persisted) is the older, simpler mode. KISS carries no destination,
so every data frame goes to the one configured peer, like a radio link; stock KISS
software can use it as a plain TNC. The node still answers the RNode handshake, so an
`RNodeInterface` works here too, but routing is point-to-point instead of by
destination. Inbound mesh deliveries arrive as KISS data frames with the source id
dropped. Prefer `kiss auto` for Reticulum.

---

## 4. Path B — custom apps (any language)

If your app isn't Reticulum, the bridge is a **transparent byte relay**: it copies bytes
between a TCP socket and the node's tunnel, in both directions. Because HDLC frames are
self-delimiting, the relay doesn't even parse them — your app speaks the §2 framing over
the TCP socket exactly as if it were wired to the node's serial port.

```
 your app ──TCP──► [ relay: copy bytes both ways ] ──serial/BLE──► node ──► mesh
```

### 4.1 The shipped relay — `scripts/tcp_bridge.py`

The repo ships a production version of the relay below:

```bash
python3 scripts/tcp_bridge.py                  # first /dev/ttyACM*, listen 0.0.0.0:7878
python3 scripts/tcp_bridge.py --port /dev/ttyACM1 --listen 0.0.0.0:7878
```

It accepts **multiple TCP clients** (node output fans out to all; each client's
input is reassembled into whole HDLC frames / console lines and written under a
lock, so clients can never interleave bytes mid-frame), and **reconnects the
serial side forever** — a node reboot is just a gap. Clients speak exactly the
§4.2 framing; console text lines work over the same socket (send `info\n`,
read the reply).

> **Pick a bridge node without a phone attached**: when a BLE client is
> connected, the node delivers mesh traffic to BLE in preference to USB — the
> bridge's clients would see console output but not deliveries. One node, one
> host.

### 4.1b Minimal reference relay (single client, for porting)

```python
#!/usr/bin/env python3
# Transparent TCP <-> node-tunnel relay. App speaks HDLC [type][len][dst][payload] over TCP (§2.3/§4.2).
import socket, threading, serial

NODE_PORT, NODE_BAUD = "/dev/ttyACM0", 115200
LISTEN = ("0.0.0.0", 7878)

ser = serial.Serial(NODE_PORT, NODE_BAUD, timeout=0.1)
ser.dtr = True
ser.write(b"tunnel\n")            # enable USB tunnel mode (harmless if already on / over BLE)

srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(LISTEN); srv.listen(1)
print("relay listening on", LISTEN)

while True:
    conn, addr = srv.accept(); print("client", addr)
    alive = [True]
    def n2t():
        while alive[0]:
            d = ser.read(256)
            if d:
                try: conn.sendall(d)
                except OSError: break
    t = threading.Thread(target=n2t, daemon=True); t.start()
    try:
        while True:
            d = conn.recv(256)
            if not d: break
            ser.write(d)
    except OSError: pass
    alive[0] = False; conn.close()
```

(Production: handle multiple clients, reconnect the serial, and fan-out/back-pressure
as needed. For BLE instead of serial, swap the `serial` calls for a BLE-NUS client such
as `bleak`, writing to char `6e400002-…` and subscribing to `6e400003-…`.)

### 4.2 App side — encode/decode the framing

Pseudocode your app implements on the TCP socket:

```
LOCATOR = 0x01

SEND(dst_id, payload):                        # payload ≤ ~178 B for one hop; node SARs larger
    loc   = u32_le(dst_id)
    frame = byte(LOCATOR) + byte(len(loc)) + loc + payload
    socket.write( hdlc_encode(frame) )

ON RECEIVE (run an HDLC decoder over the incoming TCP byte stream):
    for frame in hdlc_decode(stream):         # decoder ignores non-frame bytes (node logs)
        if len(frame) < 2: continue
        addr_type, addr_len = frame[0], frame[1]
        if addr_type != LOCATOR or len(frame) < 2 + addr_len: continue
        src_id  = le_uint(frame[2 : 2+addr_len])     # read addr_len bytes — DON'T assume 4
        payload = frame[2+addr_len :]
        deliver(src_id, payload)              # your app's message

hdlc_encode(data):  FLAG + escape(data) + FLAG          # FLAG=0x7E, ESC=0x7D, mask 0x20
hdlc_decode:        sync on FLAG; collect to next FLAG; un-escape; discard out-of-frame bytes
```

That's the whole contract. Anything you put in `payload` is delivered verbatim to the
app on the destination node — bring your own encryption.

### 4.3 Recommended secure layer — `aln_session` (custom apps only)

A Path-B app has **no end-to-end crypto unless it brings its own**. Rather than
have every integrator hand-roll one, this repo ships a small, vetted session
library — [`hostlib/aln_session`](../hostlib/README.md) — that you drop in as the
`payload` of the frame above. It gives you, by default:

- a Noise handshake (X25519 + ChaCha20-Poly1305 + HKDF, `IK`/`XX`) with mutual
  authentication and forward secrecy,
- **~21 B overhead** per message after the one-time handshake (a 2-byte flow id
  replaces a 16-byte app-level id in the steady state),
- replay rejection, counter resync after loss, HKDF rekey, and
- Ed25519 **delivery proofs** equivalent to the mesh's cryptographic receipt.

It runs entirely on the bridge host: **zero node firmware change, zero
mobile-app change**. The node still routes by the 16-byte node id in the tunnel
envelope; the flow id and all crypto live inside the opaque `payload`. See
[`hostlib/examples/session_over_tunnel.py`](../hostlib/examples/session_over_tunnel.py)
for the exact wire path, and [`hostlib/README.md`](../hostlib/README.md) to get
started.

> **Reticulum / LXMF apps: do NOT use this.** Reticulum already provides
> session-oriented end-to-end crypto, and an LXMF app's value is wire
> compatibility with the wider Reticulum network — a parallel crypto stack would
> break that. `aln_session` is for **non-Reticulum custom apps** only. If you're
> on Path A, you already have Reticulum's crypto and need nothing here.

---

## 5. Operational notes

- **Node prep.** For USB the Path B relay sends `tunnel\n` to enter tunnel mode. For
  BLE, the node must have BLE enabled and be **paired** first: connect over USB and run
  `ble on`, read the 6-digit PIN (`blepin`, or it's in the heartbeat / the web page (`web/index.html`)),
  then pair your phone/host. See the main `README.md` BLE section.
- **Addressing & discovery.** Node ids are fixed per chip (printed at boot / in
  `AgnLoRa-<id>`). How an app learns peer ids is up to it — static config, an announce,
  or a directory. (On Path A the node learns destinations from Reticulum announces.)
- **Multiple nodes / multi-hop.** The mesh routes between nodes for you; the bridge only
  needs a link to *one* node. A payload addressed to a distant node is forwarded
  hop-by-hop automatically.
- **Throughput.** Keep messages small and infrequent. The node fragments larger payloads
  (≤8 KB) transparently but each fragment is ~2 s of airtime.
- **Security.** The backbone does not encrypt payloads: apps must (Reticulum does by
  default). BLE access to a node is PIN-gated; the LoRa side is open by design
  (app-layer crypto is the boundary).

---

## 6. Protocol summary (cheat sheet)

```
Transport:   (Path B) USB serial 115200 8N1 (send "tunnel\n" once) | BLE NUS 6e400001/2/3 (paired)
Framing:     HDLC   FLAG=0x7E  ESC=0x7D  ESC_MASK=0x20
Frame body:  [u8 addr_type][u8 addr_len][addr LE][payload]   (addr_type 0x01=LOCATOR; 0x02=IDENTITY reserved)
             out → addr = dst node id      in ← addr = src node id   (read addr_len; 4 B now, 16 B later)
Node id:     mesh address (4 B today, hex e.g. 9828F51B); BLE name AgnLoRa-<id>
Payload:     ≤ ~178 B = 1 hop frame; up to 8 KB auto-fragmented (SAR + CRC + retransmit)
Reliability: per-hop ARQ only — add end-to-end ACK yourself, or use Reticulum (Path A)
Path A:      `kiss auto` on the node; Reticulum RNodeInterface over USB serial or BLE (port = ble://RNode <node name>)
Path B:      tunnel as above; scripts/tcp_bridge.py relays it over TCP
```
