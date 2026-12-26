#pragma once

// The T-Deck as the screens see it. deck/device is the real one; test_deck runs on a PC.

#include <Adafruit_GFX.h>

#define DECK_W 320
#define DECK_H 240

// key codes; printable keys are ASCII
#define KEY_BACKSPACE   0x08
#define KEY_ENTER       0x0D
#define KEY_UP          0x101
#define KEY_DOWN        0x102
#define KEY_LEFT        0x103
#define KEY_RIGHT       0x104
#define KEY_CLICK       0x105     // trackball pressed
#define KEY_LONG_PRESS  0x106

struct DeckNote { uint16_t freq; uint16_t ms; };   // freq 0 = rest

class DeckHal {
public:
  virtual ~DeckHal() {}
  virtual GFXcanvas16* gfx() = 0;                  // the whole screen; drawn on, then push()ed
  virtual void push() = 0;
  virtual bool screenOn() const = 0;
  virtual void setScreen(bool on) = 0;
  virtual void play(const DeckNote* notes, int count) = 0;
  virtual uint16_t batteryMv() = 0;                // 0 = not known
  virtual bool keyboardPresent() const = 0;
  // small files; load returns the bytes read, 0 if there is none
  virtual size_t load(const char* name, uint8_t* buf, size_t cap) = 0;
  virtual bool   save(const char* name, const uint8_t* buf, size_t len) = 0;
  virtual void   remove(const char* name) = 0;     // nothing happens if there is none
};
