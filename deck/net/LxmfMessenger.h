#pragma once

// The T-Deck's messages over Reticulum: lib/lxmf behind the screens' Messenger interface.
// What carries the packets and keeps the files is the Host's business.

#include <string.h>

#include "../../lib/lxmf/lxmf_node.h"
#include "../ui/Messenger.h"

class LxmfMessenger : public Messenger, lxmf::Events {
public:
  typedef uint32_t (*Clock)();                           // millis()
  LxmfMessenger(lxmf::Host& host, Clock ms, const char* version) : _host(host), _ms(ms), _version(version) {}

  void begin(MessengerEvents* events) override { _events = events; node.begin(&_host, this, _ms()); }
  void loop() override { node.loop(_ms()); }
  void receive(const uint8_t* pkt, size_t n, const lxmf::Rx& rx = lxmf::Rx()) { node.receive(pkt, n, _ms(), rx); }

  const uint8_t* address() const override { return node.address(); }
  const char* name() const override { return node.name(); }
  void setName(const char* name) override { node.setName(name); }
  bool announce() override { node.announce(); return true; }

  int  heardCount() const override { return count([](const lxmf::Peer& p) { return p.heard_ms != 0; }); }
  bool heard(int i, Person& out) const override { return nth(i, out, [](const lxmf::Peer& p) { return p.heard_ms != 0; }); }
  int  contactCount() const override { return count([](const lxmf::Peer& p) { return p.contact; }); }
  bool contact(int i, Person& out) const override { return nth(i, out, [](const lxmf::Peer& p) { return p.contact; }); }
  bool addContact(const uint8_t* addr) override { return node.addContact(addr); }
  void removeContact(const uint8_t* addr) override { node.removeContact(addr); }

  size_t   maxText() const override { return lxmf::TEXT_MAX; }
  uint32_t send(const uint8_t* addr, const char* text) override { return node.send(addr, text); }
  uint32_t react(const uint8_t* addr, const uint8_t* id, const char* emoji) override { return node.react(addr, id, emoji); }
  const uint8_t* messageId(uint32_t ticket) const override { return node.messageId(ticket); }
  uint32_t now() const override { return node.now(); }
  RadioInfo radio() const override { return radio_info; }
  const char* version() const override { return _version; }

  lxmf::Node node;
  RadioInfo  radio_info = {};

private:
  static_assert(MSGR_ADDR == lxmf::HASH && MSGR_NAME == lxmf::NAME_MAX_, "one kind of person");
  static_assert(MSGR_TEXT > lxmf::TEXT_IN + 160, "nothing is cut twice");
  static Signal signal(const lxmf::Rx& r) { return { r.rssi, r.snr, r.ok, r.mesh_hops, r.hops }; }
  void onMessage(const lxmf::Incoming& m) override {
    const uint32_t written = m.time > 0 && m.time < 4294967040.0 ? (uint32_t)m.time : 0;
    _events->onMessage({ m.from, m.id, m.text, written, signal(m.rx), m.link, m.verified, m.image, m.image_len, m.image_type,
                         m.reply_to, m.reaction_to, m.reaction });
  }
  void onDelivery(uint32_t ticket, lxmf::Sent s, uint8_t attempt, const lxmf::Rx* receipt) override {
    Signal how = {}; if (receipt) how = signal(*receipt);
    _events->onDelivery(ticket, s == lxmf::Sent::DELIVERED ? Delivery::DELIVERED : s == lxmf::Sent::FAILED ? Delivery::FAILED : Delivery::TRYING,
                        attempt, receipt ? &how : nullptr);
  }
  void onTransfer(size_t done, size_t total) override { _events->onTransfer(done, total); }
  template <class F> int count(F want) const {
    int n = 0; for (int i = 0; i < node.peerCount(); i++) { auto* p = node.peer(i); n += p && want(*p); }
    return n;
  }
  template <class F> bool nth(int at, Person& out, F want) const {
    for (int i = 0; i < node.peerCount(); i++) {
      auto* p = node.peer(i); if (!p || !want(*p) || at--) continue;
      memcpy(out.addr, p->addr, sizeof out.addr); memcpy(out.name, p->name, sizeof out.name);
      out.heard_ms = p->heard_ms; out.hops = p->hops; out.signal = signal(p->rx);
      return true;
    }
    return false;
  }

  lxmf::Host& _host; Clock _ms; const char* _version;
  MessengerEvents* _events = nullptr;
};
