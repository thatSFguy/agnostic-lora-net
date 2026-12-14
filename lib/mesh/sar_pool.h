// sar_pool.h — a small pool of SAR reassembly slots for app-packet-sized transfers.
//
// SarReassembler (sar.h) holds ONE transfer and restarts whenever the transfer id
// changes, so fragments from two senders arriving interleaved destroy each other,
// and two senders that happen to use the same transfer id corrupt each other. This
// pool keys each in-flight transfer by (sender node id, transfer id) and gives it
// its own small buffer, so several short transfers can be reassembled at once.
//
// Slots are sized for app packets (<= SAR_POOL_MAX bytes, <= SAR_POOL_FRAGS
// fragments), not for 8 kB files. Finished transfers stay in their slot until the
// slot is needed, so a late duplicate fragment is recognised as a duplicate (add()
// returns SAR_POOL_DUP and leaves the caller's bookkeeping alone) instead of being
// reassembled a second time.
//
// Pure/portable: no Arduino, no heap. Time is a caller-supplied uint32_t
// millisecond counter; all comparisons use wrap-safe unsigned subtraction.
#pragma once

#include <stdint.h>
#include "mesh_types.h"
#include "sar.h"

namespace mesh {

constexpr uint8_t  SAR_POOL_SLOTS = 3;
constexpr uint16_t SAR_POOL_MAX   = 512;                      // largest transfer a slot holds
constexpr uint8_t  SAR_POOL_FRAGS = (SAR_POOL_MAX + SAR_CHUNK - 1) / SAR_CHUNK;   // 4

// Total length a fragment declares, or 0 if `payload` is not a well-formed fragment header.
uint32_t sar_fragment_total_len(const uint8_t* payload, uint16_t len);

struct SarPoolSlot {            // plain data; the firmware reads and updates the bookkeeping fields
    bool      used = false;
    node_id_t src = {};
    uint16_t  xfer_id = 0;
    uint16_t  frag_count = 0;
    uint32_t  total_len = 0;
    uint32_t  total_crc = 0;
    uint8_t   got_mask = 0;     // bit i = fragment i present
    uint8_t   got_count = 0;
    uint32_t  last_ms = 0;      // when a fragment last arrived (set by add())
    // bookkeeping owned by the caller, reset to these defaults when a slot starts a new transfer:
    bool      delivered = false;    // caller handed the packet up
    bool      done_sent = false;
    bool      fast_nacked = false;
    uint8_t   nack_rounds = 0;
    uint32_t  nack_at_ms = 0;       // caller's NACK timer base
    uint32_t  nack_jit = 0;
    uint8_t   buf[SAR_POOL_MAX];

    bool complete() const;              // all fragments present
    bool verify() const;                // complete AND crc32 of buf matches
    uint16_t missing(uint16_t* out, uint16_t cap) const;   // indices still missing
};

enum SarPoolAdd : uint8_t {
    SAR_POOL_REJECT = 0,    // not a fragment, malformed, contradicts the slot's header, or total_len > SAR_POOL_MAX
    SAR_POOL_NEW,           // first fragment of a transfer: a slot was claimed
    SAR_POOL_MORE,          // fragment accepted into an existing transfer (new data)
    SAR_POOL_DUP,           // fragment already held (nothing changed except last_ms)
};

class SarPool {
public:
    // Feed one fragment from `src`. On anything but REJECT, *slot (if not null) is set to the slot.
    SarPoolAdd add(node_id_t src, const uint8_t* payload, uint16_t len, uint32_t now_ms, SarPoolSlot** slot);

    SarPoolSlot*       at(uint8_t i)       { return i < SAR_POOL_SLOTS ? &slots_[i] : nullptr; }
    const SarPoolSlot* at(uint8_t i) const { return i < SAR_POOL_SLOTS ? &slots_[i] : nullptr; }
    SarPoolSlot* find(node_id_t src, uint16_t xfer_id);
    void release(SarPoolSlot* s);       // free one slot
    void clear();
    uint8_t  active_count() const;      // used slots that are not complete
    uint32_t evicted_count() const;     // incomplete transfers thrown away to make room
private:
    SarPoolSlot slots_[SAR_POOL_SLOTS];
    uint32_t evicted_ = 0;
};

} // namespace mesh
