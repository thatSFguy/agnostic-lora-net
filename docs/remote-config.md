# Remote node configuration & the network-wide retune protocol

This note specifies how node configuration — especially the radio PHY (frequency,
bandwidth, spreading factor, coding rate, sync word, TX power, preamble) — is changed
**locally today** and **remotely over LoRa** once the Tier‑1 central controller exists.
It also defines the **safety protocol** the central node MUST follow for a network-wide
retune, because a careless PHY change can strand nodes.

> Status (2026-06): the **local** path (USB / BLE console, plus the `rlmctl` dashboard's
> Configure tab) is implemented and persisted. The **signed remote** path now ships for
> POWER / CONFIRM / BLOCK / UNBLOCK (Ed25519, replay-countered, byte-identical Go signer
> in `controller/internal/sign` ↔ firmware `lib/mesh/control`; auto-revert rails), plus
> **RETUNE** (remote PHY change — `rlmctl` dashboard **Retune** tab or the `retune` console
> command; the node stages the PHY, turns BLE on, ACKs, reboots; **no** auto-revert). Signed
> **ROUTE override** is still TODO. The network-wide retune safety protocol below applies to
> every retune, local or remote.

---

## 1. What is configurable

| Setting | Console | Network-wide? | Notes |
|---|---|---|---|
| Frequency (`freq_hz`) | `rf freq <hz>` | **yes — critical** | all nodes must match |
| Bandwidth (`bw_hz`) | `rf bw <kHz>` | **yes — critical** | all nodes must match |
| Spreading factor (`sf`) | `rf sf <5..12>` | **yes — critical** | all nodes must match |
| Coding rate (`cr`) | `rf cr <5..8>` | yes | 4/5 … 4/8 |
| Sync word (`sync`) | `rf sync <0xNN>` | yes | network “colour” |
| Preamble (`preamble`) | `rf preamble <syms>` | yes | RX must match |
| TX power (`power_dbm`) | `rf power <-9..22>` | **no** | per-node, safe to change alone |
| BLE enable / PIN | `ble on\|off`, `blepin …` | no | per-node |

“Critical” = changing it on one node **without** changing it on the others makes that
node deaf to the network. TX power is the one PHY knob that is always safe to tune
independently.

Edits are **staged** (`rf <field> <val>`) and committed atomically with `rf apply`,
which reconfigures the SX1262 and persists the result (save-if-dirty, to minimise flash wear).
`rf revert` discards staged edits; `rf default` stages the compile-time network
defaults. `rf show` prints the active config in a machine-parseable line:

```
[rf] freq_hz=904375000 bw_hz=250000 sf=11 cr=5 power_dbm=14 sync=0x4D preamble=16 (active)
```

the web page (`web/index.html`) reads that line on connect to pre-fill the form with the node's
current settings, and surfaces TX power as a dedicated slider.

---

## 2. Local configuration (today)

Two out-of-band transports, identical command set:

- **USB serial** — the web page (`web/index.html`) (Web Serial) or any terminal at 115200.
- **BLE** — pair (PIN), then the *same* console over the Nordic UART Service. The NUS
  carries two channels on one characteristic, told apart with no ambiguity: bytes inside
  `0x7E`-delimited HDLC frames are the mesh **tunnel**; plain text lines ending in `\n`
  are **console commands**, and responses come back over BLE. the web page (`web/index.html`) can
  connect over BLE (Web Bluetooth) as well as USB. *(BLE cannot change its own security,
  so `ble`/`blepin` still require USB.)*

Local config is the ground truth and the recovery path: a node you can physically reach
can always be fixed over USB regardless of its radio state — and now over BLE too, which
is what makes the §4 field-fix step real.

---

## 3. Authenticated remote configuration (Tier‑1, over LoRa)

The central controller changes settings on a remote node by sending a **signed config
control packet** as opaque mesh payload addressed to that node:

```
ConfigCmd = { seq, target_node_id, op, params… }   // op ∈ {rf_set, rf_apply, ble_on(pin), ble_off, …}
Frame     = ConfigCmd || signature
```

Requirements:

1. **Authentication.** The node verifies `signature` against the **central node's public
   key**, provisioned at flash time (ties into the pub‑key node IDs of §3/§5). Only a
   correctly signed command is acted on; everything else is ignored. (Interim before PKI:
   an HMAC over a pre-shared key may stand in, but the signed-pubkey design is preferred
   and is what this targets.)
2. **Anti-replay.** A monotonic `seq` (persisted) rejects replayed/rolled-back commands.
3. **Apply semantics mirror the console.** `rf_set` stages, `rf_apply` commits + persists.
   The firmware seam already exists: a verified command calls the same
   `RadioHal::apply_config()` + `rf_save()` the console uses.
4. **Acknowledged.** The node returns a signed ACK with the resulting `rf show` so the
   controller can confirm the change took before moving on.

### 3.1 Signed SET: one setting per command (2026-12)

For unattended repeaters. `CTRL_SET` (cmd 7, `lib/mesh/control.h`) carries a key and a
32-byte zero-padded value (integers little-endian), signed and replay-countered like every
other control command: 119 bytes in all. The node applies and persists the setting and
answers with the usual ACK (`applied` = the key). A value it will not accept is logged at
the node and not acknowledged.

| key | setting | value | console equivalent |
|---|---|---|---|
| 1 | reboot | ignored | `reboot` |
| 2 | name | UTF-8, up to 20 bytes; all zero clears | `name <text>` |
| 3 | beacon period | u16 seconds, 5..600; 0 = automatic. **Network-coordinated** | `net beacon <s>` |
| 4 | retired (was a "mobile" flag) | refused | |
| 5 | idle sleep | u8 0/1 (see `docs/idle-power.md`) | `sleep on\|off` |
| 6 | low-battery cut-off | u16 cut-off mV, u16 resume mV; cut-off 0 = off | `lowbatt <cut> [<resume>]` |
| 7 | controller key | the 32-byte public key that replaces the current one | `ctrlkey <hex>` |
| 8, 9 | firmware manifest, install | see `lib/mesh/fwxfer.h` | |
| 10 | location | 4 bytes, a map cell; all zero removes it (3.3) | `loc <cell>\|off` |

Key 7 is signed by the key it replaces. A node given a key nobody holds can only be
recovered at its USB or BLE console, so `rlmctl` exposes it in the HTTP API only, behind
an explicit confirmation, and the all-zero key is refused.

Senders: `rlmctl set <id> ...`, the dashboard's "Node settings" card, and the map page's
"Node settings (signed)" panel.

### 3.2 Low-battery cut-off

`lowbatt <cut mV> [<resume mV>]` (2800..4000 mV; resume defaults to cut-off + 300 and
must be at least 150 above it). After three readings a minute apart under the cut-off the
node stops BLE, puts the radio to sleep and sleeps itself, reading the battery once a
minute; at the resume level it reboots into normal service. A key press at the USB
console also reboots it. Off by default. It acts only on a calibrated battery reading
(built in for most boards, `batt cal <mV>` on a generic Pro Micro) of at least 2500 mV, so a board with no battery on the sense pin never
trips it. While cut off the node hears nothing: it cannot be reached over LoRa until the
battery recovers.

### 3.3 Location

Optional, off by default, meant for repeaters. A location is one map cell about 1 km wide:
an S2 cell of level 13, made with [SixCell](https://github.com/thatSFguy/SixCell) and
written as 6 characters (`G22RD5`). The set-up page and the dashboard turn latitude and
longitude into the cell in the browser (`sixcell.js`). The node stores only the cell
(`lib/mesh/cell.h`).

The node adds the cell, 4 bytes, to its battery broadcast (about every 6 h) and to its
status reply, and sends a broadcast 3 s after the location changes. A node with a location
but no calibrated battery broadcasts too, with the battery marked unknown. Firmware up to
v0.18.0-78 ignores the extra bytes but still relays them. Like everything in telemetry the
cell is neither encrypted nor signed: anyone in range can read it.

Consoles and the controller see `[loc] <id> cell=G22RD5` (or `cell=none`) in `info` and
before every `[status]` line; `battdump` prints it for nodes that have one.

### 3.4 Settings in the status reply

Since v0.20.0 (build 0.19.0-6) a status reply also carries the settings it did not show before: the
low-battery cut-off and resume level, the beacon interval and sleep (7 bytes after the cell,
whose 4 bytes are then always sent, zero for none; `lib/mesh/telemetry.h`). They cost
nothing unasked: a node sends a status reply only to a status query, at most once per
cool-down. The gateway prints them before `[status]`:

    [set] <id> lowbatt=3300/3600|off beacon=120|auto sleep=0|1 board=rak-4631-nrf52840

The desktop app and the set-up page fill their setting fields from it. A node with older
firmware sends no `[set]` line; readers older than it ignore the extra bytes. The room they
take can leave one neighbour fewer in a reply that was already full.

After the settings comes one byte for the board the firmware was built for
(`lib/mesh/board_id.h`), printed as `board=` with the board's name, or `board=#<number>` when
it is newer than the gateway's firmware. `info` prints it as a `board` line. The app and the
set-up page use it to choose the image for a firmware update. Both the node and the gateway
need firmware that has it.

This means **no new radio code** is needed for remote config — only the signed-control
envelope and key handling. The risky part isn't applying a setting; it's applying a
*critical* one network-wide. That's §4.

---

## 4. Network-wide retune — the safety protocol (central node MUST follow)

Changing a **critical** parameter (frequency / bandwidth / SF) across the whole network
is the dangerous operation: if a node doesn't take the new PHY (missed command, bad
flash, power glitch, half-applied), it is left on the **old** PHY and can no longer hear
the controller to be corrected — it's stranded and needs a physical visit.

To bound that risk, **before** pushing any critical retune the central node MUST:

1. **Open a BLE rescue channel with a fixed, known PIN.** Remotely command every node
   `blepin <fixed-network-PIN>` then `ble on`. Now every node is reachable out-of-band
   over BLE with a PIN the operator already knows — independent of the LoRa PHY.
   *(Primitives exist today: `blepin`, `ble on`. The fixed PIN is an operational choice,
   distributed to field operators ahead of the retune.)*
2. **Push the retune** (`rf_set …` → `rf_apply`) to all nodes and collect ACKs.
3. **Reconcile.** Nodes that ACK on the new PHY are good. Any node that does **not**
   re-appear on the new PHY is presumed stranded.
4. **Field-fix stragglers over BLE.** An operator walks to each missing node, connects
   over BLE with the fixed PIN (LoRa-independent), and sets the correct PHY locally
   (`rf …` → `rf apply`). The node rejoins.
5. **Close the rescue channel.** Once the network is whole on the new PHY, the central
   node remotely commands `ble off` on all nodes (and optionally rotates the PIN back to
   a per-node random one with `blepin random`), returning to BLE-off-by-default.

> The BLE rescue channel is the *insurance*: enabled **before** the change so it's already
> up if the change fails, and torn down **after** the network is confirmed healthy. It is
> never the primary path — it exists only so a failed retune is a walk to the node, not a
> bricked network.

### Ordering invariant
`enable BLE rescue (fixed PIN)` → `retune` → `reconcile/field-fix` → `disable BLE rescue`.
Never retune first; the rescue channel must exist *before* the node can fall off-air.

---

## 5. Firmware seam (where this plugs in)

- `RadioHal::apply_config(const RadioCfg&)` / `RadioHal::config()` — live PHY reconfig +
  readback (`src/radio_hal.*`).
- `rf …` console + `rf_save()`/`rf_load()` persistence — `src/main.cpp`.
- `ble on|off`, `blepin …` + persistence — `src/main.cpp` (the BLE rescue primitives).
- **Config-over-BLE** — `ble_poll()` demuxes the NUS into tunnel frames vs. text console
  lines; `console_exec()` routes command output back to the source transport. So the §4
  field-fix-over-BLE step works today.
- **TODO (Tier‑1):** signed control-packet verify/ACK + the central-node orchestration of
  §4. The data-plane, apply paths, and out-of-band rescue console are already in place.
