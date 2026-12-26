# Firmware size budget

CI fails any build whose flash or RAM usage exceeds the budgets below
(`scripts/size_report.py`, run at the end of the `firmware` job). The point is
that every flash-cost decision in the hardening plan is made with real numbers:
a change that grows a board past its budget must raise the budget *in the same
commit*, with a note explaining what bought the bytes.

Numbers are PlatformIO's own accounting (the `RAM:`/`Flash:` lines `pio run`
prints), so what CI checks is exactly what you see building locally.

## Budgets

Budget = baseline + 10%, rounded up to the next KiB. `TBD` rows are
report-only: CI prints the numbers but does not fail — record the first CI
numbers here (+10%) to arm the check for that board.

| env | flash budget (bytes) | RAM budget (bytes) | baseline flash | baseline RAM | baseline version |
|---|---|---|---|---|---|
| `rak-4631-nrf52840` | 344064 | 86016 | 290084 | 67020 | v0.15.0 |
| `seeed-xiaowio-nrf52840` | 345088 | 87040 | 290556 | 67140 | v0.15.0 |
| `generic-promicro-nrf52840` | 344064 | 87040 | 290244 | 67140 | v0.15.0 |
| `seeed-wiotrackerl1-nrf52840` | 382976 | 95232 | 347964 | 86276 | 0.18.0-85-gdc3efa7 |
| `seeed-solar-nrf52840` | 370688 | 93184 | 336252 | 84532 | v0.18.0+ (2026-12-21) |
| `heltec-t114-nrf52840` | 369664 | 93184 | 335616 | 84428 | v0.18.0+ (2026-12-21) |
| `rak-3401-nrf52840` | 370688 | 93184 | 336524 | 84428 | v0.18.0+ (2026-12-21) |
| `seeed-t1000e-nrf52840` | TBD | TBD | — | — | — |
| `heltec-v4-esp32s3` | 720896 | 104448 | 428945 | 68000 | v0.15.0 |
| `heltec-v3-esp32s3` | 811008 | 111616 | 736425 | 101260 | v0.18.0+ (2026-12-21) |
| `seeed-xiaowio-esp32s3` | 720896 | 104448 | 432617 | 68268 | v0.15.0 |
| `lilygo-tlorav21-esp32` | 912384 | 115712 | 829169 | 105008 | v0.18.0-73 |
| `lilygo-tdeck-esp32s3` | 821248 | 166912 | 746517 | 150872 | v0.21.0+ (2026-12-26) |
| `why-2025badge-esp32c6` | 963584 | 102400 | 875915 | 92680 | v0.20.0+ (2026-12-24) |

Baselines were captured from the `main` CI build of v0.15.0
(commit `0fa0a37`, run 28237078384, 2026-06-26).

## Context

- The tightest targets are the nRF52840 boards: the s140 SoftDevice v7 is
  resident, leaving ~792 KiB of app flash, and the bootloader reserves the top
  region. At the v0.15.0 baseline the nRF52 builds sit at ~36% flash / ~27% RAM
  of what PlatformIO reports available — comfortable, but flash is the budget
  that guards against dependency creep (the ground rule is: no new firmware
  dependency without a flash-delta justification from these numbers).
- The ESP32-S3 boards have far more headroom; their budgets exist mainly to
  catch accidents (a debug format library, an unstripped table) rather than to
  ration bytes.
- RAM budgets guard `.data`+`.bss` growth. Note the nRF52 totals PlatformIO
  reports already exclude the SoftDevice's RAM carve-out.

## Raising a budget

1. Make the change; CI's "Firmware size report" step shows the new usage per
   board in the job summary.
2. If a budget trips and the growth is justified (per the handoff plan: only
   hardening, compatibility, or bandwidth work), update the row here in the
   same commit and add a line to the notes below.

### Notes / history

- 2026-12: `lilygo-tdeck-esp32s3` is now the build with the messenger (screen, keyboard, LXMF; no
  Bluetooth) instead of the bare node, which stays as `lilygo-tdeck-nodeonly`, for development.
  Budgets are the new baseline + 10%.
- 2026-12: `heltec-v4-esp32s3` looks for the V3's OLED at start-up (U8g2 added): 711797 / 720896
  flash, 100692 / 104448 RAM, inside the budget, which is unchanged.
- 2026-12: `heltec-t114-nrf52840` gets its colour screen (U8g2 drawing into a 4 kB buffer, sent
  over SPI1): about 9 kB flash and 5 kB RAM over its baseline, inside the budget, which is unchanged.
- 2026-12: `heltec-t114-nrf52840` (Heltec Mesh Node T114) and `rak-3401-nrf52840`
  (RAK3401 + RAK13302 1 W radio) added. Budgets are baseline + 10%.
- 2026-12: `lilygo-tdeck-esp32s3` added (LilyGo T-Deck, as a plain node: no screen or keyboard code).
  Budgets are baseline + 10%.
- 2026-12: `why-2025badge-esp32c6` added (WHY2025 badge, on its ESP32-C6). Built with Arduino
  core 3.1.3 (pioarduino 53.03.13-1), Bluetooth included; 26% of its 3.3 MB program slot. Budgets
  are baseline + 10%.
- 2026-12: `seeed-solar-nrf52840` added (Seeed SenseCAP Solar Node P1 / P1-Pro). Budgets are baseline + 10%.
- 2026-12: `heltec-v3-esp32s3` added (Heltec WiFi LoRa 32 V3), with the screen library.
  Budgets are baseline + 10%.
- 2026-12: `seeed-wiotrackerl1-nrf52840` added (Seeed Wio Tracker L1 / L1 Pro, nRF52840 + Wio-SX1262).
  Numbers with the status screen (U8g2, SH1106): 347964 flash, 86276 RAM — in line with the
  XIAO nRF52840 plus the screen, same MCU and radio; budgets are baseline + 10% (382976 / 95232).
- 2026-12: `lilygo-tlorav21-esp32` added (LilyGo T-LoRa V2.1-1.6, classic ESP32). It carries the Bluetooth
  stack and the screen library (U8g2 2.36.18, with a 1 kB picture buffer). The chip has 4 MB of
  flash, of which one program slot is 1.25 MB: 63% used.
- 2026-12: ESP32-S3 budgets raised for Bluetooth, at the operator's request: flash to 720896
  and RAM to 104448 on both boards. The BLE stack (NimBLE-Arduino 2.6.0, peripheral role
  only) adds about 230 kB of flash and 15 kB of RAM; the boards are at 10% and 20% of chip
  flash and 29% of RAM. The nRF52 boards are unchanged: they use the SoftDevice.
- 2026-07: budgets introduced (handoff plan Task 0), baselined at v0.15.0.
- 2026-12: ESP32-S3 RAM budgets raised 75776 -> 79872 (+4 KiB), baselines unchanged.
  The Reticulum edge tables for `kiss auto` (`rns_edge`: 32 destination bindings, 8
  pinned links, 16 reverse entries, about 2.3 kB) put `heltec-v4-esp32s3` 28 bytes and
  `seeed-xiaowio-esp32s3` 656 bytes over. Compatibility work; both boards use about 23% of
  chip RAM. The nRF52 boards stayed inside their budgets, with 2 to 3 kB left.
- 2026-12: nRF52 RAM budgets raised by 4 KiB each (`rak-4631-nrf52840` 73728 -> 77824,
  `seeed-xiaowio-nrf52840` and `generic-promicro-nrf52840` 74752 -> 78848), baselines unchanged. The Reticulum fan-out
  queue (`rns_fanout`, 1.0 kB) and the announce replay store (`rns_replay`, 8 announces,
  2.3 kB) put the three boards 0.5 to 1.4 kB over. Compatibility work; the boards use
  30 to 32% of chip RAM. The same change adds about 7.6 kB of flash, which leaves the
  nRF52 boards about 8.5 kB under their flash budgets.
- 2026-12: ESP32-S3 RAM budgets raised 79872 -> 83968 (+4 KiB), baselines unchanged.
  The reassembly pool (`sar_pool`, 1.7 kB) put `heltec-v4-esp32s3` 1036 bytes and `seeed-xiaowio-esp32s3`
  1648 bytes over on CI, which reads about 4 kB more ESP32 RAM than a local build; that
  commit went in with a failing size check. Both boards use about 25% of chip RAM. The
  send slots that followed (`sar_out`) replace the old tunnel queue and add about 0.1 kB
  of RAM and 2.8 kB of flash, leaving the nRF52 boards about 3 kB under their flash
  budgets.
- 2026-12: nRF52 flash budgets raised by 16 KiB each at the operator's request
  (`rak-4631-nrf52840` and `generic-promicro-nrf52840` 319488 -> 335872, `seeed-xiaowio-nrf52840` 320512 -> 336896),
  baselines unchanged, to make room for RNode emulation over BLE and what follows it. The
  boards had 1.2 to 2.2 kB left. The BLE work itself came out smaller than the room it
  freed: folding eight copies of the save routine into one (`store_save`) left the boards
  about 1.9 kB smaller than before, at 39% of chip flash.
- 2026-12: RAM budgets raised by 4 KiB on every armed board at the operator's request
  (`rak-4631-nrf52840` 77824 -> 81920, `seeed-xiaowio-nrf52840` and `generic-promicro-nrf52840` 78848 -> 82944, ESP32-S3
  83968 -> 88064), baselines unchanged. The send slots (`sar_out`) went from 4 packets of
  768 bytes to 10 of 512 (3.3 -> 5.5 kB): a Reticulum resource sends windows of up to 10
  packets, and over BLE the node cannot make the host wait, so the fifth packet of a
  window was refused and cost a 15-20 s timeout. The nRF52 boards were 0.7 to 1.7 kB over
  and now use 32 to 34% of chip RAM. The ESP32 boards were inside their budget locally but
  CI reads about 4 kB more there.
- 2026-12: RAM budgets raised by 4 KiB on the nRF52 boards at the operator's request
  (`rak-4631-nrf52840` 81920 -> 86016, `seeed-xiaowio-nrf52840` and `generic-promicro-nrf52840` 82944 -> 87040),
  baselines unchanged. The Reticulum fan-out queue and the announce replay store took
  packets of up to 256 bytes; a phone's announce with a long name is longer, was dropped
  by its own node and so never reached the rest of the mesh. Both now take the Reticulum
  MTU of 500 bytes (+0.7 kB and +2.0 kB). The boards use 34 to 36% of chip RAM.
- 2026-12: flash budgets raised by 8 KiB on the nRF52 boards at the operator's request
  (`rak-4631-nrf52840` and `generic-promicro-nrf52840` 335872 -> 344064, `seeed-xiaowio-nrf52840` 336896 -> 345088),
  baselines unchanged. The boards had 52 to 760 bytes left, and noticing a neighbour that
  no longer hears us (0.4 kB) put two of them over. The boards use 41% of chip flash; the
  hard limit is the 393216-byte loader slot.
- 2026-12: all four nRF52 boards are linked for slot A of the update loader layout
  (`loader/layout.h`). A slot holds 393216 bytes, which is now the hard limit for the
  application; the budgets above stay well under it. The flashed image also carries the
  1.2 kB loader in front of the application.
