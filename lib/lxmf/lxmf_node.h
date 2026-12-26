// A small LXMF client: one address, the people it hears, short messages both ways.
// It speaks whole Reticulum packets to a Host and knows nothing of radios, files or screens.
//
// Short messages go out as single packets. Others may also open a link to us (lxmf_link.h), so
// everything they send arrives, up to MAX_WHOLE. What it does not do: open links itself, so no
// long messages or pictures from here; propagation nodes.
//
// Not thread-safe: call everything from one task. No heap, except
// what the Host lends for a large message; about 32 KB, so make it static.
#pragma once

#include "lxmf_link.h"

namespace lxmf {

class Host {
public:
  virtual ~Host() {}
  virtual bool send(const uint8_t* pkt, size_t n) = 0;          // false = not now, it is tried again
  virtual void random(uint8_t* out, size_t n) = 0;              // real random numbers: keys come from it
  // Small files by name. load returns the file's length (it may be more than cap), 0 if there is none.
  virtual size_t load(const char* file, uint8_t* out, size_t cap) = 0;
  virtual bool   save(const char* file, const uint8_t* data, size_t n) = 0;   // all or nothing
  // Memory for one large message while it arrives; nullptr = none, and the message is refused.
  virtual uint8_t* grab(size_t) { return nullptr; }
  virtual void     drop(uint8_t*) {}
};

constexpr uint32_t MAX_WHOLE = 640 * 1024;        // the largest message taken, as it is sent
constexpr size_t   TEXT_IN   = 2000;              // the longest text shown; the rest is cut

// A message that arrived. Everything it points to is gone after onMessage.
struct Incoming {
  const uint8_t* from;
  const uint8_t* id;                        // 32 bytes
  const char*    text;                      // may be empty when something else came
  double         time;                      // when it was written, by the sender's clock
  Rx             rx;
  bool           link;                      // over a link, not as a single packet
  bool           verified;                  // false: nobody told us the sender's key, so it may be from anyone
  const uint8_t* image; size_t image_len; const char* image_type;
  const uint8_t* reply_to;                  // the id of an earlier message, or nullptr
  const uint8_t* reaction_to; const char* reaction;   // not a message of its own then
};

enum class Sent : uint8_t { TRYING, DELIVERED, FAILED };

class Events {
public:
  virtual ~Events() {}
  virtual void onMessage(const Incoming& m) = 0;
  // FAILED can still become DELIVERED. `receipt`: how the proof reached us, only with DELIVERED.
  virtual void onDelivery(uint32_t ticket, Sent s, uint8_t attempt, const Rx* receipt) = 0;
  virtual void onTransfer(size_t done, size_t total) { (void)done; (void)total; }   // something large arrives; total 0: it ended
};

struct Peer {
  uint8_t  addr[HASH];
  uint8_t  pub[64];      bool has_key;
  uint8_t  ratchet[32];  bool has_ratchet;
  uint8_t  via[HASH];    bool has_via;
  uint8_t  random[10];                      // of the last announce
  char     name[NAME_MAX_];
  uint64_t time;                            // of the last announce, by their clock
  int64_t  ahead;                           // that clock minus our time since the start, in seconds
  uint32_t heard_ms;                        // 0 = not since the start
  uint8_t  hops, cost;
  Rx       rx;                              // of the last thing heard from them
  bool     used, contact;
};

class Node final : LinkUser {
public:
  static constexpr int PEERS = 64, CONTACTS = 32, OUTBOX = 8, ATTEMPTS = 5;
  static constexpr int RATCHETS = 12;       // days a message encrypted to an older announce can still be read
  static constexpr uint8_t MAX_COST = 20;   // more work than this per message is refused

  // Loads the identity or makes one. Everything else only after this.
  void begin(Host* host, Events* events, uint32_t now_ms);
  void loop(uint32_t now_ms);
  void receive(const uint8_t* pkt, size_t n, uint32_t now_ms, const Rx& rx = Rx());

  const uint8_t* address() const { return addr_; }
  const char* name() const { return name_; }
  void setName(const char* name);           // also announces it
  // Goes out as soon as the address has its proof of work: minutes after the very first start.
  void announce() { want_announce_ = true; }
  bool ready() const { return has_stamp_; }

  int  peerCount() const { return PEERS; }
  const Peer* peer(int i) const { return i >= 0 && i < PEERS && peers_[i].used ? &peers_[i] : nullptr; }
  const Peer* find(const uint8_t addr[HASH]) const { return const_cast<Node*>(this)->get(addr); }
  bool addContact(const uint8_t addr[HASH]);
  void removeContact(const uint8_t addr[HASH]);

  // A ticket for onDelivery, or 0: unknown person, too long, too many waiting, too much work asked.
  uint32_t send(const uint8_t to[HASH], const char* text);
  // The same for a reaction to the message with this id, from either side of the chat.
  uint32_t react(const uint8_t to[HASH], const uint8_t message[32], const char* emoji);
  const uint8_t* messageId(uint32_t ticket) const;    // 32 bytes, while it is in the outbox
  int links() const { return links_.open(); }

  uint32_t now() const;                     // Unix time, learned from others' announces; 0 = unknown
  void setTime(uint32_t unix_time);         // from something better, like GPS

  // Tuning.
  uint32_t tries_per_loop = 400;            // proof of work per loop(): a few milliseconds
  uint32_t retry_ms = 15000;                // how long a delivery proof may take
  uint32_t announce_every_ms = 20UL * 60 * 1000;   // once there is a name; 0 = only when asked. Under the 30
                                            // minutes a node remembers who is where (RNS_BINDING_TTL_MS)

private:
  enum Stage : uint8_t { FREE, NEW, PATH, READY, STAMPING, SENT, DELIVERED, FAILED };
  struct Letter {
    Stage    stage;
    uint8_t  attempt, asked;
    bool     stamped;
    uint32_t ticket, due;
    uint8_t  to[HASH], id[32];
    size_t   len;
    uint8_t  body[BODY_MAX];
    uint8_t  hash[ATTEMPTS][32];            // every attempt is a packet of its own; any may be answered
  };
  struct Ask { uint8_t want[HASH], tag[16]; uint32_t at; bool used, pending; };

  Peer*  get(const uint8_t* addr);
  Peer*  room();
  void   onAnnounce(const uint8_t* pkt, size_t n);
  void   onData(const uint8_t* pkt, size_t n, const uint8_t* data, size_t len);
  Got    take(const uint8_t* body, size_t n, const Rx& rx, bool link, bool last);
  Got    onLinkMessage(const uint8_t* body, size_t n, const Rx& rx, bool last) override;
  void   onPart(size_t done, size_t total) override { ev_->onTransfer(done, total); }
  void   onPathRequest(const uint8_t* d, size_t n);
  void   onProof(const uint8_t* to, const uint8_t* d, size_t n);
  uint32_t post(const uint8_t* to, const char* text, const uint8_t* react_to);
  void   ask(const uint8_t* want);
  void   work();
  void   sendAnnounce();
  void   newRatchet(uint64_t time);
  void   step(Letter& l);
  bool   transmit(Letter& l, Peer& p);
  void   finish(Letter& l, Stage s, const Rx* receipt = nullptr);
  void   saveMe();
  void   savePeople();
  void   loadPeople();
  uint64_t announceTime();
  bool   past(uint32_t t) const { return (int32_t)(now_ - t) >= 0; }

  Host*    host_ = nullptr;
  Events*  ev_ = nullptr;
  Identity me_;
  uint8_t  addr_[HASH];
  char     name_[NAME_MAX_] = "";
  uint8_t  stamp_[STAMP_NET]; bool has_stamp_ = false;
  uint8_t  ratchets_[RATCHETS][32] = {};    // private keys that change daily (§7.3), the newest first
  uint8_t  ratchet_pub_[32], ratchet_count_ = 0;
  uint64_t ratchet_time_ = 0;               // when the newest was made, by our announces' clock
  uint64_t last_time_ = 0;                  // of our last announce; the next must be later, over restarts too

  uint32_t now_ = 0; uint64_t up_ms_ = 0;
  int64_t  set_ahead_ = 0; bool time_set_ = false;

  Peer     peers_[PEERS] = {};
  Letter   out_[OUTBOX] = {};
  uint32_t next_ticket_ = 0;
  uint8_t  seen_[64][HASH] = {}; uint8_t seen_at_ = 0;     // messages already shown
  uint8_t  tags_[16][16] = {};   uint8_t tags_at_ = 0;     // path requests already answered
  Ask      asks_[4] = {};

  Links    links_;
  Rx       rx_ = {};                        // of the packet being handled
  Work     slow_, quick_;                   // the announce's; a message's or path request's
  int      quick_ask_ = -1, quick_out_ = -1;
  bool     want_announce_ = false, want_response_ = false, announced_ = false;
  uint32_t announced_at_ = 0;
  bool     dirty_ = false; uint32_t dirty_at_ = 0;
  uint8_t  io_[2 + CONTACTS * 146];
};

} // namespace lxmf
