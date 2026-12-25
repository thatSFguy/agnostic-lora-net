#pragma once

// What the T-Deck's screens need from a messaging network, and nothing about how it is done.
// The demo (deck/demo) answers with made-up people; the real one will be LXMF over ALN.
//
// A person is a 16-byte address, as in Reticulum. Texts are UTF-8, NUL-terminated.

#include <stddef.h>
#include <stdint.h>

#define MSGR_ADDR   16
#define MSGR_NAME   32
#define MSGR_TEXT   300     // longest text shown, in bytes

struct Person {
  uint8_t  addr[MSGR_ADDR];
  char     name[MSGR_NAME];   // "" when they sent none
  uint32_t heard_ms;          // millis() at their last announce; 0 = not since the start
  uint8_t  hops;              // 0 = unknown
};

struct RadioInfo { float freq_mhz, bw_khz; uint8_t sf, cr; int8_t power_dbm; };

enum class Delivery : uint8_t { TRYING, DELIVERED, FAILED };

class MessengerEvents {
public:
  virtual void onMessage(const uint8_t* addr, const char* text) = 0;
  // What became of a text send() took; attempt counts from 1. FAILED can still become DELIVERED.
  virtual void onDelivery(uint32_t ticket, Delivery d, uint8_t attempt) = 0;
};

class Messenger {
public:
  virtual ~Messenger() {}
  virtual void begin(MessengerEvents* events) = 0;
  virtual void loop() = 0;

  // us
  virtual const uint8_t* address() const = 0;
  virtual const char*    name() const = 0;               // "" until one is chosen
  virtual void           setName(const char* name) = 0;
  virtual bool           announce() = 0;                 // tell the network we are here

  // people who announced themselves, in any order
  virtual int  heardCount() const = 0;
  virtual bool heard(int i, Person& out) const = 0;

  // people we have a chat with: kept over a restart
  virtual int  contactCount() const = 0;
  virtual bool contact(int i, Person& out) const = 0;
  virtual bool addContact(const uint8_t* addr) = 0;      // true too if they already are one
  virtual void removeContact(const uint8_t* addr) = 0;

  // Longest text one message carries. send() returns a ticket for onDelivery, 0 if it cannot send.
  virtual size_t   maxText() const = 0;
  virtual uint32_t send(const uint8_t* addr, const char* text) = 0;

  virtual uint32_t  now() const = 0;                     // Unix time; 0 = not known yet
  virtual RadioInfo radio() const = 0;
  virtual const char* version() const = 0;
};
