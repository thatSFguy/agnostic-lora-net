#pragma once

// What the T-Deck's screens need from a messaging network, and nothing about how it is done.
// The demo (deck/demo) answers with made-up people; the real one will be LXMF over RLM.
//
// A person is a 16-byte address, as in Reticulum. Texts are UTF-8, NUL-terminated.

#include <stddef.h>
#include <stdint.h>

#define MSGR_ADDR   16
#define MSGR_NAME   32
#define MSGR_ID     32      // of a message
#define MSGR_TEXT   2200    // longest text shown, in bytes

// How something reached us.
struct Signal {
  float   rssi, snr;          // dBm, dB: of the last radio hop
  bool    ok;                 // the radio measured these
  uint8_t mesh_hops;          // radio hops through the mesh, 0 = unknown
  uint8_t hops;               // Reticulum hops, 0 = unknown
};

struct Person {
  uint8_t  addr[MSGR_ADDR];
  char     name[MSGR_NAME];   // "" when they sent none
  uint32_t heard_ms;          // millis() at their last announce; 0 = not since the start
  uint8_t  hops;              // 0 = unknown
  Signal   signal;            // of the last thing heard from them
};

struct MsgIn {                // everything it points to is gone after onMessage
  const uint8_t* addr;
  const uint8_t* id;          // MSGR_ID bytes
  const char*    text;        // may be empty beside a picture
  uint32_t       written;     // Unix time by the sender's clock; may be nonsense
  Signal         signal;
  bool           link;        // came over a link, not as a single packet
  bool           verified;    // false: the sender's key is not known, so it may be from anyone
  const uint8_t* image; size_t image_len; const char* image_type;   // nullptr if there is none
  const uint8_t* reply_to;    // id of an earlier message, or nullptr
  const uint8_t* reaction_to; const char* reaction;                 // then it is only a reaction to that one
};

struct RadioInfo { float freq_mhz, bw_khz; uint8_t sf, cr; int8_t power_dbm; };

enum class Delivery : uint8_t { TRYING, DELIVERED, FAILED };

class MessengerEvents {
public:
  virtual void onMessage(const MsgIn& m) = 0;
  // What became of a text send() took; attempt counts from 1. FAILED can still become DELIVERED.
  // `receipt`: how the proof of it reached us; nullptr if there is none.
  virtual void onDelivery(uint32_t ticket, Delivery d, uint8_t attempt, const Signal* receipt) = 0;
  // Something large is arriving; total 0: that has ended. A message follows if it went well.
  virtual void onTransfer(size_t done, size_t total) = 0;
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
  // A reaction to the message with this id. It reports like a text; the ticket is its own.
  virtual uint32_t react(const uint8_t* addr, const uint8_t* id, const char* emoji) = 0;
  virtual const uint8_t* messageId(uint32_t ticket) const = 0;   // MSGR_ID bytes, just after send(); or nullptr

  virtual uint32_t  now() const = 0;                     // Unix time; 0 = not known yet
  virtual RadioInfo radio() const = 0;
  virtual const char* version() const = 0;
};
