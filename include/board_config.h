// board_config.h — hardware wiring + network-wide PHY parameters.
//
// Everything that is a property of the *radio hardware* or of the *network's
// physical layer* lives here, isolated from firmware logic. The radio HAL and app
// code use the symbolic names below and stay board-independent.
//
// Exactly one AGN_BOARD_* is selected per build env (platformio.ini). Most boards
// carry an SX1262; the Seeed T1000-E carries a Semtech LR1110 instead (selected via
// AGN_RADIO_LR1110 below — the radio HAL is written against RadioLib's common LoRa
// API and only branches on the chip for RF-switch setup). Following MeshCore (the
// firmware we borrow the radio layer from), the radio sits on the default `SPI`
// object whose pins are remapped to the LoRa pins at init — via SPI.setPins() on
// nRF52, or SPI.begin(sck,miso,mosi,ss) on ESP32. Pin/TCXO/RXEN/FEM values come from
// MeshCore's and Meshtastic's board definitions.
#pragma once

#include "board_id.h"

#if !defined(AGN_BOARD_RAK_4631_NRF52840) && !defined(AGN_BOARD_SEEED_XIAOWIO_NRF52840) && \
    !defined(AGN_BOARD_GENERIC_PROMICRO_NRF52840) && !defined(AGN_BOARD_SEEED_T1000E_NRF52840) && \
    !defined(AGN_BOARD_HELTEC_V4_ESP32S3) && !defined(AGN_BOARD_SEEED_XIAOWIO_ESP32S3) && \
    !defined(AGN_BOARD_LILYGO_TLORAV21_ESP32) && !defined(AGN_BOARD_SEEED_WIOTRACKERL1_NRF52840) && \
    !defined(AGN_BOARD_SEEED_SOLAR_NRF52840) && !defined(AGN_BOARD_HELTEC_V3_ESP32S3) && \
    !defined(AGN_BOARD_HELTEC_T114_NRF52840) && !defined(AGN_BOARD_RAK_3401_NRF52840) && \
    !defined(AGN_BOARD_WHY_2025BADGE_ESP32C6) && !defined(AGN_BOARD_LILYGO_TDECK_ESP32S3)
#  if defined(ARDUINO) && !defined(AGN_COMPILE_CHECK)
#    error "No known AGN_BOARD_* for this env: check the -DAGN_BOARD_ flag in platformio.ini"
#  endif
#  define AGN_BOARD_RAK_4631_NRF52840   // for the compile-check env
#endif

// ---------------------------------------------------------------------------
// Per-board radio wiring + the analog quirks (radio chip, TCXO voltage, RXEN,
// power-enable, front-end module).
// ---------------------------------------------------------------------------
#if defined(AGN_BOARD_RAK_4631_NRF52840)
#  define AGN_BOARD_ID mesh::BOARD_RAK_4631_NRF52840
// RAK WisBlock RAK4631. MeshCore defines no TCXO voltage here -> RadioLib default
// 1.6 V (with a 0.0 V crystal fallback in the HAL). DIO2 RF switch, no RXEN.
#  define LORA_SPI_NSS   42   // P1.10
#  define LORA_DIO1      47   // P1.15
#  define LORA_NRST      38   // P1.06
#  define LORA_BUSY      46   // P1.14
#  define LORA_SPI_SCK   43   // P1.11
#  define LORA_SPI_MOSI  44   // P1.12
#  define LORA_SPI_MISO  45   // P1.13
#  define LORA_TCXO_VOLTAGE 1.6f

#elif defined(AGN_BOARD_SEEED_XIAOWIO_NRF52840)
#  define AGN_BOARD_ID mesh::BOARD_SEEED_XIAOWIO_NRF52840
// Seeed XIAO nRF52840 + Wio-SX1262. SX1262 on the XIAO's default SPI bus, 1.8 V
// TCXO, DIO2 RF switch + an RXEN LNA line. (MeshCore: xiao_nrf52.)
#  define LORA_SPI_NSS   D4
#  define LORA_DIO1      D1
#  define LORA_NRST      D2
#  define LORA_BUSY      D3
#  define LORA_SPI_SCK   PIN_SPI_SCK
#  define LORA_SPI_MOSI  PIN_SPI_MOSI
#  define LORA_SPI_MISO  PIN_SPI_MISO
#  define LORA_RXEN      D5
#  define LORA_TCXO_VOLTAGE 1.8f

#elif defined(AGN_BOARD_GENERIC_PROMICRO_NRF52840)
#  define AGN_BOARD_ID mesh::BOARD_GENERIC_PROMICRO_NRF52840
// Pro Micro nRF52840 ("faketec") + SX1262. 1.8 V TCXO, DIO2 RF switch, RXEN, and a
// radio power-enable pin. (MeshCore: promicro.)
#  define LORA_SPI_NSS   13
#  define LORA_DIO1      11
#  define LORA_NRST      10
#  define LORA_BUSY      16
#  define LORA_SPI_SCK   12
#  define LORA_SPI_MOSI  14
#  define LORA_SPI_MISO  15
#  define LORA_RXEN      2
#  define LORA_POWER_EN  21   // must be driven HIGH to power the radio module
#  define LORA_TCXO_VOLTAGE 1.8f

#elif defined(AGN_BOARD_SEEED_T1000E_NRF52840)
#  define AGN_BOARD_ID mesh::BOARD_SEEED_T1000E_NRF52840
// Seeed SenseCAP T1000-E. nRF52840 + Semtech LR1110 (NOT an SX1262). 1.6 V TCXO on
// the LR1110's DIO3; the RX/TX path is switched inside the radio (no external RXEN).
// Pins are raw nRF GPIOs from Meshtastic's tracker-t1000-e variant.
#  define AGN_RADIO_LR1110            // selects the RadioLib LR1110 class in the HAL
#  define LORA_SPI_NSS   12   // P0.12
#  define LORA_DIO1      33   // P1.01  (IRQ)
#  define LORA_NRST      42   // P1.10
#  define LORA_BUSY      7    // P0.07
#  define LORA_SPI_SCK   11   // P0.11
#  define LORA_SPI_MOSI  41   // P1.09
#  define LORA_SPI_MISO  40   // P1.08
#  define LORA_TCXO_VOLTAGE 1.6f

#elif defined(AGN_BOARD_HELTEC_V4_ESP32S3)
#  define AGN_BOARD_ID mesh::BOARD_HELTEC_V4_ESP32S3
// Heltec WiFi LoRa 32 V4. ESP32-S3 + SX1262 behind a GC1109/KCT8103L front-end
// module (FEM). 1.8 V TCXO on DIO3, antenna switch on the SX1262's DIO2. VEXT
// (active-low) powers the OLED rail + LoRa antenna boost; the FEM is powered and
// switched TX/RX in lockstep with the radio state (see radio_hal.cpp). Pins from
// Meshtastic's heltec_v4 variant.
//   *** The FEM TX/RX control is board-revision-specific (high-power GC1109 CPS on
//   GPIO46 vs low-power KCT8103L CTX on GPIO5). Defaults below target the GC1109;
//   verify on first flash — RF-switch/FEM wiring is the first suspect if the node
//   comes up "radio: up" but never hears or is never heard. Override the LORA_FEM_*
//   pins with -D build flags if your unit uses the KCT8103L population. ***
#  define LORA_SPI_NSS   8
#  define LORA_DIO1      14   // SX1262 IRQ
#  define LORA_NRST      12
#  define LORA_BUSY      13
#  define LORA_SPI_SCK   9
#  define LORA_SPI_MOSI  10
#  define LORA_SPI_MISO  11
#  define LORA_TCXO_VOLTAGE 1.8f
// VEXT: drive to LORA_VEXT_ON_LEVEL to power the OLED rail + LoRa antenna boost.
#  ifndef LORA_VEXT_EN
#    define LORA_VEXT_EN       36
#  endif
#  define LORA_VEXT_ON_LEVEL   LOW
// Front-end module. LORA_FEM_POWER gates the FEM LDO; LORA_FEM_EN is the chip-enable
// (CSD); LORA_FEM_TX_EN selects full-PA (HIGH) on TX vs RX/bypass (LOW) on RX.
#  ifndef LORA_FEM_POWER
#    define LORA_FEM_POWER     7
#  endif
#  ifndef LORA_FEM_EN
#    define LORA_FEM_EN        2
#  endif
#  ifndef LORA_FEM_TX_EN
#    define LORA_FEM_TX_EN     46
#  endif

// Screen: some V4s have the V3's 0.96" OLED (MeshCore's heltec_v4_oled pins), some a colour
// screen, some none. Screen::begin() looks for the OLED at start-up and leaves it alone if
// nothing answers. On a colour-screen V4 these pins are its display clock (17), reset (18) and
// backlight (21); the look costs a flicker. The colour screen itself is not driven.
#  define AGN_SCREEN_SDA 17
#  define AGN_SCREEN_SCL 18
#  define AGN_SCREEN_RST 21
#  define AGN_SCREEN_BUTTON 0           // PRG, also the start-up pin: do not hold it while powering on
#  define AGN_SCREEN_BUTTON_LOW         // pull-up on the board

#elif defined(AGN_BOARD_HELTEC_V3_ESP32S3)
#  define AGN_BOARD_ID mesh::BOARD_HELTEC_V3_ESP32S3
// Heltec WiFi LoRa 32 V3. ESP32-S3 + SX1262, 1.8 V TCXO on DIO3, antenna switch on DIO2, no
// front-end module. USB through a CP2102 serial chip on UART0. Pins from Meshtastic's and
// MeshCore's heltec_v3 variants.
#  define LORA_SPI_NSS   8
#  define LORA_DIO1      14
#  define LORA_NRST      12
#  define LORA_BUSY      13
#  define LORA_SPI_SCK   9
#  define LORA_SPI_MOSI  10
#  define LORA_SPI_MISO  11
#  define LORA_TCXO_VOLTAGE 1.8f
#  define LORA_VEXT_EN         36       // supply of the screen
#  define LORA_VEXT_ON_LEVEL   LOW
#  define AGN_USB_UART                  // no native USB: a closed port cannot be noticed
#  define AGN_SCREEN_SDA 17
#  define AGN_SCREEN_SCL 18
#  define AGN_SCREEN_RST 21
#  define AGN_SCREEN_BUTTON 0           // PRG, also the start-up pin: do not hold it while powering on
#  define AGN_SCREEN_BUTTON_LOW         // pull-up on the board

#elif defined(AGN_BOARD_WHY_2025BADGE_ESP32C6)
#  define AGN_BOARD_ID mesh::BOARD_WHY_2025BADGE_ESP32C6
// WHY2025 badge: ESP32-P4 (screen, keyboard) + ESP32-C6 + an Ai-Thinker Ra-01SH (SX1262). The firmware
// runs on the C6, which reaches the radio only after the owner solders two wires between them and
// wipes the P4 (https://wiki.why2025.org/Project:Meshtastic_on_the_WHY2025_badge). Pins from
// MeshCore's WHY2025_badge (variants/xiao_c6/platformio.ini): crystal, no TCXO; no DIO2 antenna
// switch, a TX-enable line instead. The screen and keyboard belong to the P4: only their
// backlights are on the C6 (GPIO 15 and 10), held off here. No battery sense: the power-bank chip reports to no one (badge owner, issue #3).
#  define LORA_SPI_NSS   4
#  define LORA_DIO1      5
#  define LORA_NRST      1
#  define LORA_BUSY      11
#  define LORA_SPI_SCK   6
#  define LORA_SPI_MISO  2
#  define LORA_SPI_MOSI  7
#  define LORA_TXEN      3
#  define LORA_TCXO_VOLTAGE 0.0f
#  define AGN_OFF_PINS   { 10, 15 }   // keyboard and screen backlights
// The C6 board definition's LED is an RGB LED on GPIO 8, which the badge does not have.
#  undef LED_BUILTIN

#elif defined(AGN_BOARD_LILYGO_TDECK_ESP32S3)
#  define AGN_BOARD_ID mesh::BOARD_LILYGO_TDECK_ESP32S3
// LilyGo T-Deck and T-Deck Plus. ESP32-S3 + SX1262, 1.8 V TCXO. Pins from MeshCore's and
// Meshtastic's T-Deck variants, which agree; the antenna switch is on DIO2 inside the radio
// module (Meshtastic's note; MeshCore turns that off). One switch powers the radio, screen,
// keyboard and speaker. The radio, screen and SD card share the SPI wires, so the select lines of
// the other two are held high.
#  define LORA_SPI_NSS   9
#  define LORA_DIO1      45
#  define LORA_NRST      17
#  define LORA_BUSY      13
#  define LORA_SPI_SCK   40
#  define LORA_SPI_MISO  38
#  define LORA_SPI_MOSI  41
#  define LORA_TCXO_VOLTAGE 1.8f
#  define LORA_VEXT_EN        10
#  define LORA_VEXT_ON_LEVEL  HIGH
#  define AGN_OFF_PINS   { 42 }        // screen backlight: nothing is drawn yet
#  define AGN_HIGH_PINS  { 12, 39 }    // select lines of the screen and the SD card
// The board definition's LED is an RGB LED on GPIO 48, which is a microphone clock here.
#  undef LED_BUILTIN

#elif defined(AGN_BOARD_SEEED_XIAOWIO_ESP32S3)
#  define AGN_BOARD_ID mesh::BOARD_SEEED_XIAOWIO_ESP32S3
// Seeed XIAO ESP32-S3 + the Wio-SX1262 expansion kit (Meshtastic: "Seeed Xiao ESP32-S3", variant
// seeed_xiao_s3). NOTE: unlike the nRF XIAO, the ESP32-S3 kit does NOT route the radio to the
// D1-D5 header pads — it uses the board's lower GPIO bank (38-42). Pins below are taken verbatim
// from Meshtastic's variants/esp32s3/seeed_xiao_s3/variant.h. SPI is the XIAO default bus
// (D8/D9/D10 = GPIO7/8/9), 1.8 V TCXO, SX1262 DIO2 as RF switch + an RXEN line on GPIO38, no FEM.
#  define LORA_SPI_NSS   41
#  define LORA_DIO1      39
#  define LORA_NRST      42
#  define LORA_BUSY      40
#  define LORA_SPI_SCK   7
#  define LORA_SPI_MISO  8
#  define LORA_SPI_MOSI  9
#  define LORA_RXEN      38
#  define LORA_TCXO_VOLTAGE 1.8f

#elif defined(AGN_BOARD_SEEED_WIOTRACKERL1_NRF52840)
#  define AGN_BOARD_ID mesh::BOARD_SEEED_WIOTRACKERL1_NRF52840
// Seeed Wio Tracker L1 / L1 Pro (same signal board: nRF52840 + Wio-SX1262).
// 1.8 V TCXO on DIO3, DIO2 RF switch + an RXEN line on D5 (P1.08); no FEM.
// Pins from Meshtastic's seeed_wio_tracker_L1 variant (also confirmed by the
// Zephyr wio_tracker_l1 board DTS). The L1 Pro 1W is a DIFFERENT board (no
// RXEN, a 1 W PA, LORA_PWR_EN on P0.14) — do not use this block for it.
#  define LORA_SPI_NSS   D4    // P1.14
#  define LORA_DIO1      D1    // P0.07
#  define LORA_NRST      D2    // P1.07
#  define LORA_BUSY      D3    // P1.10
#  define LORA_SPI_SCK   D8    // P0.30
#  define LORA_SPI_MISO  D9    // P0.03
#  define LORA_SPI_MOSI  D10   // P0.28
#  define LORA_RXEN      D5    // P1.08 (LORA_SW)
#  define LORA_TCXO_VOLTAGE 1.8f
// Status screen: 1.3" SH1106 128x64 on I2C addr 0x3D (D14 SDA / D15 SCL), lit by the
// user button (D13, P0.08). The pinout is the one the Zephyr board DTS uses.
#  define AGN_SCREEN_SDA D14
#  define AGN_SCREEN_SCL D15
#  define AGN_SCREEN_BUTTON D13
#  define AGN_SCREEN_BUTTON_LOW         // pull-up on the board (Meshtastic and MeshCore add none)
#  define AGN_SCREEN_ADDR 0x3D
#  define AGN_SCREEN_SH1106

#elif defined(AGN_BOARD_SEEED_SOLAR_NRF52840)
#  define AGN_BOARD_ID mesh::BOARD_SEEED_SOLAR_NRF52840
// Seeed SenseCAP Solar Node P1 / P1-Pro (nRF52840 + Wio-SX1262). 1.8 V TCXO, DIO2 RF switch
// + an RXEN line. MeshCore (sensecap_solar) and Meshtastic (seeed_solar_node) agree on these.
#  define LORA_SPI_NSS   D4    // P0.04
#  define LORA_DIO1      D1    // P0.03
#  define LORA_NRST      D2    // P0.28
#  define LORA_BUSY      D3    // P0.29
#  define LORA_SPI_SCK   D8    // P1.13
#  define LORA_SPI_MISO  D9    // P1.14
#  define LORA_SPI_MOSI  D10   // P1.15
#  define LORA_RXEN      D5    // P0.05
#  define LORA_TCXO_VOLTAGE 1.8f

#elif defined(AGN_BOARD_HELTEC_T114_NRF52840)
#  define AGN_BOARD_ID mesh::BOARD_HELTEC_T114_NRF52840
// Heltec Mesh Node T114. nRF52840 + SX1262, 1.8 V TCXO, DIO2 RF switch. MeshCore and Meshtastic
// agree on these pins. MeshCore also drives P1.05 (37) high as a radio supply; Meshtastic uses
// that pin as the GPS UART input and runs the radio without it, so it is left alone here.
#  define LORA_SPI_NSS   24   // P0.24
#  define LORA_DIO1      20   // P0.20
#  define LORA_NRST      25   // P0.25
#  define LORA_BUSY      17   // P0.17
#  define LORA_SPI_SCK   19   // P0.19
#  define LORA_SPI_MISO  23   // P0.23
#  define LORA_SPI_MOSI  22   // P0.22
#  define LORA_TCXO_VOLTAGE 1.8f
// 1.14" colour screen, ST7789 240x135, on its own SPI bus (SPI1). Pins from MeshCore's and
// Meshtastic's T114 variants, which agree. Its supply and backlight are switched, both on when low.
#  define AGN_SCREEN_ST7789
#  define AGN_TFT_CS     11   // P0.11
#  define AGN_TFT_DC     12   // P0.12
#  define AGN_TFT_RST     2   // P0.02
#  define AGN_TFT_VDD     3   // P0.03, low = supply on
#  define AGN_TFT_LEDA   15   // P0.15, low = backlight on
#  define AGN_SCREEN_BUTTON 42           // P1.10, the user button
#  define AGN_SCREEN_BUTTON_LOW          // pull-up on the board (MeshCore reads it active-low, INPUT)

#elif defined(AGN_BOARD_RAK_3401_NRF52840)
#  define AGN_BOARD_ID mesh::BOARD_RAK_3401_NRF52840
// RAK3401 + RAK13302: SX1262 behind a SKY66122 amplifier (about 1 W out at the SX1262's 22 dBm,
// MeshCore's setting). 1.8 V TCXO; DIO2 drives the amplifier's TX/RX line. The radio is on the
// WisBlock SPI1 pins. Pins and setup from MeshCore's rak3401 variant.
#  define LORA_SPI_NSS   26   // P0.26
#  define LORA_DIO1      10   // P0.10
#  define LORA_NRST      4    // P0.04
#  define LORA_BUSY      9    // P0.09
#  define LORA_SPI_SCK   3    // P0.03
#  define LORA_SPI_MISO  29   // P0.29
#  define LORA_SPI_MOSI  30   // P0.30
#  define LORA_TCXO_VOLTAGE 1.8f
#  define LORA_VEXT_EN        34      // WisBlock IO2: the 3V3_S rail and the amplifier's 5 V boost
#  define LORA_VEXT_ON_LEVEL  HIGH
#  define LORA_POWER_EN       21      // WisBlock IO3: amplifier enable (CSD + CPS)
#  define LORA_SX1262_RX_PATCH        // register 0x8B5 bit 0, for better reception (MeshCore)

#elif defined(AGN_BOARD_LILYGO_TLORAV21_ESP32)
#  define AGN_BOARD_ID mesh::BOARD_LILYGO_TLORAV21_ESP32
// LilyGo T-LoRa V2.1-1.6 (T3 V1.6.1): classic ESP32 (PICO-D4, 4 MB) + SX1276, 0.96" screen,
// USB through a CH9102 serial chip. An exception to the board baseline in CONTRIBUTING.md.
// The SX1276 has no BUSY line and signals on DIO0 (receive, transmit and scan done), which is
// what LORA_DIO1 means to the HAL; its own DIO1 reports a detected scan.
// GPIO16/17 belong to the PICO-D4's flash: the "OLED reset 16" of other pin lists must stay unused.
#  define AGN_RADIO_SX1276
#  define LORA_SPI_NSS   18
#  define LORA_DIO1      26   // the chip's DIO0
#  define LORA_NRST      23
#  define LORA_BUSY      33   // the chip's DIO1
#  define LORA_SPI_SCK   5
#  define LORA_SPI_MISO  19
#  define LORA_SPI_MOSI  27
#  define LORA_TCXO_VOLTAGE 0.0f      // crystal; nothing to configure on this chip
#  define LORA_MAX_TX_POWER_DBM     20
#  define LORA_DEFAULT_TX_POWER_DBM 17  // 20 dBm is rated for 1 % duty only (SX1276 datasheet)
#  define AGN_USB_UART                  // no native USB: a closed port cannot be noticed
#  define AGN_SCREEN_SDA 21
#  define AGN_SCREEN_SCL 22
#  define AGN_SCREEN_BUTTON 12           // lights the screen. A start-up pin: do not hold it while powering on
#endif

// ---------------------------------------------------------------------------
// Network-wide PHY (confirmed parameters). ALL nodes must match
// these to hear each other — LongFast preset on a single US channel.
// ---------------------------------------------------------------------------
#define PHY_FREQ_MHZ      906.625f  // single fixed channel for v1. One 250 kHz slot below
                                    // Meshtastic US LongFast (906.875) on the US915 raster:
                                    // close, non-overlapping, and clear of the busier lower
                                    // LoRaWAN-uplink area. Network-wide — all nodes must match.
#define PHY_BW_KHZ        62.5f     // bandwidth. 62.5 kHz + SF7 has the SAME symbol time
#define PHY_SF            7         // (2.048 ms) as the original 250 kHz + SF9, so airtime and
                                    // ARQ timing are unchanged; the narrower channel admits less
                                    // noise. Mesh moved here 2026-10-05 (was BW250/SF9).
#define PHY_CODING_RATE   5         // 4/5  (RadioLib takes the denominator: 5..8)
#define PHY_SYNC_WORD     0x4D      // clear of MeshCore 0x12 / Meshtastic 0x2B / LoRaWAN 0x34
#define PHY_PREAMBLE_SYMS 16        // preamble length in symbols
#define PHY_TX_POWER_DBM  22        // SX1262 max (Meshtastic parity); FCC 915 ISM allows it

// SX1262 hardware ceiling (used to range-check PHY_TX_POWER_DBM at init).
#ifndef LORA_MAX_TX_POWER_DBM
#  define LORA_MAX_TX_POWER_DBM 22
#endif
#ifndef LORA_DEFAULT_TX_POWER_DBM
#  define LORA_DEFAULT_TX_POWER_DBM PHY_TX_POWER_DBM
#endif

// A board with a status screen: a small I2C OLED (AGN_SCREEN_SDA) or a colour ST7789 on SPI.
#if defined(AGN_SCREEN_SDA) || defined(AGN_SCREEN_ST7789)
#  define AGN_SCREEN
#endif
