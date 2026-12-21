// variant.h — Seeed SenseCAP Solar Node P1 / P1-Pro (nRF52840 + Wio-SX1262).
//
// Minimal Adafruit-nRF5-core variant. Pin numbering (D0..D26) follows MeshCore's
// sensecap_solar and Meshtastic's seeed_solar_node; variant.cpp maps each D pin to its
// nRF GPIO. The LoRa wiring itself lives in include/board_config.h.
#ifndef _VARIANT_SEEED_SOLAR_H_
#define _VARIANT_SEEED_SOLAR_H_

/** Master clock frequency */
#define VARIANT_MCK       (64000000ul)

#define USE_LFXO          // Board uses a 32 kHz crystal for the low-frequency clock

#include "WVariant.h"

#ifdef __cplusplus
extern "C" {
#endif

// D0..D26, mapped in variant.cpp
#define PINS_COUNT              (27)
#define NUM_DIGITAL_PINS        (27)
#define NUM_ANALOG_INPUTS       (8)
#define NUM_ANALOG_OUTPUTS      (0)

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

// LEDs, lit when driven HIGH: white on D11 (P0.15), blue on D12 (P0.19). The heartbeat is blue.
#define PIN_LED1                (D12)
#define PIN_LED2                (D11)
#define LED_BUILTIN             PIN_LED1
#define LED_BLUE                PIN_LED1
#define LED_WHITE               PIN_LED2
#define LED_RED                 PIN_LED1      // names the core expects
#define LED_GREEN               PIN_LED1
#define LED_STATE_ON            (1)

// Buttons, active LOW. Unused by this firmware.
#define PIN_BUTTON1             (D13)   // P1.01
#define PIN_BUTTON2             (D20)   // P1.07

// Battery: 1M/512k divider on D16 (P0.31, AIN7), grounded through BAT_READ (P0.14).
// initVariant() holds BAT_READ LOW for good: released, the ADC pin would rise to the battery's
// 4.2 V, above what the chip allows. The divider draws about 3 uA.
#define PIN_VBAT                D16
#define BAT_READ                D19

// GNSS supply (P1-Pro only), on when HIGH. Unused by this firmware, so kept off.
#define GPS_EN                  D18

// SPI0 — the SX1262 bus.
#define SPI_INTERFACES_COUNT    (1)
#define PIN_SPI_SCK             (D8)    // P1.13
#define PIN_SPI_MISO            (D9)    // P1.14
#define PIN_SPI_MOSI            (D10)   // P1.15

// I2C on the Grove connector. Unused by this firmware; the core builds Wire from these.
#define WIRE_INTERFACES_COUNT   (1)
#define PIN_WIRE_SDA            (D14)   // P0.09
#define PIN_WIRE_SCL            (D15)   // P0.10
static const uint8_t SDA = PIN_WIRE_SDA;
static const uint8_t SCL = PIN_WIRE_SCL;

// Serial1 — GNSS UART. Unused by this firmware.
#define PIN_SERIAL1_TX          (D6)    // P1.11
#define PIN_SERIAL1_RX          (D7)    // P1.12

// QSPI flash, kept deselected.
#define PIN_QSPI_CS             (22)

// Analog names the core expects; only PIN_VBAT is read.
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

#endif // _VARIANT_SEEED_SOLAR_H_
