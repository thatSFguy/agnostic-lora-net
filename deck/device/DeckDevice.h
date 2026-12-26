#pragma once

// The T-Deck's hardware behind DeckHal: a 320x240 ST7789, the keyboard, trackball, touch panel
// and speaker, and small files on LittleFS. Pins as in MeshCore's lilygo_tdeck variant.
//
// The screen shares its SPI wires with the radio, so it is given the radio's SPI object instead of
// starting a second one on the same pins.

#include <Adafruit_ST7789.h>
#include <Arduino.h>
#include <LittleFS.h>
#include <SPI.h>
#include <Wire.h>
#include "../ui/DeckHal.h"
#include "DeckSound.h"

#define TFT_PIN_CS   12
#define TFT_PIN_DC   11
#define TFT_PIN_LED  42
#define BATT_PIN     4       // half the battery voltage

class DeckDevice : public DeckHal {
  Adafruit_ST7789 _tft;
  GFXcanvas16* _canvas = nullptr;
  DeckSound _sound;
  bool _on = false;
  uint16_t _mv = 0;
  uint32_t _mv_at = 0;
  const char* _files;        // files are called /<this>_<name>

public:
  bool keyboard = false;     // answered at the last look

  DeckDevice(SPIClass& spi, const char* files) : _tft(&spi, TFT_PIN_CS, TFT_PIN_DC, -1), _files(files) {}

  bool begin() {
    LittleFS.begin(true);
    _canvas = new GFXcanvas16(DECK_W, DECK_H);   // 150 kB: lands in PSRAM
    if (!_canvas || !_canvas->getBuffer()) return false;
    _tft.init(240, 320);
    _tft.setRotation(3);
    _tft.setSPISpeed(40000000);
    _tft.fillScreen(0);
    pinMode(TFT_PIN_LED, OUTPUT);
    _on = true;
    digitalWrite(TFT_PIN_LED, HIGH);
    _sound.begin();
    return true;
  }
  void loop() { _sound.loop(); }

  GFXcanvas16* gfx() override { return _canvas; }
  void push() override { if (_on) _tft.drawRGBBitmap(0, 0, _canvas->getBuffer(), DECK_W, DECK_H); }
  bool screenOn() const override { return _on; }
  void setScreen(bool on) override {
    if (on == _on) return;
    _on = on;
    if (!on) digitalWrite(TFT_PIN_LED, LOW);
    _tft.enableSleep(!on);
    if (on) { delay(5); push(); digitalWrite(TFT_PIN_LED, HIGH); }   // no flash of an old picture
  }
  void play(const DeckNote* notes, int count) override { _sound.play(notes, count); }
  uint16_t batteryMv() override {
    if (!_mv_at || millis() - _mv_at > 10000) {
      uint32_t sum = 0;
      for (int i = 0; i < 8; i++) sum += analogReadMilliVolts(BATT_PIN);
      _mv = sum / 4;         // 8 samples of half the voltage
      _mv_at = millis() | 1;
    }
    return _mv;
  }
  bool keyboardPresent() const override { return keyboard; }

  size_t load(const char* name, uint8_t* buf, size_t cap) override {
    char path[24]; snprintf(path, sizeof(path), "/%s_%s", _files, name);
    if (!LittleFS.exists(path)) return 0;
    fs::File f = LittleFS.open(path, "r");
    if (!f) return 0;
    const size_t n = f.read(buf, cap);
    f.close();
    return n;
  }
  void remove(const char* name) override {
    char path[24]; snprintf(path, sizeof(path), "/%s_%s", _files, name);
    if (LittleFS.exists(path)) LittleFS.remove(path);
  }
  // Written beside the old file and then renamed: a power cut leaves one of the two whole.
  bool save(const char* name, const uint8_t* buf, size_t len) override {
    char path[24]; snprintf(path, sizeof(path), "/%s_%s", _files, name);
    fs::File f = LittleFS.open("/deck_new", "w");
    if (!f) return false;
    const bool ok = len == 0 || f.write(buf, len) == len;
    f.close();
    return ok && LittleFS.rename("/deck_new", path);
  }
};
