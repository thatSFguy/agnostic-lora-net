# Contributing

The goal of this project is Reticulum over LoRa. It is a one-person project, built for my own
mesh first and shared under the MIT license so others can use, fork and build on it.

## What helps most

1. **Board reports.** Flashed a board? Say how it went with the
   [board report form](https://github.com/thatSFguy/reticulum-lora-mesh/issues/new?template=board_report.yml),
   also when everything worked. I do not own every supported board, so these reports are how a
   board goes from "should work" to "works".
2. **Bug reports and bug fixes**, for behaviour that doesn't match the docs.
3. **New board support.** Ask for a popular board with the
   [board request form](https://github.com/thatSFguy/reticulum-lora-mesh/issues/new?template=board_request.yml),
   or send a PR; see the rules below.
4. **Security reports**: see [SECURITY.md](SECURITY.md). Please don't open a public issue for a
   vulnerability.
5. **Docs and host-test improvements.**

**Features are the exception.** The feature set covers what I need, and the goal from here is
security and a small attack surface, so feature requests and feature PRs are closed with a
pointer to this file. You're very welcome to fork and take it wherever you like.

## New boards must be at least as good as a Pro Micro

The baseline is the **Pro Micro nRF52840 with an SX1262**. A board is only added if its
hardware is equal or better on each of these:

| | Baseline |
|---|---|
| Processor | 64 MHz, 32-bit |
| RAM | 256 kB |
| Flash | 1 MB |
| LoRa radio | SX1262 class, hardware channel activity detection, TCXO |
| Host links | native USB and Bluetooth LE |

So no nRF52832, classic ESP32 with an SX1276, or similar. There are three exceptions, made by the
maintainer: the LilyGo T-LoRa V2.1-1.6 (`lilygo-tlorav21-esp32`), the Heltec V3
(`heltec-v3-esp32s3`), whose USB goes through a serial chip, and the WHY2025 badge
(`why-2025badge-esp32c6`), whose radio module has a crystal instead of a TCXO. They are not precedents.

## New-board PRs: you must have tested it on the real board

Boards cannot be validated blind — FEM/RF-switch wiring, TCXO, and the TX path bite in ways
that don't show up at compile time. So the rule is simple:

- **A board PR must come from someone who has the board in hand and has run it.**
  Untested board PRs will not be merged.
- **Boards the maintainer adds** may ship before anyone has run them. Their pins are checked
  against MeshCore's definition, and the README marks them "first report wanted" until a
  board report comes in.
- **Say what you tested and what you didn't.** At minimum confirm: it boots, it joins the
  mesh, and it sends/receives over LoRa. Call out anything you couldn't verify (TX power,
  FEM/RF-switch, sleep) so the gaps are on the record. The
  [pull request template](.github/PULL_REQUEST_TEMPLATE.md) walks through this.
- **What a board PR contains:** a variant under `variants/` + an `include/board_config.h`
  block + a `platformio.ini` env. The radio HAL is the only chip-specific seam — keep the
  change confined to that seam and the board glue.

## Board names

Every board has one name, `<manufacturer>-<model>-<mcu>`: `rak-4631-nrf52840`,
`heltec-v4-esp32s3`. Lowercase letters and digits, hyphens only between the three parts;
`generic` when there is no single manufacturer. The radio is left out unless the same board is
sold with different ones.

The name is used unchanged for the PlatformIO env, the files in `boards/` and `variants/`, the
board lists of the web flasher and the controller, the size budget, and the list in
`lib/mesh/board_id.h` (add yours at the end: its number goes over the air). In C++ it becomes
`AGN_BOARD_HELTEC_V4_ESP32S3`. Firmware files are called `<name>`, and on the release page
they end in the version: `heltec-v4-esp32s3-v0.19.0.bin` (`scripts/release_files.sh`).

The name people see in a list starts with the manufacturer too, as its own word: `Seeed XIAO
ESP32-S3`, `RAK WisBlock 4631`. Lists are sorted by that name, and no board is preselected.

## Keep the core portable and unchanged

`lib/mesh/` builds for both the host and the MCU with **no Arduino dependencies** — keep it
that way so the unit tests stay meaningful. A board PR should not need to touch the portable
core; if you think it does, open a bug first so we can keep the seam clean.

## Run the tests before you push

- `pio test -e native` — the portable routing/codec/ARQ/SAR core.
- `cd controller && go test ./...` — the Go control plane.
- CI runs the build matrix in [`.github/workflows/build.yml`](.github/workflows/build.yml).

No formal CLA. By contributing, you agree your contributions are licensed under the
repository's [MIT License](LICENSE). Be kind; assume good faith.
