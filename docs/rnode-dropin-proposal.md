# Proposal: an ALN node as a drop-in RNode for Reticulum apps

> **[PROPOSAL — nothing here is built.]** Written 2026-12-13 from a read of the repo at
> `de7f66b` and from results in a sibling gateway project (a Reticulum gateway on a Linux
> host that learns destinations from announces and presents itself to the phone app as an
> RNode over Bluetooth). Figures marked *estimate* are calculated, not measured.

## The idea

Reflash a Meshtastic- or MeshCore-class node with ALN and have **any Reticulum app connect
to it as if it were an RNode**: no ALN-specific code in the app, no `register` / `resolve`,
no tunnel envelope. The app runs Reticulum as it always does; the node stands where the
LoRa modem would, and the ALN mesh carries the packets with link-quality routing instead
of Reticulum's flooding over a shared channel.

It replaces the **RNode**, not Reticulum. Identities, encryption, links and LXMF stay in
the app.

## Why today's interface is a separate method

The mesh routes on 16-byte node ids and never looks inside a payload (`Agent.md` §1,
`lib/mesh/locator_dir.h`). An RNode link is a broadcast pipe with no addressing. So the
tunnel (`src/main.cpp`, envelope `[addr_type][addr_len][addr][payload]`) makes the client
name the node for every packet, and `docs/INTEGRATING-AGNOSTIC-LORA-NET.md` §8.2 gives the
client the work that follows from it:

- register its destination hashes, and re-register;
- learn "announce destination → source node" and keep a reverse table for proofs;
- pin link traffic to the node the LINKREQUEST came through;
- fan announces and plain packets out by unicast, since the mesh will not flood them.

Every app has to implement that, correctly, before it works at all. The proposal moves it
into the node, once.

## What the node would do

1. **Answer as an RNode on the client link.** KISS framing is already there
   (`lib/mesh/kiss.h`, USB only, one fixed destination). Add the RNode commands an app
   sends at start-up (detect `0x08`, frequency, bandwidth, TX power, SF, CR, radio state,
   firmware version, platform, MCU, board): answer them, echo the radio settings back
   without applying them, and carry Reticulum packets in command `0x00`. Offer it on the
   BLE UART service as well as USB. Apps do not all wait for replies, but RNS itself
   (1.6.2, `RNodeInterface.py`) closes the port without a detect reply, panics on a
   firmware version below 1.52, and takes the interface down unless the echoed frequency
   (within 100 Hz), bandwidth, TX power, SF and radio state match what it set. Coding rate
   is not compared.

   **Status:** the USB half is implemented and host-tested (`lib/mesh/rnode.h`,
   `test/test_rnode`), and on a Pro Micro RNS 1.3.5's own RNodeInterface detects
   it, reads firmware version, platform and MCU, validates the echoed radio settings and
   brings the interface online. The first run showed the KISS decoder dropping every
   second frame of RNS's detect sequence (frames separated by a single FEND); fixed in
   `lib/mesh/kiss.h` and confirmed on the board. A second fault surfaced with two nodes:
   in KISS mode received mesh data was never handed to the USB host (only `tunnel` mode
   and BLE counted as a host bridge), so a KISS host could send but not receive. With that
   fixed, two Pro Micros one hop apart, each behind a stock RNodeInterface, carried an RNS
   announce, a path and a proven packet (path in 3 s, probe delivered and proved in 2 s on
   the first attempt, at 906.625 MHz / BW 62.5 / SF7). Multi-hop is untested. USB console
   text is silenced while in KISS mode, because RNS reads any text that follows a command
   reply as a new command; the boot banner still prints before the gate engages.
2. **Read just enough of a Reticulum packet to route it.** Header flags, destination hash,
   packet type and context; nothing is decrypted. From a client: learn the destinations it
   announces (they live here). From the mesh: learn "destination → node it came from".
   `locator_dir` is already this table (32 entries, ids up to 16 bytes, "fits an RNS
   hash"); today only `register` fills it. Its bindings are unsigned, so a binding learned
   from a passing announce is only as good as that announce: the node should check the
   announce's signature before learning from it, or anyone who can inject one can redirect
   a destination's traffic. That is an Ed25519 verify per new announce on the edge node
   (the node already verifies ALN announces; mind the stack, which that path has overflowed
   before).
3. **Apply the §8.2 rules itself:** unicast to the learned node when the destination is
   known; pin `link_id → node` on a LINKREQUEST in either direction; keep the reverse entry
   for proofs.
4. **Distribute announces, under a budget.** This is the hard part and the reason the mesh
   refuses to flood them (an LXMF announce is ~213–221 B). What worked in the sibling
   project:
   - hold announces and release them within a small, fixed share of airtime (2 % there);
   - drop repeats of an announce already carried recently;
   - keep the latest announce per destination and replay the set to a client when it
     connects, so a phone that was away needs no fresh flood to learn the network.

   Whether announces go by scoped broadcast or by unicast fan-out to known nodes is an open
   design choice; the budget is what matters.

## The principle this bends

`Agent.md`: the backbone "is never programmed per-app", applications ride as opaque
payload. Parsing Reticulum headers in the node breaks that if it goes into the mesh core.
It need not: keep it as a **client-side adapter** beside the tunnel in `src/main.cpp`
(or a new `lib/mesh/rns_edge.*`, host-testable like the rest), using the same
`tunnel_send` path underneath. Forwarding nodes still see opaque payload and route on node
ids; only the node a client is attached to interprets anything. The existing tunnel stays
for clients that want addressing in their own hands.

## Cost

- **Memory:** nRF52 builds are at about 36 % of app flash and 27 % of RAM
  (`docs/size-budget.md`). The destination table exists. The replay store for Reticulum
  announces is a **new** structure: `ann_cache[8]` in `src/main.cpp` holds ALN's own signed
  node announces, keyed by source node, and cannot be reused for it. At about 220 B per
  destination, 32 entries is about 7 kB. A link-pin table and the RNode command handler are
  small. *Estimate:* under 10 kB of RAM in all, inside budget, to be confirmed by the CI
  size check.
- **Bluetooth:** ALN is BLE-only and BLE is built only for nRF52. Apps would use their
  BLE RNode transport, not Bluetooth Classic. ESP32 boards (Heltec V4) could not serve a
  phone until BLE is built for them.
- **Pairing:** the current link requires MITM-protected pairing; an RNode-style connection
  should keep that.

## Throughput and radio settings

The default PHY is already 906.625 MHz / BW 62.5 kHz / SF7 (`1668c5d`), close to
MeshCore's narrow preset. *Estimate*, assuming coding rate 4/5: about 2.7 kbit/s raw,
against about 1.1 kbit/s for the SF11 / BW250 profile the integration guide's timings were
measured on (25 s link establishment, up to 117 s cold path setup). The price is link
budget: roughly 5 dB less sensitivity (*estimate*), so shorter hops.

**Those timings should be re-measured at the new default** before any claim is made.

What does not change: a LoRa frame carries at most 255 bytes, 214 of payload here, and a
Reticulum packet is up to 500. Full-size packets still go through SAR as several frames.
Large transfers stay slow next to a wider channel.

### Full-size packets: more than one transfer at a time (prerequisite)

SAR today carries one transfer per node in each direction. There is one outbound buffer
(`sar_buf`) and one `SarReassembler`, which starts over whenever the transfer id changes
(`lib/mesh/sar.h`), so fragments from two senders arriving interleaved discard each other.
Outbound, a queued packet waits for the previous transfer's DONE, or for the 10 s drain
grace (`TQ_DRAIN_GRACE_MS`) if it never arrives.

A tunnel client can pace itself around that. An unmodified Reticulum app cannot: with
links to two peers it will send and receive overlapping full-size packets as a matter of
course. Before the adapter is useful for anything beyond single-frame traffic, reassembly
has to be keyed by (sender, transfer id) with a small number of slots sized for a
500-byte packet rather than the 8 kB file buffer, and the outbound queue should not hold
a packet to one peer behind a transfer to another.

### Full-size packets: send the fragments as one burst

255 bytes is the LoRa format's limit, not ours: the packet's length field is one byte and
the SX126x buffer is 256 (`include/packet.h`, `MAX_PAYLOAD`). A 500-byte Reticulum packet
is three frames, and today SAR sends them stop-and-wait: each fragment fully sent and
ACKed before the next (`src/main.cpp`, "Pace the SAR send"), then a DONE round trip and
the queue drain grace. `include/packet.h` records the result: about 3–5 s through SAR
against about 0.9 s for a single frame.

Proposed: send a packet's fragments back to back and acknowledge the set once, with the
existing NACK path naming any that were missed. Each per-fragment ACK costs a turnaround
in both directions plus the ACK's own airtime, per hop; one acknowledgement per packet
removes all but the last. In the sibling project the same change on an FM channel (several
frames per transmission, one ACK after the last) took a 10 kB transfer from 157 s to 74 s.
That figure is from a different radio and MAC and is an indication only.

Things to settle:
- per hop or end to end: a relay can forward each fragment as it arrives, or collect the
  burst and send it on as one;
- the gap between fragments must cover the receiver's time to read out a frame and
  return to receive;
- a burst of three full frames is about 2.4 s on the air at the default PHY (*estimate*),
  which bears on the open dwell-time question in the README;
- other nodes must hold off for the whole burst, not just the frame they heard.

A smaller, separate saving: continuation fragments repeat the 41-byte header, mostly the
two 16-byte node ids. A short reference in their place would add about 30 bytes to each.
It does not get 500 bytes into two frames.

## Testing it without radios

`lib/mesh` already compiles and runs on a PC with injected time, and `test/test_mesh` has
a small synchronous distance-vector simulator. What is missing is a channel: airtime,
collisions, half-duplex timing, loss. The sibling project has a simulator with those and a
set of scenarios; the scenarios are worth rebuilding around ALN's real code:

- **forward and reverse paths that differ.** ALN chooses each direction's path from its
  own cost (Req 3), so paths differ by design, far more often than in a mesh with a
  symmetric cost. The reported failure of Reticulum on RNodes was exactly this: every node
  heard every other, yet when the reply took a different path the sender never got its
  proof. Measure delivery and proof return while the two paths differ;
- announce load as the node count grows, against the airtime budget;
- a client that connects late and must learn the network from the replay alone;
- link establishment and a multi-frame transfer across two and three hops.

## Suggested order

1. RNode command handling over USB KISS, one client, fixed destination as today: proves an
   unmodified app (or `rnsd` with an RNodeInterface) connects.
2. Destination learning and link pinning in a host-testable module, with unit tests driven
   by captured Reticulum packets.
3. Concurrent SAR reassembly, keyed by sender and transfer id: needed as soon as a
   client talks to more than one peer.
4. Announce handling with the airtime budget and the replay cache. Start with unicast
   fan-out to known nodes: it needs nothing new in the mesh core, where a scoped broadcast
   would.
5. The same over BLE.
6. Re-measure the §9 timings at the default PHY; then a three-node bench with paths that
   differ.
7. Fragment bursts, independently of the above: they speed up every SAR transfer, tunnel
   clients included.

## Open questions

- Scoped broadcast or unicast fan-out for announces, and what share of airtime they get.
- Table sizes: 32 destinations per node is small for a busy mesh; what evicts first?
- Does RNS's own RNodeInterface (not just the mobile app) accept the emulation? It is
  stricter about firmware version and radio-state echoes.
- Reticulum's timeouts: the app sees a one-hop link at the bitrate it configured, while
  the mesh may take several hops and tens of seconds. Do link establishment and proof
  timeouts survive that, and should the node report a pessimistic bitrate to stretch them?
  Not yet checked against the Reticulum source.
- Path requests (`DEST_PLAIN`): answer from the node's table instead of forwarding them?
- Whether the controller's global link view should inform announce distribution.
