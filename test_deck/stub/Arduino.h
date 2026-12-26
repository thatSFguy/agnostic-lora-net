#pragma once
// Just enough Arduino to build the T-Deck's screens on a PC. Time is moved by the test.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef bool boolean;
#define PROGMEM
#define pgm_read_byte(a)    (*(const uint8_t*)(a))
#define pgm_read_word(a)    (*(const uint16_t*)(a))
#define pgm_read_dword(a)   (*(const uint32_t*)(a))
#define pgm_read_pointer(a) (*(void* const*)(a))
#define F(s) (s)
class __FlashStringHelper;
class String { public: const char* c_str() const { return ""; } unsigned length() const { return 0; } };
extern unsigned long fake_ms;
inline unsigned long millis() { return fake_ms; }
inline void yield() {}
#include "Print.h"
