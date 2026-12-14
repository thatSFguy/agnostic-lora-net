#include "sar_out.h"

namespace mesh {

static_assert(sizeof(SarOut) <= 5700, "SarOut must stay small");
static_assert(SAR_OUT_FRAGS <= 8, "resend_mask is a uint8_t");

void SarOut::init(uint32_t grace_ms, uint32_t done_gap_ms, uint32_t other_gap_ms) {
    grace_ms_ = grace_ms; done_gap_ms_ = done_gap_ms; other_gap_ms_ = other_gap_ms;
    clear();
}

void SarOut::clear() {
    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++) slots_[i].state = SAR_OUT_FREE;
    seq_ = 0; pass_end_ms_ = 0; have_pass_ = false; evicted_ = 0;
}

int SarOut::find(const node_id_t& peer, uint16_t xfer_id) const {
    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++) {
        const SarOutSlot& s = slots_[i];
        if (s.state != SAR_OUT_FREE && s.xfer_id == xfer_id && s.dst == peer) return i;
    }
    return -1;
}

SarOutOffer SarOut::offer(const node_id_t& dst, const uint8_t* payload, uint16_t len,
                          uint16_t xfer_id, uint32_t now, uint8_t* slot_out) {
    (void)now;
    if (!payload || len == 0 || len > SAR_OUT_MAX) return SAR_OUT_TOO_BIG;

    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++) {
        const SarOutSlot& s = slots_[i];
        bool live = s.state == SAR_OUT_WAITING || s.state == SAR_OUT_SENDING || resending(s);
        if (live && s.len == len && s.dst == dst && memcmp(s.buf, payload, len) == 0)
            return SAR_OUT_DUP;
    }

    int pick = -1;
    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++)
        if (slots_[i].state == SAR_OUT_FREE) { pick = i; break; }
    if (pick < 0) {
        for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++)       // oldest DONE
            if (slots_[i].state == SAR_OUT_DONE && (pick < 0 || slots_[i].seq < slots_[pick].seq)) pick = i;
    }
    if (pick < 0) {
        for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++)       // oldest idle SENT
            if (slots_[i].state == SAR_OUT_SENT && slots_[i].resend_mask == 0 &&
                (pick < 0 || slots_[i].seq < slots_[pick].seq)) pick = i;
    }
    if (pick < 0) return SAR_OUT_FULL;
    if (slots_[pick].state != SAR_OUT_FREE) evicted_++;

    SarOutSlot& s = slots_[pick];
    s.state = SAR_OUT_WAITING;
    s.dst = dst;
    s.len = len;
    s.xfer_id = xfer_id;
    memcpy(s.buf, payload, len);
    s.crc = sar_crc32(payload, len);
    s.count = (uint8_t)sar_frag_count(len);
    s.next_idx = 0;
    s.resend_mask = 0;
    s.seq = seq_++;
    s.sent_ms = 0;
    if (slot_out) *slot_out = (uint8_t)pick;
    return SAR_OUT_QUEUED;
}

static inline uint8_t lowest_bit(uint8_t m) {
    uint8_t i = 0;
    while (!(m & (1u << i))) i++;
    return i;
}

bool SarOut::peek(uint32_t now, SarOutPick* out) const {
    if (!out) return false;

    // 1. a first pass in progress is never interleaved
    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++) {
        const SarOutSlot& s = slots_[i];
        if (s.state == SAR_OUT_SENDING) {
            out->slot = i; out->idx = s.next_idx; out->resend = false;
            out->last = (uint16_t)(s.next_idx + 1) >= s.count;
            return true;
        }
    }
    // 2. requested resends, oldest packet first
    int best = -1;
    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++)
        if (resending(slots_[i]) && (best < 0 || slots_[i].seq < slots_[best].seq)) best = i;
    if (best >= 0) {
        const SarOutSlot& s = slots_[best];
        uint8_t idx = lowest_bit(s.resend_mask);
        out->slot = (uint8_t)best; out->idx = idx; out->resend = true;
        out->last = (uint16_t)(idx + 1) >= s.count;
        return true;
    }
    // 3. oldest WAITING slot that may start
    if (have_pass_ && (uint32_t)(now - pass_end_ms_) < other_gap_ms_) return false;
    best = -1;
    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++) {
        const SarOutSlot& s = slots_[i];
        if (s.state != SAR_OUT_WAITING) continue;
        if (best >= 0 && s.seq > slots_[best].seq) continue;
        bool blocked = false;
        for (uint8_t j = 0; j < SAR_OUT_SLOTS && !blocked; j++) {
            if (j == i) continue;
            const SarOutSlot& o = slots_[j];
            if (!(o.dst == s.dst)) continue;
            if (o.state == SAR_OUT_SENDING || o.state == SAR_OUT_SENT || o.state == SAR_OUT_DONE ||
                (o.state == SAR_OUT_WAITING && o.seq < s.seq)) blocked = true;
        }
        if (!blocked) best = i;
    }
    if (best < 0) return false;
    out->slot = (uint8_t)best; out->idx = 0; out->resend = false;
    out->last = (slots_[best].count == 1);
    return true;
}

void SarOut::advance(const SarOutPick& p, uint32_t now) {
    if (p.slot >= SAR_OUT_SLOTS) return;
    SarOutSlot& s = slots_[p.slot];
    if (p.resend) {
        if (s.state != SAR_OUT_SENT) return;
        s.resend_mask &= (uint8_t)~(1u << p.idx);
        if (s.resend_mask == 0) { s.sent_ms = now; pass_end_ms_ = now; have_pass_ = true; }
    } else {
        if (s.state != SAR_OUT_WAITING && s.state != SAR_OUT_SENDING) return;
        s.state = SAR_OUT_SENDING;
        s.next_idx = (uint8_t)(p.idx + 1);
        if (s.next_idx >= s.count) {
            s.state = SAR_OUT_SENT; s.sent_ms = now;
            pass_end_ms_ = now; have_pass_ = true;
        }
    }
}

bool SarOut::on_done(const node_id_t& src, uint16_t xfer_id, uint32_t now) {
    int i = find(src, xfer_id);
    if (i < 0 || slots_[i].state != SAR_OUT_SENT) return false;
    slots_[i].state = SAR_OUT_DONE;
    slots_[i].resend_mask = 0;
    slots_[i].sent_ms = now;
    return true;
}

uint8_t SarOut::on_nack(const node_id_t& src, uint16_t xfer_id, const uint16_t* idx, uint16_t n,
                        uint32_t now) {
    (void)now;
    int i = find(src, xfer_id);
    if (i < 0 || !idx) return 0;
    SarOutSlot& s = slots_[i];
    if (s.state != SAR_OUT_SENDING && s.state != SAR_OUT_SENT) return 0;
    uint8_t ok = 0;
    for (uint16_t k = 0; k < n; k++) {
        if (idx[k] < s.count) { s.resend_mask |= (uint8_t)(1u << idx[k]); if (ok < 255) ok++; }
    }
    return ok;
}

void SarOut::tick(uint32_t now) {
    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++) {
        SarOutSlot& s = slots_[i];
        if (s.state == SAR_OUT_SENT && s.resend_mask == 0 && (uint32_t)(now - s.sent_ms) >= grace_ms_)
            s.state = SAR_OUT_FREE;
        else if (s.state == SAR_OUT_DONE && (uint32_t)(now - s.sent_ms) >= done_gap_ms_)
            s.state = SAR_OUT_FREE;
    }
}

bool SarOut::busy() const {
    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++) {
        const SarOutSlot& s = slots_[i];
        if (s.state == SAR_OUT_WAITING || s.state == SAR_OUT_SENDING || resending(s)) return true;
    }
    return false;
}

uint8_t SarOut::used_count() const {
    uint8_t n = 0;
    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++) if (slots_[i].state != SAR_OUT_FREE) n++;
    return n;
}

uint8_t SarOut::waiting_count() const {
    uint8_t n = 0;
    for (uint8_t i = 0; i < SAR_OUT_SLOTS; i++) if (slots_[i].state == SAR_OUT_WAITING) n++;
    return n;
}

} // namespace mesh
