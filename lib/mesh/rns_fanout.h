// rns_fanout.h — airtime-budgeted queue for Reticulum fan-out packets.
//
// Reticulum announces and PLAIN/GROUP broadcasts handed in by a host are expensive to
// distribute on the mesh. They are held in a small queue and released under an airtime
// budget (a share of wall-clock time, with a bounded burst), and repeats are suppressed
// by a short-memory list of recently seen packet hashes. A newer announce for the same
// destination replaces the one still queued, in place.
//
// The host's own announces go first and are never pushed out by anything else: until they
// are heard, no other node knows which node the host is on, so nothing can be sent to it.
// Announces a host only passes on (a Reticulum transport node) wait their turn like the rest.
//
// Pure logic, no radio: time is injected (wrap-safe). Unit-tested in test/test_rns_fanout.
#pragma once

#include <stdint.h>

namespace mesh {

constexpr uint8_t  RNS_FANOUT_SLOTS       = 3;      // queued packets
constexpr uint16_t RNS_FANOUT_PKT_MAX     = 500;    // bytes per queued packet: the Reticulum MTU
constexpr uint8_t  RNS_FANOUT_SEEN        = 16;     // recently-seen packet hashes
constexpr uint32_t RNS_FANOUT_SEEN_TTL_MS = 10UL * 60UL * 1000UL;
constexpr uint8_t  RNS_FANOUT_KEY         = 8;      // bytes of hash/key kept

enum RnsFanoutOffer : uint8_t {
    RNS_FO_QUEUED = 0,   // queued
    RNS_FO_REPLACED,     // replaced a queued packet with the same slot key
    RNS_FO_DUPLICATE,    // seen recently; not queued
    RNS_FO_TOO_BIG,      // longer than RNS_FANOUT_PKT_MAX; not queued
    RNS_FO_FULL,         // queued, but an older queued packet was dropped to make room
    RNS_FO_REFUSED       // queue full of the host's own announces; not queued, may be offered again
};

class RnsFanout {
public:
    // share_permille: share of wall-clock time that may be spent on fan-out airtime
    // (20 = 2 %). burst_ms: the most credit that can be saved up. start_ms: the credit to
    // start with, which may be more than burst_ms (0 = burst_ms).
    void init(uint32_t now_ms, uint16_t share_permille, uint32_t burst_ms, uint32_t start_ms = 0);

    // Offer a packet. pkt_key identifies this exact packet (duplicates within the seen TTL
    // are not queued). slot_key identifies what it supersedes (nullptr = never replaces).
    // own: an announce of the host itself, which goes ahead of everything else.
    // A packet whose copies are already going out is left alone: not replaced, not overtaken,
    // not dropped, so every target gets the same packet.
    RnsFanoutOffer offer(const uint8_t* pkt, uint16_t len, const uint8_t* pkt_key,
                         const uint8_t* slot_key, uint32_t now_ms, bool own = false);

    // Next packet to send, or false if the queue is empty.
    bool head(const uint8_t** pkt, uint16_t* len) const;

    // True if a packet is queued and the credit is above zero. Call often.
    bool ready(uint32_t now_ms);

    // The head packet was sent and cost airtime_ms: remove it and charge the credit
    // (which may go negative — a debt that delays the next release).
    void sent(uint32_t airtime_ms, uint32_t now_ms);

    // One copy of the head went out: charge it and keep the packet for the next copy.
    void charge(uint32_t airtime_ms, uint32_t now_ms);

    // Changes whenever the head packet leaves the queue, so a sender working through its
    // copies notices when the packet is gone.
    uint32_t head_serial() const { return serial_; }

    // Drop the head without charging.
    void drop_head();

    int32_t  credit_ms(uint32_t now_ms);    // current credit, after accrual
    uint8_t  queued() const { return count_; }
    uint32_t sent_count() const     { return sent_; }
    uint32_t dup_count() const      { return dup_; }
    uint32_t replaced_count() const { return replaced_; }
    uint32_t lost_count() const     { return lost_; }   // TOO_BIG + displaced by FULL

    // Empty the queue and the seen list; keep the budget settings and credit.
    void clear();

private:
    struct Slot {
        uint8_t  key[RNS_FANOUT_KEY];
        uint16_t len;
        uint8_t  data[RNS_FANOUT_PKT_MAX];
    };
    struct Seen {
        uint8_t  key[RNS_FANOUT_KEY];
        uint32_t t;
    };

    void accrue(uint32_t now_ms);
    bool is_seen(const uint8_t* key, uint32_t now_ms) const;
    void mark_seen(const uint8_t* key, uint32_t now_ms);
    void remove(uint8_t at);
    void pop_front() { remove(0); }

    Slot     q_[RNS_FANOUT_SLOTS];   // in sending order
    uint8_t  count_ = 0;
    Seen     seen_[RNS_FANOUT_SEEN];
    uint16_t seen_used_ = 0;         // bit i set = seen_[i] in use
    uint8_t  has_key_ = 0;           // bit i set = q_[i] carries a slot key
    uint8_t  own_ = 0;               // bit i set = q_[i] is the host's own announce
    bool     sending_ = false;       // a copy of q_[0] went out and more are to come

    int32_t  credit_ = 0;
    uint32_t burst_ = 0;
    uint16_t share_ = 0;
    uint32_t last_ms_ = 0;
    uint32_t serial_ = 0;
    uint32_t rem_ = 0;               // sub-ms remainder, in units of 1/1000 ms

    uint32_t sent_ = 0, dup_ = 0, replaced_ = 0, lost_ = 0;
};

}  // namespace mesh
