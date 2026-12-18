#include "rns_fanout.h"

#include <string.h>

namespace mesh {

static_assert(sizeof(RnsFanout) < 1850, "RnsFanout must stay small");

void RnsFanout::init(uint32_t now_ms, uint16_t share_permille, uint32_t burst_ms, uint32_t start_ms) {
    memset(q_, 0, sizeof(q_));
    memset(seen_, 0, sizeof(seen_));
    seen_used_ = 0;
    has_key_ = own_ = 0;
    sending_ = false;
    count_ = 0;
    share_ = share_permille;
    burst_ = burst_ms > 0x7FFFFFFFUL ? 0x7FFFFFFFUL : burst_ms;
    if (start_ms == 0) start_ms = burst_;
    credit_ = start_ms > 0x7FFFFFFFUL ? 0x7FFFFFFF : (int32_t)start_ms;
    last_ms_ = now_ms;
    rem_ = 0;
    sent_ = dup_ = replaced_ = lost_ = 0;
}

void RnsFanout::accrue(uint32_t now_ms) {
    uint32_t elapsed = now_ms - last_ms_;   // wrap-safe
    last_ms_ = now_ms;
    if (elapsed == 0) return;
    if (credit_ >= (int32_t)burst_) { rem_ = 0; return; }
    if (share_ == 0) return;
    // Clamp so elapsed*share fits in 32 bits (65535 permille max -> 65535 ms * share ~ 4.29e9
    // would overflow, so use 64-bit); clamp elapsed to what could possibly matter.
    // Credit needed to reach the cap from the most negative debt is bounded by 2^32 ms of
    // credit anyway; 2^32 elapsed ms * 65535 fits in 64 bits.
    uint64_t acc = (uint64_t)elapsed * share_ + rem_;
    uint64_t add = acc / 1000;
    rem_ = (uint32_t)(acc % 1000);
    int64_t c = (int64_t)credit_ + (int64_t)add;
    if (c >= (int64_t)burst_) { c = burst_; rem_ = 0; }
    credit_ = (int32_t)c;
}

bool RnsFanout::is_seen(const uint8_t* key, uint32_t now_ms) const {
    for (uint8_t i = 0; i < RNS_FANOUT_SEEN; i++) {
        if (!(seen_used_ & (1u << i))) continue;
        if ((uint32_t)(now_ms - seen_[i].t) >= RNS_FANOUT_SEEN_TTL_MS) continue;  // expired
        if (memcmp(seen_[i].key, key, RNS_FANOUT_KEY) == 0) return true;
    }
    return false;
}

void RnsFanout::mark_seen(const uint8_t* key, uint32_t now_ms) {
    int pick = -1;
    uint32_t best_age = 0;
    for (uint8_t i = 0; i < RNS_FANOUT_SEEN; i++) {
        uint32_t age = now_ms - seen_[i].t;
        if (!(seen_used_ & (1u << i)) || age >= RNS_FANOUT_SEEN_TTL_MS) { pick = i; break; }  // free
        if (pick < 0 || age > best_age) { pick = i; best_age = age; }              // oldest
    }
    memcpy(seen_[pick].key, key, RNS_FANOUT_KEY);
    seen_[pick].t = now_ms;
    seen_used_ |= (uint16_t)(1u << pick);
}

// The bits of `m` above position `at` move down one; bit `at` goes.
static uint8_t bits_remove(uint8_t m, uint8_t at) {
    uint8_t low = (uint8_t)((1u << at) - 1);
    return (uint8_t)((m & low) | ((m >> 1) & (uint8_t)~low));
}
// The bits of `m` from position `at` up move up one; bit `at` becomes `v`.
static uint8_t bits_insert(uint8_t m, uint8_t at, bool v) {
    uint8_t low = (uint8_t)((1u << at) - 1);
    return (uint8_t)((m & low) | ((m & (uint8_t)~low) << 1) | ((v ? 1u : 0u) << at));
}

void RnsFanout::remove(uint8_t at) {
    if (at >= count_) return;
    if (at == 0) { serial_++; sending_ = false; }
    for (uint8_t i = (uint8_t)(at + 1); i < count_; i++) q_[i - 1] = q_[i];
    has_key_ = bits_remove(has_key_, at);
    own_     = bits_remove(own_, at);
    count_--;
}

RnsFanoutOffer RnsFanout::offer(const uint8_t* pkt, uint16_t len, const uint8_t* pkt_key,
                                const uint8_t* slot_key, uint32_t now_ms, bool own) {
    if (len > RNS_FANOUT_PKT_MAX) { lost_++; return RNS_FO_TOO_BIG; }
    if (pkt_key && is_seen(pkt_key, now_ms)) { dup_++; return RNS_FO_DUPLICATE; }

    const uint8_t first = sending_ ? 1 : 0;      // the packet going out is not touched
    RnsFanoutOffer res = RNS_FO_QUEUED;
    uint8_t at = count_;
    if (slot_key) {
        for (uint8_t i = first; i < count_; i++) {
            if ((has_key_ & (1u << i)) && memcmp(q_[i].key, slot_key, RNS_FANOUT_KEY) == 0
                && own == (bool)(own_ & (1u << i))) {
                at = i;
                res = RNS_FO_REPLACED;
                replaced_++;
                break;
            }
        }
    }
    if (res != RNS_FO_REPLACED) {
        if (count_ >= RNS_FANOUT_SLOTS) {        // the oldest that is not an own announce goes
            uint8_t drop = first;
            while (drop < count_ && (own_ & (1u << drop))) drop++;
            if (drop == count_) {
                if (!own) { lost_++; return RNS_FO_REFUSED; }
                drop = first;
            }
            remove(drop);
            lost_++;
            res = RNS_FO_FULL;
        }
        at = count_;
        if (own) { at = first; while (at < count_ && (own_ & (1u << at))) at++; }
        for (uint8_t i = count_; i > at; i--) q_[i] = q_[i - 1];
        has_key_ = bits_insert(has_key_, at, slot_key != nullptr);
        own_     = bits_insert(own_, at, own);
        count_++;
    }
    Slot& s = q_[at];
    if (len) memcpy(s.data, pkt, len);
    s.len = len;
    if (slot_key) memcpy(s.key, slot_key, RNS_FANOUT_KEY);

    if (pkt_key) mark_seen(pkt_key, now_ms);
    return res;
}

bool RnsFanout::head(const uint8_t** pkt, uint16_t* len) const {
    if (count_ == 0) return false;
    if (pkt) *pkt = q_[0].data;
    if (len) *len = q_[0].len;
    return true;
}

bool RnsFanout::ready(uint32_t now_ms) {
    accrue(now_ms);
    return count_ > 0 && credit_ > 0;
}

void RnsFanout::charge(uint32_t airtime_ms, uint32_t now_ms) {
    accrue(now_ms);
    int64_t c = (int64_t)credit_ - (int64_t)airtime_ms;
    if (c < INT32_MIN) c = INT32_MIN;
    credit_ = (int32_t)c;
    sending_ = count_ > 0;
}

void RnsFanout::sent(uint32_t airtime_ms, uint32_t now_ms) {
    charge(airtime_ms, now_ms);
    pop_front();
    sent_++;
}

void RnsFanout::drop_head() { pop_front(); }

int32_t RnsFanout::credit_ms(uint32_t now_ms) {
    accrue(now_ms);
    return credit_;
}

void RnsFanout::clear() {
    memset(q_, 0, sizeof(q_));
    memset(seen_, 0, sizeof(seen_));
    seen_used_ = 0;
    has_key_ = own_ = 0;
    sending_ = false;
    count_ = 0;
}

}  // namespace mesh
