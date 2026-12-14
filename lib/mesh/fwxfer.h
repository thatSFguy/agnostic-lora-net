// fwxfer.h — firmware image transfer between nodes: message codec and receive bookkeeping.
//
// The image is cut into FWX_CHUNK-byte chunks. A sender pushes DATA messages (ordinary
// routed unicast, acknowledged hop by hop). The receiver keeps one bit a chunk. The sender
// asks with QUERY and gets a STATUS back that lists what is still missing, then sends
// those again. Nothing here is trusted: what makes an image acceptable is the hash in the
// signed manifest (control SET key CTRL_SET_FW), checked over the whole image at the end.
//
// Portable: no flash, no radio. The firmware does the writing and the hashing.
#pragma once
#include <stdint.h>
#include <string.h>

namespace mesh {

constexpr uint16_t FWX_CHUNK      = 192;                  // bytes of image in one DATA message
constexpr uint32_t FWX_MAX_IMAGE  = 393216;               // slot size (loader/layout.h)
constexpr uint16_t FWX_MAX_CHUNKS = FWX_MAX_IMAGE / FWX_CHUNK;   // 2048
constexpr uint8_t  FWX_HASH_BYTES = 28;                   // blake2b-224 of the image, in the manifest
constexpr uint8_t  FWX_MAX_RANGES = 24;                   // missing ranges in one STATUS

enum FwxOp : uint8_t { FWX_DATA = 1, FWX_QUERY = 2, FWX_STATUS = 3 };
enum FwxState : uint8_t {
    FWX_IDLE = 0,        // no manifest
    FWX_PREPARING = 1,   // erasing the slot
    FWX_RECEIVING = 2,
    FWX_STAGED = 3,      // complete and the hash matches: ready to install
    FWX_BAD = 4,         // complete but the hash does not match
};

struct FwxRange { uint16_t start, count; };
struct FwxStatus {
    uint8_t  state;
    uint16_t total, have;
    uint8_t  n;
    FwxRange r[FWX_MAX_RANGES];
};

inline void fwx_put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
inline uint16_t fwx_get16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }

// DATA: [op][idx u16][bytes]. Returns the message length, 0 if it does not fit.
inline uint16_t fwx_build_data(uint16_t idx, const uint8_t* data, uint16_t n, uint8_t* out, uint16_t cap) {
    if (n == 0 || n > FWX_CHUNK || cap < (uint16_t)(3 + n)) return 0;
    out[0] = FWX_DATA; fwx_put16(out + 1, idx); memcpy(out + 3, data, n);
    return (uint16_t)(3 + n);
}
inline bool fwx_parse_data(const uint8_t* m, uint16_t len, uint16_t* idx, const uint8_t** data, uint16_t* n) {
    if (len < 4 || m[0] != FWX_DATA || len - 3 > FWX_CHUNK) return false;
    *idx = fwx_get16(m + 1); *data = m + 3; *n = (uint16_t)(len - 3);
    return true;
}
// STATUS: [op][state][total u16][have u16][n][n x (start u16, count u16)]
inline uint16_t fwx_build_status(const FwxStatus& s, uint8_t* out, uint16_t cap) {
    uint8_t n = s.n > FWX_MAX_RANGES ? FWX_MAX_RANGES : s.n;
    uint16_t len = (uint16_t)(7 + 4 * n);
    if (cap < len) return 0;
    out[0] = FWX_STATUS; out[1] = s.state; fwx_put16(out + 2, s.total); fwx_put16(out + 4, s.have); out[6] = n;
    for (uint8_t i = 0; i < n; i++) { fwx_put16(out + 7 + 4 * i, s.r[i].start); fwx_put16(out + 9 + 4 * i, s.r[i].count); }
    return len;
}
inline bool fwx_parse_status(const uint8_t* m, uint16_t len, FwxStatus* s) {
    if (len < 7 || m[0] != FWX_STATUS || m[6] > FWX_MAX_RANGES || len != (uint16_t)(7 + 4 * m[6])) return false;
    s->state = m[1]; s->total = fwx_get16(m + 2); s->have = fwx_get16(m + 4); s->n = m[6];
    for (uint8_t i = 0; i < s->n; i++) { s->r[i].start = fwx_get16(m + 7 + 4 * i); s->r[i].count = fwx_get16(m + 9 + 4 * i); }
    return true;
}

// Which chunks of one image have arrived.
class FwxRx {
public:
    void clear() { size_ = 0; total_ = 0; have_ = 0; memset(bits_, 0, sizeof(bits_)); }
    // Start an image of `size` bytes. False if it cannot fit.
    bool begin(uint32_t size) {
        clear();
        if (size == 0 || size > FWX_MAX_IMAGE) return false;
        size_ = size; total_ = (uint16_t)((size + FWX_CHUNK - 1) / FWX_CHUNK);
        return true;
    }
    uint32_t size()  const { return size_; }
    uint16_t total() const { return total_; }
    uint16_t have()  const { return have_; }
    bool complete()  const { return total_ != 0 && have_ == total_; }
    bool has(uint16_t idx) const { return idx < total_ && (bits_[idx >> 3] & (1u << (idx & 7))); }
    // Bytes chunk idx must carry: FWX_CHUNK, or the remainder for the last one.
    uint16_t chunk_len(uint16_t idx) const {
        if (idx >= total_) return 0;
        uint32_t off = (uint32_t)idx * FWX_CHUNK;
        return (uint16_t)((size_ - off) < FWX_CHUNK ? (size_ - off) : FWX_CHUNK);
    }
    // A DATA message arrived. True if it is a new chunk of the right length: write it,
    // then call mark(). A chunk is taken once; a repeat or a wrong length is ignored.
    bool wants(uint16_t idx, uint16_t n) const { return idx < total_ && !has(idx) && n == chunk_len(idx); }
    void mark(uint16_t idx) {
        if (idx < total_ && !has(idx)) { bits_[idx >> 3] |= (uint8_t)(1u << (idx & 7)); have_++; }
    }
    // The first missing ranges, in order. Returns how many were written.
    uint8_t missing(FwxRange* out, uint8_t cap) const {
        uint8_t n = 0; uint16_t i = 0;
        while (i < total_ && n < cap) {
            if (has(i)) { i++; continue; }
            uint16_t s = i; while (i < total_ && !has(i)) i++;
            out[n].start = s; out[n].count = (uint16_t)(i - s); n++;
        }
        return n;
    }
    void status(uint8_t state, FwxStatus* s) const {
        s->state = state; s->total = total_; s->have = have_; s->n = missing(s->r, FWX_MAX_RANGES);
    }
private:
    uint32_t size_ = 0;
    uint16_t total_ = 0, have_ = 0;
    uint8_t  bits_[FWX_MAX_CHUNKS / 8] = {};
};

}  // namespace mesh
