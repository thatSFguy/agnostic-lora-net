// variant.h — Heltec Mesh Node T114 (nRF52840 + SX1262).
//
// Minimal Adafruit-nRF5-core variant. Pin numbers are nRF GPIO numbers (P1.xx = 32 + xx), as in
// MeshCore's heltec_t114 variant. The LoRa wiring lives in include/board_config.h.
#ifndef _VARIANT_HELTEC_T114_H_
#define _VARIANT_HELTEC_T114_H_

/** Master clock frequency */
#define VARIANT_MCK       (64000000ul)

#define USE_LFXO          // Board uses a 32 kHz crystal for the low-frequency clock

#include "WVariant.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PINS_COUNT              (48)
#define NUM_DIGITAL_PINS        (48)
#define NUM_ANALOG_INPUTS       (1)
#define NUM_ANALOG_OUTPUTS      (0)

// Green LED on P1.03, lit when driven LOW. The two RGB LEDs on P0.14 are not used.
#define PIN_LED1                (35)
#define LED_BUILTIN             PIN_LED1
#define LED_RED                 PIN_LED1      // names the core expects
#define LED_GREEN               PIN_LED1
#define LED_BLUE                PIN_LED1
#define LED_STATE_ON            (0)

// User button on P1.10, active LOW. Lights the screen (board_config.h).
#define PIN_BUTTON1             (42)

// SPI: the SX1262 bus. SPI1: the screen, which sends nothing back; pin 0 is mapped to no pin,
// so SPI1 leaves MISO unconnected.
#define SPI_INTERFACES_COUNT    (2)
#define PIN_SPI_MISO            (23)
#define PIN_SPI_MOSI            (22)
#define PIN_SPI_SCK             (19)
#define PIN_SPI1_MISO           (0)
#define PIN_SPI1_MOSI           (41)
#define PIN_SPI1_SCK            (40)

// I2C on the header. Unused by this firmware; the core builds Wire from these.
#define WIRE_INTERFACES_COUNT   (1)
#define PIN_WIRE_SDA            (26)
#define PIN_WIRE_SCL            (27)
static const uint8_t SDA = PIN_WIRE_SDA;
static const uint8_t SCL = PIN_WIRE_SCL;

// Serial1: the GPS connector. Unused by this firmware.
#define PIN_SERIAL1_RX          (37)
#define PIN_SERIAL1_TX          (39)

// Analog: the battery divider on P0.04 (AIN2), read by src/main.cpp.
#define PIN_A0                  (4)
static const uint8_t A0 = PIN_A0;
#define ADC_RESOLUTION          (12)

#ifdef __cplusplus
}
#endif

#endif // _VARIANT_HELTEC_T114_H_
