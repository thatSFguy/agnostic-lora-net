# RLM: Reticulum LoRa Mesh

[![build](https://github.com/thatSFguy/reticulum-lora-mesh/actions/workflows/build.yml/badge.svg)](https://github.com/thatSFguy/reticulum-lora-mesh/actions/workflows/build.yml)
[![release](https://img.shields.io/github/v/release/thatSFguy/reticulum-lora-mesh)](https://github.com/thatSFguy/reticulum-lora-mesh/releases/latest)
[![status: alpha](https://img.shields.io/badge/status-alpha-blue)](#project-status)
MIT licensed.

- **[Flash and set up a node](https://thatsfguy.github.io/reticulum-lora-mesh/)**: the RLM web page, nothing to install
- **[Send messages](https://thatsfguy.github.io/reticulum-webclient/)**: the Reticulum web client, in the browser
- **[Downloads](https://github.com/thatSFguy/reticulum-lora-mesh/releases)**: firmware files and the desktop app

Both pages reach a node over Bluetooth or USB. Use Chrome or Edge on a computer; Chrome on Android works over Bluetooth.

> **Alpha, and ready to try.** It runs on real hardware, and the numbers below
> were measured on it. Alpha means the radio format can still change between versions, so
> update all your nodes together.
>
> **If you flash a board, please [say how it went](https://github.com/thatSFguy/reticulum-lora-mesh/issues/new/choose).**
> Working, partly working or not at all: each report helps the next person with that board.

**The goal of this project is Reticulum over LoRa.** That is what it is built, tested and
supported for.

It is a **standalone LoRa mesh network for [Reticulum](https://reticulum.network)**, made for
apps that connect to an RNode. **It is not compatible with RNode radios over the air:** every
radio in the network runs this firmware. Plug a node into a computer or pair it with a phone, and Reticulum, Sideband
or the [Reticulum web client](https://thatsfguy.github.io/reticulum-webclient/) use it as an ordinary RNode, with no change on the host.
Behind that node, the mesh routes each packet hop by hop to the node that serves its
destination, with acknowledgements and retries on every hop. The mesh carries the
packets as opaque bytes and never sees inside them.

What it adds to an RNode: the radios form a mesh by themselves. Repeaters need no
computer, every hop acknowledges and retries, and nodes are managed and updated over
LoRa ([comparison](#compared-with-a-stock-rnode)).

What is different from Meshtastic, MeshCore and a plain RNode network: **routing by
measured link quality, with an independent path for each direction.** A link that works
well one way and badly the other is used in the good direction, not discarded.

![A phone reaches a companion node over Bluetooth; companions and repeaters relay over LoRa; another companion hands packets to a computer over USB](docs/img/roles.svg)

## Quick start

No toolchain needed. Flashing and setup run in the browser (Chrome or Edge; Web Serial
and Web Bluetooth need a Chromium browser).

**1. Get boards.** Two or more, in any mix:

| Board | How far it has been tried |
|---|---|
| RAK WisBlock 4631 | the most tested |
| Seeed XIAO nRF52840 + Wio-SX1262 | the most tested |
| Generic Pro Micro nRF52840 + SX1262 | the most tested |
| Seeed XIAO ESP32-S3 + Wio-SX1262 | tested on the bench, Bluetooth included |
| LilyGo T-LoRa V2.1-1.6 | tested on the bench |
| Seeed Wio Tracker L1 / L1 Pro (not the L1 Pro 1W, a different board) | run by its contributor |
| Seeed SenseCAP T1000-E | little hardware time: **reports welcome** |
| Heltec V4 | little hardware time, Bluetooth not tried: **reports welcome** |
| Heltec V3 | new, pins checked against MeshCore's: **first report wanted** |
| WHY2025 badge (ESP32-C6, after the radio mod) | starts and sets up its radio (first report); not yet heard by a second node |
| LilyGo T-Deck / T-Deck Plus, with a [messenger](deck/README.md) on its screen | experimental: messages both ways and pictures received on a T-Deck. Battery life and the Plus not tested yet: **reports welcome** |
| Seeed SenseCAP Solar Node P1 / P1-Pro | new, pins checked against MeshCore's: **first report wanted** |
| Heltec T114 | new, pins checked against MeshCore's: **first report wanted** |
| RAK WisBlock 3401 + 13302 1 W radio | new, setup copied from MeshCore's: **first report wanted** |

Flashed one of these? **[Tell me how it went](https://github.com/thatSFguy/reticulum-lora-mesh/issues/new?template=board_report.yml)**,
also when it simply worked. I do not own every board, so your report is what moves it up this list.

The RAK3401's amplifier turns the radio's 22 dBm into about 1 W, more than many regions allow with
a gain antenna. Its power setting is what goes into the amplifier, so lower it if you need to.

**2. Flash.** Open **<https://thatsfguy.github.io/reticulum-lora-mesh/>**.
Pick your board and follow the two steps: ① connect the serial port (the page
reboots the board into its bootloader), ② pick the bootloader port that appears
and flash. ESP32 boards flash on the same page via ESP Web Tools. (UF2
drag-and-drop is the fallback for nRF52.) Flash **every node with the same
version**: the radio format can still change between releases.

**3. Set the node up (same page).** The *Set up* step talks to the node over USB.
Decide what the node is:

| | Companion | Repeater |
|---|---|---|
| What it does | a phone or computer attaches to it | relays only, usually on solar |
| Reticulum (RNode mode) | **on** | off |
| Bluetooth | on for a phone, with its pairing PIN | off |
| Sleep | off | **on** |
| Low-battery cut-off | not needed | set; on a generic Pro Micro calibrate the battery first |
| Controller key | optional | **set it**, or you cannot change the node later without a cable |

Each node makes its own keypair on first boot, so there is nothing to pre-share. The
radio defaults are built in (**906.625 MHz, 62.5 kHz, SF7**, US 915 band), so freshly
flashed boards land on the same channel. Retune on the same page if your region needs it.

**4. Power up.** Nodes find each other by beacon, measure link quality in each
direction, and route automatically. Check from the page's console: `status` lists
neighbours with live RSSI and SNR.

**5. Use it.**
- **Messages from a browser.** Open the
  **[Reticulum web client](https://thatsfguy.github.io/reticulum-webclient/)**, connect
  over Bluetooth to a companion (it advertises as `RNode <its name>`; pair with the PIN from
  step 3), and you have end-to-end encrypted LXMF messages, images and files across
  the mesh. This is the quickest end-to-end test.
- **Sideband or another Reticulum app on a phone.** Pair with the companion, then pick
  it as a Bluetooth RNode.
- **A computer.** Plug a companion in and add a stock `RNodeInterface` on its serial
  port to your Reticulum config. No extra software to install. See
  [`docs/reticulum.md`](docs/reticulum.md).
- **A map and remote settings (optional).** The
  [`rlmctl` controller](#control-plane--the-rlmctl-controller) tethers to any node over
  USB and serves a dashboard with a live map, link quality, telemetry and signed remote
  settings:
  ```bash
  cd controller && go run ./cmd/rlmctl -port /dev/ttyACM0 -http :8080
  ```

Per-board notes, USB under WSL and troubleshooting:
[`docs/hardware-bringup.md`](docs/hardware-bringup.md).

## How it works

### Routing

![Four nodes. Every link has a quality figure for each direction. Traffic from A to D goes through B; the return goes through C because B receives D poorly](docs/img/routing.svg)

Every node measures how well it hears each neighbour and learns from the neighbour's
beacons how well it is heard. Those two figures are kept apart. Routes are distance
vector (Babel style), computed for each direction on its own, so the way out and the
way back may use different relays. Beacons are signed, and a node id is the hash of the
node's public key, so a node cannot claim another's address.

### Frames

![Byte layout of three frame types, drawn to scale against the 255-byte limit](docs/img/frames.svg)

A LoRa frame is at most 255 bytes. A packet that fits goes in one frame. A larger one
is cut into fragments of 168 bytes, reassembled and checked at the far end. A node
accepts host packets of up to 512 bytes, which covers Reticulum's 500, and can hold ten
of them at once, enough for a full Reticulum transfer window.

### Reliability

![Timeline of a 500-byte packet sent as three fragments, with and without per-fragment acknowledgements](docs/img/burst.svg)

Each hop acknowledges what it receives and the sender retries what is not acknowledged.
To a direct neighbour, the fragments of one packet go out as a burst with a single
acknowledgement. The receiver asks again for any fragment that is missing, and confirms
the whole packet when it is complete. Before a node starts a new exchange it listens,
then waits a short random time, so two nodes that both have something to send rarely
start together.

### Measured

At the default radio settings (62.5 kHz, SF7), on the bench, nodes a few metres apart:

| What | Result |
|---|---|
| 380-byte Reticulum echo, there and back, one hop | 5.5 to 6.4 s |
| 2 kB Reticulum resource, one hop | 20 to 22 s |
| 2 kB resource through one relay | 47 to 48 s |
| 20 kB image from a phone over Bluetooth, one hop | 168 s (about 120 bytes a second), no parts re-requested |
| Short LXMF message from a phone, delivered and confirmed | 8 to 12 s |

These settings favour range over speed. A wider bandwidth is faster and reaches less far.

### How large a mesh

The largest mesh tried so far is five nodes on a bench. The limits below come from the
firmware's table sizes and from airtime arithmetic, not from a large deployment.

| Limit | Value | Set by |
|---|---|---|
| Nodes a node can route to | 64, so about 65 nodes in one mesh | table size in firmware (RAM) |
| Direct neighbours of one node | 32 | table size in firmware (RAM) |
| Hops | 16 | routing constant |
| Reticulum destinations one companion keeps track of | 32, and 8 links at once | table size in firmware (RAM) |
| Nodes within radio range of each other | a few tens at most | airtime |

The table sizes are compile-time constants chosen to fit the nRF52840's RAM budget
([`docs/size-budget.md`](docs/size-budget.md)). Node ids are 16 bytes, so the wire format
itself does not limit the node count.

Airtime is the limit that arrives first. Every node sends a signed beacon about every
40 s at the default settings, and a full beacon is about 0.8 s on air, so each node
within earshot can take up to 2 % of the channel before any traffic. Twenty nodes that
all hear each other would spend up to 40 % of the airtime on beacons. A beacon also
carries only about three routes, so a large routing table takes many beacon periods to
spread, and the mesh reacts to changes more slowly as it grows. A mesh spread out over
distance, where each node hears only a few others, gets much closer to the table limits
than one where every node hears every other.

## Why not just Meshtastic / MeshCore?

Same radios, same physics, different job. Meshtastic and MeshCore are complete
messengers. This is a transport for Reticulum, which brings the encryption, the
addressing and the apps.

| | Meshtastic / MeshCore | **RLM** |
|---|---|---|
| Encryption | AES channel keys; public-key DMs | **Reticulum end to end**; the mesh only sees opaque bytes |
| Delivery confirmation | optional, non-cryptographic ACK | **cryptographic delivery proof** from the recipient (Reticulum) |
| Large payloads | short messages; no file transfer | **images and files** as Reticulum resources (20 kB image measured above) |
| Routing | managed flooding: every node rebroadcasts | **distance vector on measured link quality**, a separate path per direction |
| Channel access | carrier sense + random backoff | listen before talk (hardware CAD) + a random contention window |
| Reliability | flood + optional ACK/retry | per-hop ACK and retry, end-to-end repair of missing fragments, duplicate suppression |
| Addressing | device-derived node ids (+ public keys) | **self-certifying**: 16-byte node id = `blake2b(Ed25519 public key)`, signed announces |
| Hosts | its own phone app | **anything that speaks RNode**: Reticulum, Sideband, the web client |
| Remote management | admin channel / app | **Ed25519-signed commands over LoRa**: name, beacon period, sleep, low-battery cut-off, location, TX power, retune, reboot, key rotation |
| Telemetry | built-in device telemetry | battery, per-neighbour RSSI/SNR and quality, neighbour tables, and an optional location (a map cell of about 1 km); shown on a live map |

The honest trade: a short text is about four times larger on air than Meshtastic's
(about 200 bytes against 50). That is the cost of Reticulum's end-to-end encryption and
proofs, not of the mesh.

## Status

Bench-validated on RAK4631, XIAO nRF52840 + Wio-SX1262 and Pro Micro nRF52840 + SX1262
boards. One Pro Micro has run as an unattended mast-top repeater since v0.18.0.

| Capability | Where |
|---|---|
| Non-blocking SX1262 / LR1110 transport | `radio_hal.*` |
| Neighbour discovery, link quality per direction | `lib/mesh` |
| Distance-vector routing, announces carried on signed beacons | `router.*`, `announce_codec.*` |
| Multi-hop forwarding with per-hop ACK and retry | `forwarder.*`, `link_arq.*` |
| Fragmentation and reassembly with repair | `sar.*`, `sar_out.*` |
| **RNode on USB and Bluetooth**, Reticulum packets routed by destination (`kiss auto`) | `lib/mesh/kiss.h`, `rnode.h`, `rns_*` |
| Bluetooth and LoRa at the same time, PIN-paired | `-DAGN_BLE` |
| **Signed control**: POWER, CONFIRM, BLOCK, UNBLOCK, BLE, RETUNE, SET, with a replay counter | `lib/mesh/control.*`, `controller/internal/sign` |
| **Repeater power**: processor sleep between radio events, low-battery cut-off, hardware watchdog | `src/main.cpp`, [`docs/idle-power.md`](docs/idle-power.md) |
| Web dashboard: map, telemetry, node settings, configure, flash | `controller/` (`rlmctl`) |

The routing, codec, relay, ARQ and fragmentation logic is **portable C++ in `lib/mesh`**
with no Arduino dependency. It is unit-tested on the host (**179 cases,
`pio test -e native`**), fuzzed in CI (`fuzz/`), and compiled unchanged for the boards.
Flash and RAM use are held to a budget per board ([`docs/size-budget.md`](docs/size-budget.md)).
The controller is **Go** (`controller/`, standard library only) with its own tests.

Not yet done or not yet measured: sleep current on a real battery, a long soak of a
sleeping repeater, a per-host airtime budget, firmware update over more than one hop.

## Layout

```
platformio.ini            envs: rak-4631-nrf52840 · seeed-xiaowio-nrf52840 · generic-promicro-nrf52840 · seeed-t1000e-nrf52840 · seeed-wiotrackerl1-nrf52840 · seeed-solar-nrf52840 · heltec-t114-nrf52840 · rak-3401-nrf52840 · heltec-v3-esp32s3 · heltec-v4-esp32s3 · seeed-xiaowio-esp32s3 · lilygo-tlorav21-esp32 · why-2025badge-esp32c6 · native
boards/ · variants/       board definitions and vendored pin maps
include/board_config.h    per-board radio wiring and the default radio settings
include/packet.h          on-air frame format (link + network headers)
radio_hal.*               non-blocking SX1262 / LR1110 transport
lib/mesh/                 PORTABLE core (no Arduino; builds for the boards and the host):
    link_metric · neighbor_table · routing_table · router      link quality, per-direction routing
    announce_codec · forwarder · link_arq · sar · sar_out      wire codec, relay, ARQ, fragments
    kiss · rnode · rns_edge · rns_fanout · rns_replay          RNode host protocol, Reticulum edge
    control · telemetry                                        signed commands, battery and status
src/main.cpp              firmware: routing, forwarding, console, tunnel, RNode, BLE, signed control, power
controller/               `rlmctl` (Go): console ingest, live topology, signed control, web dashboard
test/test_*/              host unit tests (Unity)
fuzz/                     fuzz targets for the wire parsers
scripts/                  host tools: rns_echo · rns_link · size_report · gen_readme_figures
web/index.html · hub.js · remote.js   the web page: flash, set up, remote settings and update (GitHub Pages)
docs/                     hardware-bringup · reticulum · remote-config · idle-power · size-budget ·
                          identity-vs-locator · rnode-dropin-proposal (design notes and backlog)
```

## Build & test

PlatformIO (`nordicnrf52` + Adafruit nRF52 core + RadioLib 7.x; host `g++` for tests):

```bash
pio test -e native               # 202 host unit tests for lib/mesh (no hardware)
node test_web/run.mjs            # the web page in a real browser, against a simulated mesh (Node 22+, Chrome)
pio run  -e rak-4631-nrf52840             # RAK4631
pio run  -e seeed-xiaowio-nrf52840        # Seeed XIAO nRF52840 + Wio-SX1262
pio run  -e generic-promicro-nrf52840     # Pro Micro nRF52840 + SX1262
pio run  -e seeed-t1000e-nrf52840         # Seeed SenseCAP T1000-E (nRF52840 + Semtech LR1110)
pio run  -e seeed-wiotrackerl1-nrf52840   # Seeed Wio Tracker L1 / L1 Pro (nRF52840 + Wio-SX1262)
pio run  -e seeed-solar-nrf52840          # Seeed SenseCAP Solar Node P1 / P1-Pro (nRF52840 + Wio-SX1262)
pio run  -e heltec-t114-nrf52840          # Heltec Mesh Node T114 (nRF52840 + SX1262, colour screen)
pio run  -e rak-3401-nrf52840             # RAK3401 + RAK13302 1 W radio (nRF52840 + SX1262)
pio run  -e seeed-xiaowio-esp32s3         # Seeed XIAO ESP32-S3 + Wio-SX1262
pio run  -e heltec-v3-esp32s3             # Heltec WiFi LoRa 32 V3 (ESP32-S3 + SX1262, screen)
pio run  -e heltec-v4-esp32s3             # Heltec WiFi LoRa 32 V4 (ESP32-S3 + SX1262, OLED if fitted)
pio run  -e lilygo-tlorav21-esp32         # LilyGo T-LoRa V2.1-1.6 (ESP32 + SX1276, screen)
pio run  -e lilygo-tdeck-esp32s3          # LilyGo T-Deck / T-Deck Plus, with its messenger (ESP32-S3 + SX1262)
pio run  -e why-2025badge-esp32c6         # WHY2025 badge (ESP32-C6 + SX1262, after the radio mod)
```

Most boards carry an SX1262, so one firmware covers them. The **T1000-E** carries a
Semtech **LR1110** (the radio HAL selects RadioLib's LR1110 class with
`AGN_RADIO_LR1110`). Per-board pins, TCXO voltage, RF switch and power enable live in
`include/board_config.h`.

The **ESP32-S3 targets** (Heltec V3, Heltec V4, XIAO ESP32-S3) have Bluetooth through NimBLE
(`include/ble_compat.h`, the same PIN pairing as the nRF52 boards), and keep their settings on the ESP32 LittleFS. The Heltec's SX1262 sits
behind a front-end module whose control lines differ between board revisions: **check it
on first flash** (see the note in `include/board_config.h`).

The **LilyGo T-LoRa V2.1-1.6** is the weakest board here and an exception to the baseline in
[CONTRIBUTING.md](CONTRIBUTING.md). Its SX1276 sends at 2 to 17 or 20 dBm (default 17). Its
radio runs on a plain crystal that can be 10 to 20 ppm off, so the node measures the offset on the
frames it hears, corrects its carrier and remembers the value (`trim=` in `info`). The
screen shows the node's name, how many nodes it reaches, signal, traffic, the Bluetooth PIN
while a phone can pair, battery and uptime. It goes off after a
minute; the button on GPIO 12 lights it again. On a node set to sleep it only comes on by the button.

The **WHY2025 badge** runs RLM on its ESP32-C6, as a repeater or as a radio for a Reticulum app on
a phone or computer. Its screen and keyboard belong to the badge's other chip (an ESP32-P4), so
RLM does not use them. Before flashing, the C6 has to be wired to the radio (two wires) and the
P4 wiped, as for [Meshtastic and MeshCore on the badge](https://wiki.why2025.org/Project:Meshtastic_on_the_WHY2025_badge).
Flash it over the bottom USB-C port, with an antenna on. The C6 needs Arduino core 3.x, so this
board alone builds on pioarduino's platform. Its radio module has a crystal, not a TCXO, and
is corrected the same way as the T-LoRa's. No battery reading: the badge has no way to measure it.

The browser flasher writes all four ESP32 files. By hand, `<board>.bin` alone does not start:
bootloader at `0x0` (`0x1000` on the T-LoRa V2.1), partitions at `0x8000`, bootapp0 at `0xE000`
and `<board>.bin` at `0x10000`.

The **Heltec V4** is sold with the V3's OLED, with a colour screen or with none. It looks for the
OLED at start-up and shows the page if one answers. The colour screen is not used yet.

The **Heltec T114** shows the same page on its colour screen, with the name in cyan. The user
button lights it again. While the screen is off, its supply and backlight are switched off. The setup
follows MeshCore's driver, but it has not been seen on a real T114: if the screen stays dark, or
the picture is upside down or shifted, please say so in your board report.

**Flashing and bring-up: [`docs/hardware-bringup.md`](docs/hardware-bringup.md).**

## Compared with a stock RNode

To the host, a node is an RNode: same protocol on USB and Bluetooth, same
`RNodeInterface` in Reticulum, same pairing in Sideband. The difference is what happens
behind it.

| | Stock RNode firmware | **RLM** |
|---|---|---|
| Host side | RNode protocol on USB and Bluetooth | **the same**, so no host changes |
| What the radio does | a modem: sends what the host hands it, to whoever is in range | **a mesh node**: finds the next hop for each packet |
| More than one hop | needs a computer running Reticulum as a transport node at each relay | **a bare board relays**; no computer at the repeater |
| Routing | done by Reticulum on the hosts | in the radios, by measured link quality, a separate path per direction |
| Per-hop reliability | none in the radio; Reticulum repairs end to end | **acknowledgement and retry on every hop**, missing fragments re-requested |
| Who hears a packet | every radio in range | announces go to all; everything else only along its path |
| Radio settings | chosen by the host each time it connects | **fixed on the node**; the host's values are accepted but not applied |
| Repeater on solar | not a role the firmware has | sleep between radio events, low-battery cut-off and recovery |
| Remote management | by cable, with `rnodeconf` | **signed commands over LoRa**: settings, power, retune, restart |
| Firmware update | by cable | by cable, or **over LoRa** (nRF52 boards) |
| On the air with stock RNodes | yes | **no**: every radio in the network runs this firmware |
| Boards | many, including displays and ESP32 Bluetooth | fourteen, listed above; a status screen on the T-LoRa, the Wio Tracker L1, the Heltec V3 and V4 and the T114 |

What you give up: the host cannot change the frequency or bandwidth, the network cannot
mix with stock RNodes, and fewer boards are supported. The two have not been measured
side by side, so this table makes no claim about speed.

## Reticulum: the node is an RNode

`kiss auto` (saved on the node; the setup page calls it *Reticulum (RNode mode)*) makes
the node answer the RNode host protocol on USB and on Bluetooth.

- **USB.** Reticulum's stock `RNodeInterface` opens the serial port. The radio settings
  in the Reticulum config are accepted and echoed but not applied: the mesh keeps its
  own.
- **Bluetooth.** The node advertises as `RNode <its name>`, or `RNode` and the first
  4 hex of its id if it has no name. The Nordic UART service requires
  an encrypted, PIN-paired link. One host is served at a time: a Bluetooth host that
  has connected takes delivery in place of USB.
- **Routing.** The node reads the destination from each Reticulum packet. It learns
  which mesh node serves which destination from the announces that pass through,
  sends announces to the nodes known to have a Reticulum host and to one other
  node in turn (to find new ones), and sends everything else to the one node that needs
  it. `rns` on the console shows what it has learned.
- **Console.** In RNode mode the USB port does not speak text. The setup page pauses
  RNode mode to talk to the node; closing the port or a restart resumes it.

Design notes, what was measured and the open items:
[`docs/rnode-dropin-proposal.md`](docs/rnode-dropin-proposal.md).

## Repeaters

A repeater has no host and is meant to be left alone on a mast.

- **Sleep** (`sleep on`). The processor sleeps between radio events while the radio
  keeps listening. Relay timing was unchanged on the bench; the current saved has not
  been measured yet. See [`docs/idle-power.md`](docs/idle-power.md).
- **Low-battery cut-off** (`lowbatt <cut mV> [<resume mV>]`). Below the cut level the
  node turns its radio and Bluetooth off and only checks the battery once a minute. At
  the resume level it restarts. A generic Pro Micro needs `batt cal` first, and the
  cut-off stays inactive without it; the other boards know their battery circuit.
- **Watchdog.** A hardware watchdog restarts a node whose main loop hangs for 60 s.
- **Remote settings.** With a controller key on the node, signed `SET` commands change
  its name, beacon period, sleep, cut-off and controller key over LoRa, and
  can restart it. See [`docs/remote-config.md`](docs/remote-config.md).
- **Flash wear.** Settings are written only when they change. The one routine write is
  the replay counter, once for each signed command the node accepts.

**Firmware update over LoRa** exists for the nRF52 boards (Pro Micro, RAK4631, XIAO nRF52,
T1000-E), which are built with the update loader. Only the Pro Micro has been tried on
hardware. A node flashed before the loader layout needs one cable flash first. The
ESP32 boards cannot receive an update, but relay one and can send one. A node on USB sends the image
through the mesh: from the web page (*Remote nodes*), or unattended with `rlmctl fwsend`
or the `rlmctl` dashboard:

1. A signed manifest gives the target the image size and its blake2b hash. The target
   erases its spare slot.
2. The image goes over in 192-byte chunks as ordinary acknowledged packets. The sender
   asks what is missing and sends that again. A restart of the target does not lose what
   is already stored.
3. The target checks the hash of the whole image. Only a match can be installed.
4. A second signed command makes it swap and restart. The new image runs on trial: it
   must hear a verified neighbour within the trial time, or the loader puts the old
   image back.

Measured on the bench, one hop at the default radio settings: a 329 kB image in 36
minutes (154 bytes a second), no chunk sent twice, then swap, trial and confirmation.
A transfer fills the channel while it runs. Not tried yet: more than one hop, a sleeping
target. All
nodes must still run the same version.

## Control plane — the `rlmctl` controller

`controller/` is an optional controller in Go (standard library only). It tethers to
one node over USB, reads the console stream into a live picture of the whole mesh, and,
with a controller key, signs commands and sends them into the mesh. Stop it and the
mesh keeps running.

```bash
cd controller
go run ./cmd/rlmctl -port /dev/ttyACM0 -http :8080        # live, with the dashboard
go run ./cmd/rlmctl -file testdata/session.log -http :8080  # replay a log, no hardware
```

- **Signed control** (`lib/mesh/control` and `controller/internal/sign`, byte-identical
  and tested against shared vectors): POWER, CONFIRM, BLOCK, UNBLOCK, BLE, RETUNE and
  SET, signed with Ed25519 and a replay counter, flooded to the target and acknowledged
  back through the mesh.
- **TX power by hand.** Set a node's power from its dashboard card. A decrease is
  provisional: the node goes back to its old power after 60 s unless it receives a
  CONFIRM, so a setting that cuts the node off undoes itself. A power set this way is not saved:
  the node returns to its own configured power after a restart, or after 6 h without
  hearing from the controller. For a permanent change use `rf` on the node's console.
- **Dashboard** (`-http :8080`): nodes with power, battery and firmware; a map with link
  quality per direction; node settings; a retune tab; and the same configure and flash
  pages as the web hub. `localhost` is a secure context, so Web Serial and Web Bluetooth
  work.

There used to be an automatic TX-power optimiser here. It was removed: the saving was
small next to the receive current, it needed a controller running all the time, and it
traded away link margin on nodes nobody was watching.

See [`controller/README.md`](controller/README.md) for flags and key custody.

## Web pages

Published at <https://thatsfguy.github.io/reticulum-lora-mesh/> (CI stages the latest
firmware next to the pages, so the flasher works from the hosted page). To run them
locally:

```bash
bash scripts/refresh_web_fw.sh     # build firmware for all boards into web/fw/
python3 -m http.server 8000        # then open http://localhost:8000/web/
```

One page, `web/index.html` with `hub.js`:

- **Flash** a board: nRF52 by in-browser serial DFU (`nrf-dfu.js`) with a UF2 fallback,
  ESP32 by ESP Web Tools.
- **Set up** the node over USB: one button for a companion or a repeater, then name,
  Bluetooth PIN, Reticulum mode, radio, battery calibration, location, sleep and
  low-battery cut-off, controller key, and a raw console.

- **Remote nodes** (`remote.js`): through a node on USB, send signed settings (name,
  beacon interval, sleep, low-battery cut-off, location, power, restart) and a firmware update to a
  node you cannot reach with a cable. The browser makes the controller key pair itself
  and keeps it in its own storage; back it up to a file from the page.

The map is in the `rlmctl` dashboard.

For messaging, use the [Reticulum web client](https://thatsfguy.github.io/reticulum-webclient/).

## Project status

Alpha: it works, and it is still changing. It is built in the open by one
person, for their own mesh first.

- **What has been tried.** The capabilities and measurements above come from real hardware, on
  a mesh of a handful of nodes. Larger networks are untried, and I would like to hear about them.
- **Update your nodes together.** The radio format, the console commands and the controller
  protocol can still change between versions.
- **Feedback is the most useful thing you can give.** Use the
  [issue forms](https://github.com/thatSFguy/reticulum-lora-mesh/issues/new/choose): a board report
  after flashing, or a bug report when something is off.
- **Boards grow, features do not.** Popular boards are being added; ask for yours with the board
  request form. The feature set is complete for what I need, and the work from here is hardening
  ([What's left](#whats-left)), so feature requests are not taken. Forks are welcome.
- **Support is best effort.** I read every issue and fix what I can.

## Contributing

The easiest contribution is a **[board report](https://github.com/thatSFguy/reticulum-lora-mesh/issues/new?template=board_report.yml)**:
flash a board and say how it went. Bug fixes, new boards, security reports, and docs or test
improvements are welcome too. Feature requests and feature PRs are not taken
([CONTRIBUTING.md](CONTRIBUTING.md) says why).

**New-board PRs: please test on the real board first.**

- **What a board PR adds:** a variant under `variants/` + a `board_config.h` block + a
  `platformio.ini` env. The radio HAL is the only chip-specific seam — keep the change
  confined to that seam and the board glue.
- **You must have flashed and run it.** Because boards can't be validated blind (FEM/RF-switch,
  TCXO, and TX-path details bite), a board PR has to come from someone who has the board in
  hand and has exercised it. State explicitly in the PR **what you tested and what you
  didn't** — at minimum: it boots, joins the mesh, and sends/receives over LoRa. The PR
  template walks through this checklist. **Untested board PRs will not be merged.**
- **Keep the core portable and unchanged.** The mesh logic in `lib/mesh/` builds for both the
  host and the MCU with **no Arduino dependencies**. A board PR should not need to touch it;
  if you think it does, open a bug first.
- **Run the tests before you push:** `pio test -e native` (firmware core),
  `go test ./...` in `controller/` (Go control plane) and `node test_web/run.mjs` (web page).
  CI runs all of them and the build matrix in
  [`.github/workflows/build.yml`](.github/workflows/build.yml).

Bug reports and **security reports** ([SECURITY.md](SECURITY.md)) are always welcome. No
formal CLA. Be kind; assume good faith.

## What's left

The scope is closed, so this is **my own backlog**, not a roadmap and not a request
queue.

- **Firmware update over LoRa** tried on the RAK4631, XIAO nRF52 and T1000-E, over several hops, and with a smaller image (compression or a difference
  from the running one).
- **A per-host airtime budget**, so one host cannot fill the channel. The right figure
  needs measuring first.
- **Power**: measure sleep current on a battery, and soak a sleeping repeater for a day.
- **Hardening**: rate-limit signature checks on the announce and control receive paths,
  so a flood of bad signatures cannot burn processor time (see [SECURITY.md](SECURITY.md)).
- **Known rough edges**: Reticulum path requests are not answered across the mesh, so a
  destination is reachable only after its announce has been heard; a relayed transfer in
  both directions at once is slow; FCC dwell time on the fixed 906.625 MHz channel is
  not handled.
- **Not planned**: a signed route override.
