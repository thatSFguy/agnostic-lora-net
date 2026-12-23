// screen.h: the status screen of boards that define AGN_SCREEN. Most have a small OLED (SSD1306
// or SH1106, 128x64, I2C) and define AGN_SCREEN_SDA; AGN_SCREEN_SH1106 picks the SH1106 driver (a
// 1.3" panel), AGN_SCREEN_ADDR its I2C address (default 0x3C). AGN_SCREEN_ST7789 is the colour
// screen of screen_st7789.h instead.
//
// Shows the lines of lib/mesh/status_lines.h. Drawing goes to a buffer; the buffer goes out one
// eighth at a time, one per loop pass (about 3 ms each), so the radio is never kept waiting. The
// picture moves by a pixel or two every minute against burn-in.
#pragma once
#include <Arduino.h>
#include "board_config.h"
#if defined(AGN_SCREEN)
// AGN_SCREEN_BUTTON_LOW: the button connects its pin to ground and the board has its own pull-up.
// Without it, whether the button connects its pin to ground or to the supply does not matter: at rest the pin
// follows the chip's own pull resistor, pressed it does not.
inline bool screen_button() {
#if defined(AGN_SCREEN_BUTTON_LOW)
    pinMode(AGN_SCREEN_BUTTON, INPUT_PULLUP);
    return digitalRead(AGN_SCREEN_BUTTON) == LOW;
#elif defined(AGN_SCREEN_BUTTON)
    pinMode(AGN_SCREEN_BUTTON, INPUT_PULLUP);   delayMicroseconds(20); const int up   = digitalRead(AGN_SCREEN_BUTTON);
    pinMode(AGN_SCREEN_BUTTON, INPUT_PULLDOWN); delayMicroseconds(20); const int down = digitalRead(AGN_SCREEN_BUTTON);
    return up == down;
#else
    return false;
#endif
}
#endif

#if defined(AGN_SCREEN_ST7789)
#include "screen_st7789.h"
#elif defined(AGN_SCREEN_SDA)
#include <U8g2lib.h>
// Through a macro: PlatformIO scans includes without looking at #if, and would build the I2C
// library for every board. It does not build for all of them.
#define AGN_WIRE_H <Wire.h>
#include AGN_WIRE_H
#include "status_lines.h"
#include "screen_timer.h"

#ifndef AGN_SCREEN_ADDR
#define AGN_SCREEN_ADDR 0x3C
#endif
#if defined(AGN_SCREEN_SH1106)
using ScreenDriver = U8G2_SH1106_128X64_NONAME_F_HW_I2C;
#else
using ScreenDriver = U8G2_SSD1306_128X64_NONAME_F_HW_I2C;
#endif

class Screen {
public:
    void begin() {
#if defined(LORA_VEXT_EN)                 // this rail feeds the screen; the radio starts later
        pinMode(LORA_VEXT_EN, OUTPUT);
        digitalWrite(LORA_VEXT_EN, LORA_VEXT_ON_LEVEL);
        delay(20);
#endif
#if defined(AGN_SCREEN_RST)
        pinMode(AGN_SCREEN_RST, OUTPUT);
        digitalWrite(AGN_SCREEN_RST, LOW);  delay(10);
        digitalWrite(AGN_SCREEN_RST, HIGH); delay(10);
#endif
#if defined(ESP32)
        Wire.begin(AGN_SCREEN_SDA, AGN_SCREEN_SCL);
#else
        Wire.setPins(AGN_SCREEN_SDA, AGN_SCREEN_SCL);   // nRF52 core: pins before begin
        Wire.begin();
#endif
        Wire.beginTransmission(AGN_SCREEN_ADDR);
        present_ = Wire.endTransmission() == 0;
        if (!present_) {
            // Nothing answered: let go of the pins. The reset pin goes low: on a Heltec V4 with a
            // colour screen instead of the OLED it is the backlight, which would stay lit.
            Wire.end();
#if defined(AGN_SCREEN_RST)
            digitalWrite(AGN_SCREEN_RST, LOW);
#endif
            return;
        }
        g_.setBusClock(400000);
        g_.setI2CAddress(AGN_SCREEN_ADDR << 1);
        g_.begin();
        g_.setContrast(60);
    }
    bool present() const { return present_; }
    // Two lines at once, e.g. at start-up or when the radio fails.
    void message(const char* a, const char* b) {
        if (!present_) return;
        g_.clearBuffer();
        g_.setFont(u8g2_font_7x13B_tr); g_.drawStr(0, 24, a);
        g_.setFont(u8g2_font_6x10_tr);  g_.drawStr(0, 44, b);
        g_.sendBuffer(); row_ = 8;
    }
    void on(bool yes) { if (present_ && yes != on_) { on_ = yes; g_.setPowerSave(yes ? 0 : 1); } }
    bool is_on() const { return present_ && on_; }
    // Draw; sent by the following tick()s.
    void show(const mesh::StatusLines& l, uint32_t now) {
        if (!is_on()) return;
        const uint8_t dx = (uint8_t)(now / 60000 % 3), dy = (uint8_t)(now / 180000 % 2);
        g_.clearBuffer();
        g_.setFont(u8g2_font_7x13B_tr); g_.drawStr(dx, 10 + dy, l.title);
        g_.setFont(u8g2_font_6x10_tr);
        for (uint8_t i = 0; i < mesh::StatusLines::LINES; i++) g_.drawStr(dx, 22 + dy + 10 * i, l.line[i]);
        row_ = 0;
    }
    void tick() { if (is_on() && row_ < 8) g_.updateDisplayArea(0, row_++, 16, 1); }
private:
    ScreenDriver g_{U8G2_R0, U8X8_PIN_NONE, AGN_SCREEN_SCL, AGN_SCREEN_SDA};
    bool present_ = false, on_ = true;
    uint8_t row_ = 8;
};
#endif
