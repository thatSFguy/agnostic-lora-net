#pragma once

// Made-up people, to try the screens without a network. Nothing is sent.
//   Alice answers everything. Bob needs a second try. Carol is out of range: her messages fail.
//   Dave writes first, half a minute after the start. The others only announce themselves.

#include <Arduino.h>
#include "../ui/Messenger.h"

class DemoMessenger : public Messenger {
  struct Demo { const char* name; uint8_t hops; uint32_t heard_s; };
  static const int N = 8;
  static const Demo* cast() {
    static const Demo P[N] = {
      { "Alice", 1, 0 }, { "Bob at the lake", 2, 1 }, { "Carol", 3, 2 }, { "Dave", 1, 3 },
      { "Base camp \xF0\x9F\x94\xA5", 1, 4 }, { "", 2, 6 }, { "Weather station north ridge", 4, 9 }, { "Zo\xC3\xAB", 2, 12 },
    };
    return P;
  }
  struct Out { uint32_t ticket, at; int who; uint8_t step; };
  MessengerEvents* _ev = nullptr;
  uint8_t  _me[MSGR_ADDR];
  char     _name[MSGR_NAME] = "";
  bool     _contact[N] = {};
  Out      _out[8] = {};
  uint32_t _ticket = 0, _start = 0, _reply_at = 0;
  int      _replies = 0;
  bool     _dave = false;

  void addrOf(int i, uint8_t* a) const { for (int k = 0; k < MSGR_ADDR; k++) a[k] = (uint8_t)(i * 37 + k * 91 + 0x4D + i * k); }
  int  find(const uint8_t* addr) const {
    uint8_t a[MSGR_ADDR];
    for (int i = 0; i < N; i++) { addrOf(i, a); if (!memcmp(a, addr, MSGR_ADDR)) return i; }
    return -1;
  }
  void fill(int i, Person& p) const {
    memset(&p, 0, sizeof(p));
    addrOf(i, p.addr);
    strncpy(p.name, cast()[i].name, sizeof(p.name) - 1);
    p.hops = cast()[i].hops;
    p.heard_ms = _start + cast()[i].heard_s * 1000;
  }
  int nth(int i, bool contacts) const {
    for (int k = 0; k < N; k++) {
      const bool in = contacts ? _contact[k] : millis() - _start >= cast()[k].heard_s * 1000;
      if (in && i-- == 0) return k;
    }
    return -1;
  }
  int count(bool contacts) const { int n = 0; while (nth(n, contacts) >= 0) n++; return n; }
  void say(int who, const char* text) { uint8_t a[MSGR_ADDR]; addrOf(who, a); _ev->onMessage(a, text); }

public:
  void begin(MessengerEvents* ev) override { _ev = ev; _start = millis(); for (int k = 0; k < MSGR_ADDR; k++) _me[k] = 0xA0 + k; }
  void loop() override {
    const uint32_t now = millis();
    for (Out& o : _out) {
      if (!o.ticket || (int32_t)(now - o.at) < 0) continue;
      o.step++;
      o.at = now + 1500;
      const bool fails = o.who == 2, ok = !fails && o.step >= (o.who == 1 ? 3 : 2);
      const uint32_t t = o.ticket;
      if (ok || o.step > 3) {
        o.ticket = 0;
        _ev->onDelivery(t, ok ? Delivery::DELIVERED : Delivery::FAILED, ok ? o.step - 1 : 3);
        if (ok && o.who == 0) _reply_at = (now + 2000) | 1;
      } else _ev->onDelivery(t, Delivery::TRYING, o.step);
    }
    if (_reply_at && (int32_t)(now - _reply_at) >= 0) {
      static const char* SAYS[] = { "Got it \xF0\x9F\x91\x8D", "> how is the signal?\nGood here, two hops through the ridge.",
        "I'm walking up to the relay now, back in about an hour. If the battery reads low again I'll swap it and send you the numbers." };
      _reply_at = 0;
      say(0, SAYS[_replies++ % 3]);
    }
    if (!_dave && _name[0] && now - _start > 30000) { _dave = true; say(3, "Hi, saw your announce. Is this thing on? \xF0\x9F\x98\x80"); }
  }
  const uint8_t* address() const override { return _me; }
  const char* name() const override { return _name; }
  void setName(const char* n) override { strncpy(_name, n, sizeof(_name) - 1); }
  bool announce() override { return true; }
  int  heardCount() const override { return count(false); }
  bool heard(int i, Person& p) const override { int k = nth(i, false); if (k < 0) return false; fill(k, p); return true; }
  int  contactCount() const override { return count(true); }
  bool contact(int i, Person& p) const override { int k = nth(i, true); if (k < 0) return false; fill(k, p); return true; }
  bool addContact(const uint8_t* a) override { int k = find(a); if (k < 0) return false; return _contact[k] = true; }
  void removeContact(const uint8_t* a) override { int k = find(a); if (k >= 0) _contact[k] = false; }
  size_t maxText() const override { return 240; }
  uint32_t send(const uint8_t* a, const char*) override {
    const int k = find(a);
    for (Out& o : _out) if (k >= 0 && !o.ticket) { o = { ++_ticket, (uint32_t)millis() + 600, k, 0 }; return _ticket; }
    return 0;
  }
  uint32_t now() const override { return 1798221600u + millis() / 1000; }   // 25 Dec 2026, 18:00 UTC
  RadioInfo radio() const override { return { 906.625f, 62.5f, 7, 5, 22 }; }
  const char* version() const override { return "demo " AGN_FW_VERSION; }
};
