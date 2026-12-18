// rns_replay.h — the latest Reticulum announce per destination, kept for late clients.
//
// A node in `kiss auto` hears announces whether or not a host is attached. Without a
// store, a host that connects later learns nothing until every peer announces again,
// which under the fan-out budget (rns_fanout.h) can be many minutes. This keeps the most
// recent announce for each destination so the node can replay the set to a host when it
// connects (RNode radio switched on).
//
// Pure logic: time is injected, no radio, no heap. Unit-tested in test/test_rns_replay.
#pragma once

#include <stdint.h>

#include "rnode.h"

namespace mesh {

constexpr uint8_t  RNS_REPLAY_SLOTS   = 8;
constexpr uint16_t RNS_REPLAY_PKT_MAX = 500;                 // the Reticulum MTU; announces with a long name pass 256
constexpr uint8_t  RNS_REPLAY_DEST    = 16;                  // destination hash length
constexpr uint32_t RNS_REPLAY_TTL_MS  = 30UL * 60 * 1000;    // = the edge's binding lifetime

class RnsReplay {
public:
    void clear();

    // Keep `pkt` as the latest announce for `dest`, replacing an earlier one for the same
    // destination. When every slot is live the oldest is evicted. False if it is too big.
    bool store(const uint8_t dest[RNS_REPLAY_DEST], const uint8_t* pkt, uint16_t len, uint32_t now_ms,
               const RxSignal& sig = RxSignal());

    // Walk the live entries. Start with *cursor = 0; each true return yields one announce
    // (with the signal it was heard at) and advances the cursor; false means the walk is over.
    bool next(uint8_t* cursor, const uint8_t** pkt, uint16_t* len, uint32_t now_ms,
              RxSignal* sig = nullptr) const;

    uint8_t count(uint32_t now_ms) const;                    // live entries

private:
    struct Slot {
        bool     used = false;
        uint8_t  dest[RNS_REPLAY_DEST];
        uint32_t t = 0;
        uint16_t len = 0;
        RxSignal sig;
        uint8_t  data[RNS_REPLAY_PKT_MAX];
    };
    bool live(const Slot& s, uint32_t now_ms) const {
        return s.used && (uint32_t)(now_ms - s.t) < RNS_REPLAY_TTL_MS;
    }
    Slot slots_[RNS_REPLAY_SLOTS];
};

}  // namespace mesh
