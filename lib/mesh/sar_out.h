// sar_out.h — sending side of SAR for app packets: several outbound transfers at once.
//
// A packet to one peer should not wait behind a transfer to another, and a sent packet's
// bytes must stay around until the receiver confirms it (DONE) or a grace period passes,
// so a NACK for an earlier packet can still be answered after a later one has started.
// This pool holds those packets and only decides WHAT to send next; the caller does the
// radio pacing and builds each fragment with
//     sar_build_fragment(slot->buf, slot->len, slot->xfer_id, slot->crc, idx, ...)
//
// Rules in short:
//   * one transfer per destination at a time (until it is DONE and its gap passed, or its
//     grace expired), so packets to one peer are never reordered;
//   * a first pass in progress is never interleaved with anything else;
//   * requested resends go before any new transfer starts;
//   * a new transfer waits other_gap_ms after the last pass/resend round ended, leaving
//     the channel quiet for ACK/NACK traffic.
//
// Pure/portable: no Arduino, no heap. Time is a caller-supplied uint32_t millisecond
// counter; all comparisons use wrap-safe unsigned subtraction.
#pragma once

#include <stdint.h>
#include "mesh_types.h"
#include "sar.h"

namespace mesh {

constexpr uint8_t  SAR_OUT_SLOTS = 10;                       // a full Reticulum resource window (10 on a slow link)
constexpr uint16_t SAR_OUT_MAX   = 512;                      // largest packet held (Reticulum sends at most 500)
constexpr uint8_t  SAR_OUT_FRAGS = (SAR_OUT_MAX + SAR_CHUNK - 1) / SAR_CHUNK;   // 4

enum SarOutState : uint8_t {
    SAR_OUT_FREE = 0,
    SAR_OUT_WAITING,    // queued, no fragment sent yet
    SAR_OUT_SENDING,    // first pass in progress
    SAR_OUT_SENT,       // first pass done; held for NACKs until DONE or grace
    SAR_OUT_DONE,       // receiver confirmed; held only for done_gap_ms
};

enum SarOutOffer : uint8_t {
    SAR_OUT_QUEUED = 0,
    SAR_OUT_DUP,        // an identical packet to that peer is still undelivered
    SAR_OUT_FULL,       // no slot free and none can be evicted
    SAR_OUT_TOO_BIG,    // len == 0 or > SAR_OUT_MAX
};

struct SarOutSlot {             // plain data; read-only for the firmware
    SarOutState state = SAR_OUT_FREE;
    node_id_t   dst = {};
    uint16_t    len = 0;
    uint16_t    xfer_id = 0;
    uint32_t    crc = 0;
    uint8_t     count = 0;          // fragments
    uint8_t     next_idx = 0;       // first-pass progress
    uint8_t     resend_mask = 0;    // bit i = fragment i requested again
    uint32_t    seq = 0;            // arrival order
    uint32_t    sent_ms = 0;        // when the last pass ended / DONE arrived
    uint8_t     buf[SAR_OUT_MAX];
};

struct SarOutPick {
    uint8_t  slot;
    uint16_t idx;
    bool     resend;
    bool     last;      // final fragment of this pass / resend
};

class SarOut {
public:
    // Also clears.
    void init(uint32_t grace_ms, uint32_t done_gap_ms, uint32_t other_gap_ms);
    void clear();
    // The gap before a new transfer starts depends on the PHY, which can change at runtime.
    void set_other_gap(uint32_t ms) { other_gap_ms_ = ms; }

    // Queue a packet (bytes are copied). *slot_out (if not null) = slot index on QUEUED.
    SarOutOffer offer(const node_id_t& dst, const uint8_t* payload, uint16_t len,
                      uint16_t xfer_id, uint32_t now, uint8_t* slot_out = nullptr);

    // What to send next. Does not change state.
    bool peek(uint32_t now, SarOutPick* out) const;
    // The caller sent (or deliberately dropped) that fragment.
    void advance(const SarOutPick& p, uint32_t now);

    // Receiver confirmed the packet. True if a SENT slot matched.
    bool on_done(const node_id_t& src, uint16_t xfer_id, uint32_t now);
    // Receiver asks for fragments again. Returns how many requested indices were valid.
    uint8_t on_nack(const node_id_t& src, uint16_t xfer_id, const uint16_t* idx, uint16_t n,
                    uint32_t now);

    void tick(uint32_t now);

    const SarOutSlot* at(uint8_t i) const { return i < SAR_OUT_SLOTS ? &slots_[i] : nullptr; }
    bool     busy() const;          // WAITING, SENDING, or SENT with resends pending
    uint8_t  used_count() const;    // slots not FREE
    uint8_t  waiting_count() const;
    uint32_t evicted_count() const { return evicted_; }

private:
    int find(const node_id_t& peer, uint16_t xfer_id) const;
    static bool resending(const SarOutSlot& s) { return s.state == SAR_OUT_SENT && s.resend_mask != 0; }

    SarOutSlot slots_[SAR_OUT_SLOTS];
    uint32_t grace_ms_ = 0, done_gap_ms_ = 0, other_gap_ms_ = 0;
    uint32_t seq_ = 0;
    uint32_t pass_end_ms_ = 0;
    bool     have_pass_ = false;
    uint32_t evicted_ = 0;
};

} // namespace mesh
