// variant.cpp — Heltec Mesh Node T114 pin map + board bring-up.
#include "variant.h"
#include "wiring_constants.h"
#include "wiring_digital.h"

// Pin n is GPIO n, except P0.00 and P0.01, which carry the 32 kHz crystal (as in MeshCore).
extern "C" {
const uint32_t g_ADigitalPinMap[] = {
    0xff, 0xff, 2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15,
    16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
    32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47,
};
}

void initVariant() {
    pinMode(PIN_LED1, OUTPUT);       // LED off
    digitalWrite(PIN_LED1, HIGH);
    pinMode(PIN_BUTTON1, INPUT);
}
