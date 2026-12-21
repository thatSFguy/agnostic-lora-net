// variant.cpp — Seeed Wio Tracker L1 / L1 Pro pin map + board bring-up.
#include "variant.h"
#include "nrf.h"
#include "wiring_constants.h"
#include "wiring_digital.h"

// Logical pin -> nRF GPIO (0..31 = P0.00..P0.31, 32..47 = P1.00..P1.15), from
// Meshtastic's seeed_wio_tracker_L1 variant.
extern "C" {
const uint32_t g_ADigitalPinMap[] = {
    41, // D0  GNSS_WAKEUP  P1.09
    7,  // D1  LORA_DIO1    P0.07
    39, // D2  LORA_RESET   P1.07
    42, // D3  LORA_BUSY    P1.10
    46, // D4  LORA_CS      P1.14
    40, // D5  LORA_SW      P1.08 (RXEN)
    27, // D6  GNSS_TX      P0.27
    26, // D7  GNSS_RX      P0.26
    30, // D8  SPI_SCK      P0.30
    3,  // D9  SPI_MISO     P0.03
    28, // D10 SPI_MOSI     P0.28
    33, // D11 User LED     P1.01
    32, // D12 Buzzer       P1.00
    8,  // D13 User button  P0.08
    6,  // D14 OLED SDA     P0.06
    5,  // D15 OLED SCL     P0.05
    31, // D16 VBAT_ADC     P0.31
    43, // D17 Grove SDA    P1.11
    44, // D18 Grove SCL    P1.12
    21, // D19 QSPI_SCK     P0.21
    25, // D20 QSPI_CSN     P0.25
    20, // D21 QSPI_DI      P0.20
    24, // D22 QSPI_DO      P0.24
    22, // D23 QSPI_WP      P0.22
    23, // D24 QSPI_HOLD    P0.23
    36, // D25 Trackball UP P1.04
    12, // D26 Trackball DN P0.12
    11, // D27 Trackball LT P0.11
    35, // D28 Trackball RT P1.03
    37, // D29 Trackball PR P1.05
    4,  // D30 BAT_CTL      P0.04
};
}

void initVariant() {
    // Keep the external QSPI flash deselected until anyone uses it.
    pinMode(D20, OUTPUT);            // QSPI_CSN -> P0.25
    digitalWrite(D20, HIGH);

    // Battery divider gated off (BAT_CTL HIGH connects it; batt_raw() switches
    // it on for each measurement and releases it after).
    pinMode(BAT_READ, OUTPUT);
    digitalWrite(BAT_READ, LOW);

    // Buzzer off (D12, P1.00) — a floating pin can make it whine.
    pinMode(D12, OUTPUT);
    digitalWrite(D12, LOW);

    // LED off at boot (active HIGH on this board).
    pinMode(PIN_LED1, OUTPUT);
    digitalWrite(PIN_LED1, LOW);
}
