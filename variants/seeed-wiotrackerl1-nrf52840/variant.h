// variant.h — Seeed Wio Tracker L1 / L1 Pro (nRF52840 + Wio-SX1262).
//
// Minimal Adafruit-nRF5-core variant for this firmware. The logical pin numbering
// (D0..D30) follows Meshtastic's seeed_wio_tracker_L1 variant; variant.cpp maps
// each D pin to its nRF GPIO. The LoRa wiring itself lives in
// include/board_config.h, so only the symbols the core and this firmware touch
// are defined here.
#ifndef _VARIANT_WIO_TRACKER_L1_H_
#define _VARIANT_WIO_TRACKER_L1_H_

/** Master clock frequency */
#define VARIANT_MCK       (64000000ul)

#define USE_LFXO          // Board uses a 32 kHz crystal for the low-frequency clock

#include "WVariant.h"

#ifdef __cplusplus
extern "C" {
#endif

// D0..D30, mapped in variant.cpp
#define PINS_COUNT              (31)
#define NUM_DIGITAL_PINS        (31)
#define NUM_ANALOG_INPUTS       (8)
#define NUM_ANALOG_OUTPUTS      (0)

// Logical pins (0..30 = index into g_ADigitalPinMap in variant.cpp)
#define D0  0
#define D1  1
#define D2  2
#define D3  3
#define D4  4
#define D5  5
#define D6  6
#define D7  7
#define D8  8
#define D9  9
#define D10 10
#define D11 11
#define D12 12
#define D13 13
#define D14 14
#define D15 15
#define D16 16
#define D17 17
#define D18 18
#define D19 19
#define D20 20
#define D21 21
#define D22 22
#define D23 23
#define D24 24
#define D25 25
#define D26 26
#define D27 27
#define D28 28
#define D29 29
#define D30 30

// LED — D11 (P1.01), lit when driven HIGH. D12 is the buzzer, not an LED.
#define PIN_LED1                (D11)
#define LED_BUILTIN             PIN_LED1
#define LED_RED                 PIN_LED1
#define LED_BLUE                PIN_LED1
#define LED_GREEN               PIN_LED1
#define LED_STATE_ON            (1)

// User button — D13 (P0.08), active LOW with a pull-up.
#define PIN_BUTTON1             (D13)

// Battery sense: VBAT divider (10k/20k, 2:1) on D16 (P0.31, AIN7), gated by
// BAT_CTL on D30 (P0.04): drive HIGH to connect the divider.
#define PIN_VBAT                D16
#define BAT_READ                D30

// SPI0 — the SX1262 bus (also declared symbolically in board_config.h).
#define SPI_INTERFACES_COUNT    (1)
#define PIN_SPI_SCK             (D8)    // P0.30
#define PIN_SPI_MISO            (D9)    // P0.03
#define PIN_SPI_MOSI            (D10)   // P0.28

// I2C: OLED on Wire (D14/D15), Grove on Wire1 (D17/D18). Unused by this firmware,
// but the core builds the Wire instances from these.
#define WIRE_INTERFACES_COUNT   (2)
#define PIN_WIRE_SDA            (D14)   // P0.06 (OLED SDA)
#define PIN_WIRE_SCL            (D15)   // P0.05 (OLED SCL)
#define PIN_WIRE1_SDA           (D17)   // P1.11 (Grove SDA)
#define PIN_WIRE1_SCL           (D18)   // P1.12 (Grove SCL)
static const uint8_t SDA = PIN_WIRE_SDA;
static const uint8_t SCL = PIN_WIRE_SCL;

// Serial1 — GNSS UART on D6 (TX) / D7 (RX). Unused by this firmware.
#define PIN_SERIAL1_TX          (D6)
#define PIN_SERIAL1_RX          (D7)

// Analog inputs (unused placeholders: this firmware reads the battery on PIN_VBAT
// (D16); the D0..D5 pins mapped here are GNSS/LoRa control lines, not SAADC inputs).
#define PIN_A0                  (0)
#define PIN_A1                  (1)
#define PIN_A2                  (2)
#define PIN_A3                  (3)
#define PIN_A4                  (4)
#define PIN_A5                  (5)
static const uint8_t A0 = PIN_A0;
static const uint8_t A1 = PIN_A1;
static const uint8_t A2 = PIN_A2;
static const uint8_t A3 = PIN_A3;
static const uint8_t A4 = PIN_A4;
static const uint8_t A5 = PIN_A5;
#define ADC_RESOLUTION          (12)

#ifdef __cplusplus
}
#endif

#endif // _VARIANT_WIO_TRACKER_L1_H_
