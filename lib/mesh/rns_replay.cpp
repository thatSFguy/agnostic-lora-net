#include "rns_replay.h"

#include <string.h>

namespace mesh {

void RnsReplay::clear() {
    for (uint8_t i = 0; i < RNS_REPLAY_SLOTS; i++) slots_[i].used = false;
}

bool RnsReplay::store(const uint8_t dest[RNS_REPLAY_DEST], const uint8_t* pkt, uint16_t len,
                      uint32_t now_ms, const RxSignal& sig) {
    if (len == 0 || len > RNS_REPLAY_PKT_MAX) return false;
    Slot* pick = nullptr;
    for (uint8_t i = 0; i < RNS_REPLAY_SLOTS; i++)           // same destination: replace
        if (slots_[i].used && memcmp(slots_[i].dest, dest, RNS_REPLAY_DEST) == 0) { pick = &slots_[i]; break; }
    if (!pick) {
        uint32_t best_age = 0;
        for (uint8_t i = 0; i < RNS_REPLAY_SLOTS; i++) {
            if (!live(slots_[i], now_ms)) { pick = &slots_[i]; break; }       // free or expired
            uint32_t age = now_ms - slots_[i].t;
            if (!pick || age > best_age) { pick = &slots_[i]; best_age = age; }  // else the oldest
        }
    }
    pick->used = true;
    memcpy(pick->dest, dest, RNS_REPLAY_DEST);
    pick->t   = now_ms;
    pick->len = len;
    pick->sig = sig;
    memcpy(pick->data, pkt, len);
    return true;
}

bool RnsReplay::next(uint8_t* cursor, const uint8_t** pkt, uint16_t* len, uint32_t now_ms,
                     RxSignal* sig) const {
    while (*cursor < RNS_REPLAY_SLOTS) {
        const Slot& s = slots_[(*cursor)++];
        if (!live(s, now_ms)) continue;
        *pkt = s.data; *len = s.len;
        if (sig) *sig = s.sig;
        return true;
    }
    return false;
}

uint8_t RnsReplay::count(uint32_t now_ms) const {
    uint8_t n = 0;
    for (uint8_t i = 0; i < RNS_REPLAY_SLOTS; i++) if (live(slots_[i], now_ms)) n++;
    return n;
}

}  // namespace mesh
