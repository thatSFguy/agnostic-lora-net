# RLM desktop app

A desktop app to set up and look after the nodes of an RLM mesh, for Windows,
macOS and Linux, built with [Tauri 2](https://tauri.app). It will replace the controller in
`controller/` and the set-up page in `web/`. Work in progress.

## What it does so far

- Lists the nodes plugged in over USB and reads one: name, role, battery, firmware, radio
  settings, radio chip restarts, and the neighbours it hears, with how well each side hears the
  other. A node is read by itself when it is plugged in.
- Finds nodes nearby over Bluetooth, pairs with the node's 6-digit PIN (Windows), and reads them
  the same way.
- **Gateway:** holds one node open over USB or Bluetooth and sees the mesh through it. It asks
  each node it can route to for its status over the air: battery, uptime, firmware, transmit
  power, role, location cell and every neighbour with link quality both ways. One question at a
  time, at least 20 s apart, each node about every 5 minutes. A question and its answer take
  about a second of airtime. The view marks firmware that differs from the gateway's, nodes up
  for less than an hour, unanswered questions and one-way links.
- **History:** every answer is kept with its time in `history.sqlite` in the app's data folder,
  for the battery and performance answers to come. The app shows the last known state at start.
- **Settings**, with a controller key loaded: name, transmit power, beacon interval, sleep,
  low-battery cut-off, location, Bluetooth and restart, as signed commands, each recorded with
  the node's answer.
- **Firmware update** by radio (the tab of that name), for nRF52 nodes with the update loader:
  the board's newest image from the web flasher, or a `.app.bin` file. It sends the signed
  manifest, the image in 192-byte chunks through the gateway (only the missing ones when
  continued), then the signed install; the node checks the whole image against the hash and
  runs it on trial. About 35 minutes, during which the gateway asks no status questions. A
  node read directly over USB or Bluetooth is shown in a pop-up.
- `--gateway <port>` on the command line starts with that USB node as the gateway.

The app works with the firmware as it is and does not change it.

## How it reaches a node

**USB.** The app opens the port without restarting the board. ESP32 boards restart when RTS is
high while DTR is low. Linux raises both lines when a port opens, so the app lowers RTS first,
then DTR. A companion in RNode mode is taken back to its console with `C0 FF C0 0A`. Its phone
connection pauses until the app closes the port, about 2 to 3 seconds per read.

**Bluetooth.** The firmware's console service, with an encrypted link paired by PIN. Nodes show
up as `RLM-<name>` (`ALN-<name>` up to firmware 0.20),
or as `RNode <name>` in RNode mode. Only an answer to `info` shows that a
device is a mesh node. A node takes one Bluetooth connection, so a phone connected to it is
paused while the app reads it.

| | Windows | macOS | Linux |
|---|---|---|---|
| USB | read and gateway tested with the test tools | not tested | read, gateway and the window tested (in WSL) |
| Bluetooth | pairing and read tested with the test tool; gateway not yet (see below) | not tested; the system asks for the PIN | not built: needs a BlueZ agent for the PIN |

The window has not run on Windows: Smart App Control blocks unsigned programs, and after the
first test tools it blocked new builds too. The Bluetooth gateway failed its first write on
Windows ("insufficient resources"); a fix is in but untested for that reason.

## Build

GitHub does it: every push to `main` that changes `app/` runs the tests on Linux and Windows and
builds the installers and the Windows test tools. Fetch them with

```
gh run download <run id> -n installers-windows     # or installers-linux, test-tools-windows
```

A local build is only needed for `cargo tauri dev`, and its `src-tauri/target` grows to many GB;
`cargo clean` in `src-tauri` empties it.

Once per machine: Rust from https://rustup.rs, the Tauri CLI (`cargo install tauri-cli --version "^2" --locked`), and
on Linux the system libraries:

```
sudo apt install libwebkit2gtk-4.1-dev libayatana-appindicator3-dev librsvg2-dev libudev-dev libdbus-1-dev libssl-dev pkg-config build-essential
```

From `app/`:

```
cargo tauri dev
cargo tauri build
```

Tests: `cargo test --manifest-path src-tauri/Cargo.toml`. The parser is tested against console
output recorded from real nodes, in `src-tauri/tests/fixtures/`.

Test tools that use the app's own code, without the window:

```
cargo run --example read [port]               # read the nodes on USB
cargo run --example cmd <port> <command>...   # run console commands
cargo run --example ble scan                  # Bluetooth: look for nodes
cargo run --example ble read <address> [pin]  # Bluetooth: pair if a PIN is given, then read
cargo run --example gw usb <port> [minutes]   # the gateway, printing what it learns
cargo run --example gw ble <address> [pin] [minutes]
```

To build them for Windows from Linux or WSL: `cargo install cargo-xwin`, then
`cargo xwin build --target x86_64-pc-windows-msvc --example ble`. cargo-xwin downloads
Microsoft's C runtime and Windows SDK on first use and accepts their licence.

## Installers

[`.github/workflows/app.yml`](../.github/workflows/app.yml) builds them on GitHub.
`gh workflow run app.yml -f platform=windows` (or "Run workflow" on GitHub) keeps the installers
as an artifact of the run; a tag like `app-v0.1.0` builds all three systems into a draft release.
On a Windows computer with Smart App Control on, the .msi built there installs and runs, while a
program built on another machine is blocked.

## Not done yet

- **Windows code signing.** With Smart App Control on, Windows blocks an unsigned app outright,
  with no "Run anyway". Installers for Windows need signing before most people can use them.
- Setting a node up, flashing, the network view, history, health answers, power
  recommendations, the map. See the brief.
- Bluetooth on Linux.

## Tests

- `node test_app/run.mjs` (from the repository's root): the app's page in a real browser with a
  fake native side. It clicks every button in every situation with real mouse clicks, checks what
  is shown and sent, and holds every call and field to the Rust source. Needs Node 22+ and Chrome or
  Chromium. `PART=1/4` runs one of four parts, to run them side by side.
- `cargo test --manifest-path app/src-tauri/Cargo.toml`: the native side.

CI runs both, and builds no installer unless they pass.
