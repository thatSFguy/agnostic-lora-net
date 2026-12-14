#include "sar_pool.h"

namespace mesh {

static_assert(sizeof(SarPool) < 1750, "SarPool must stay small");
static_assert(SAR_POOL_FRAGS <= 8, "got_mask is a uint8_t");

static inline uint16_t rd_u16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd_u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t sar_fragment_total_len(const uint8_t* payload, uint16_t len) {
    if (!payload || !sar_is_fragment(payload, len)) return 0;
    return rd_u32(payload + 10);
}

bool SarPoolSlot::complete() const {
    return used && frag_count != 0 && got_count == frag_count;
}

bool SarPoolSlot::verify() const {
    return complete() && sar_crc32(buf, total_len) == total_crc;
}

uint16_t SarPoolSlot::missing(uint16_t* out, uint16_t cap) const {
    uint16_t n = 0;
    if (!used) return 0;
    for (uint16_t i = 0; i < frag_count && n < cap; i++) {
        if (!(got_mask & (1u << i))) out[n++] = i;
    }
    return n;
}

SarPoolSlot* SarPool::find(node_id_t src, uint16_t xfer_id) {
    for (uint8_t i = 0; i < SAR_POOL_SLOTS; i++) {
        SarPoolSlot& s = slots_[i];
        if (s.used && s.xfer_id == xfer_id && s.src == src) return &s;
    }
    return nullptr;
}

SarPoolAdd SarPool::add(node_id_t src, const uint8_t* payload, uint16_t len,
                        uint32_t now_ms, SarPoolSlot** slot) {
    if (!payload || !sar_is_fragment(payload, len)) return SAR_POOL_REJECT;

    uint16_t xfer  = rd_u16(payload + 4);
    uint16_t idx   = rd_u16(payload + 6);
    uint16_t count = rd_u16(payload + 8);
    uint32_t tlen  = rd_u32(payload + 10);
    uint32_t tcrc  = rd_u32(payload + 14);

    if (tlen == 0 || tlen > SAR_POOL_MAX) return SAR_POOL_REJECT;
    if (count == 0 || idx >= count || count != sar_frag_count(tlen)) return SAR_POOL_REJECT;
    uint32_t off    = (uint32_t)idx * SAR_CHUNK;
    uint16_t expect = (uint16_t)((idx == count - 1) ? (tlen - off) : SAR_CHUNK);
    if ((uint16_t)(len - SAR_HDR_BYTES) != expect) return SAR_POOL_REJECT;

    SarPoolSlot* s = find(src, xfer);
    if (s) {
        if (count != s->frag_count || tlen != s->total_len || tcrc != s->total_crc)
            return SAR_POOL_REJECT;
        s->last_ms = now_ms;
        if (s->got_mask & (1u << idx)) {
            if (slot) *slot = s;
            return SAR_POOL_DUP;
        }
        memcpy(s->buf + off, payload + SAR_HDR_BYTES, expect);
        s->got_mask |= (uint8_t)(1u << idx);
        s->got_count++;
        if (slot) *slot = s;
        return SAR_POOL_MORE;
    }

    // Claim a slot: free, else oldest complete, else stalest incomplete.
    SarPoolSlot* victim = nullptr;
    bool victim_complete = false;
    uint32_t victim_age = 0;
    for (uint8_t i = 0; i < SAR_POOL_SLOTS; i++) {
        SarPoolSlot& c = slots_[i];
        if (!c.used) { victim = &c; break; }
        bool comp = c.complete();
        uint32_t age = now_ms - c.last_ms;      // wrap-safe
        if (!victim || (comp && !victim_complete) ||
            (comp == victim_complete && age > victim_age)) {
            victim = &c; victim_complete = comp; victim_age = age;
        }
    }
    if (victim->used && !victim_complete) evicted_++;

    s = victim;
    s->used = true;
    s->src = src;
    s->xfer_id = xfer;
    s->frag_count = count;
    s->total_len = tlen;
    s->total_crc = tcrc;
    s->got_mask = (uint8_t)(1u << idx);
    s->got_count = 1;
    s->last_ms = now_ms;
    s->delivered = false;
    s->done_sent = false;
    s->fast_nacked = false;
    s->nack_rounds = 0;
    s->nack_at_ms = now_ms;
    s->nack_jit = 0;
    memcpy(s->buf + off, payload + SAR_HDR_BYTES, expect);
    if (slot) *slot = s;
    return SAR_POOL_NEW;
}

void SarPool::release(SarPoolSlot* s) {
    if (!s) return;
    for (uint8_t i = 0; i < SAR_POOL_SLOTS; i++)
        if (&slots_[i] == s) { s->used = false; return; }
}

void SarPool::clear() {
    for (uint8_t i = 0; i < SAR_POOL_SLOTS; i++) slots_[i].used = false;
    evicted_ = 0;
}

uint8_t SarPool::active_count() const {
    uint8_t n = 0;
    for (uint8_t i = 0; i < SAR_POOL_SLOTS; i++)
        if (slots_[i].used && !slots_[i].complete()) n++;
    return n;
}

uint32_t SarPool::evicted_count() const { return evicted_; }

} // namespace mesh
