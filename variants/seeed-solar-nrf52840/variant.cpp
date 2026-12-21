// variant.cpp — Seeed SenseCAP Solar Node P1 / P1-Pro pin map + board bring-up.
#include "variant.h"
#include "nrf.h"
#include "wiring_constants.h"
#include "wiring_digital.h"

// Logical pin -> nRF GPIO (0..31 = P0.00..P0.31, 32..47 = P1.00..P1.15). MeshCore's
// sensecap_solar and Meshtastic's seeed_solar_node have the same table.
extern "C" {
const uint32_t g_ADigitalPinMap[] = {
    2,  // D0  GNSS wake-up  P0.02
    3,  // D1  LORA_DIO1     P0.03
    28, // D2  LORA_RESET    P0.28
    29, // D3  LORA_BUSY     P0.29
    4,  // D4  LORA_CS       P0.04
    5,  // D5  LORA_RXEN     P0.05
    43, // D6  GNSS UART TX  P1.11
    44, // D7  GNSS UART RX  P1.12
    45, // D8  SPI_SCK       P1.13
    46, // D9  SPI_MISO      P1.14
    47, // D10 SPI_MOSI      P1.15
    15, // D11 white LED     P0.15
    19, // D12 blue LED      P0.19
    33, // D13 button 1      P1.01
    9,  // D14 Grove SDA     P0.09
    10, // D15 Grove SCL     P0.10
    31, // D16 VBAT_ADC      P0.31
    35, // D17 GNSS reset    P1.03
    37, // D18 GNSS enable   P1.05
    14, // D19 BAT_READ      P0.14
    39, // D20 button 2      P1.07
    21, // D21 QSPI_SCK      P0.21
    25, // D22 QSPI_CSN      P0.25
    20, // D23 QSPI_IO0      P0.20
    24, // D24 QSPI_IO1      P0.24
    22, // D25 QSPI_IO2      P0.22
    23, // D26 QSPI_IO3      P0.23
};
}

void initVariant() {
    pinMode(BAT_READ, OUTPUT);       // must stay LOW, see variant.h
    digitalWrite(BAT_READ, LOW);

    pinMode(PIN_QSPI_CS, OUTPUT);    // external flash deselected
    digitalWrite(PIN_QSPI_CS, HIGH);

    pinMode(GPS_EN, OUTPUT);         // GNSS off
    digitalWrite(GPS_EN, LOW);

    pinMode(PIN_LED1, OUTPUT);
    digitalWrite(PIN_LED1, LOW);
    pinMode(PIN_LED2, OUTPUT);
    digitalWrite(PIN_LED2, LOW);
}
