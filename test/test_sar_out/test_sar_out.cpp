// Host unit tests for the multi-slot SAR sender (lib/mesh/sar_out).
//
//   pio test -e native

#include <unity.h>
#include "sar_out.h"

using namespace mesh;

static const uint32_t GRACE = 10000, DONE_GAP = 500, OTHER_GAP = 1000;

static const node_id_t A = nid_from_u32(0xA1);
static const node_id_t B = nid_from_u32(0xB2);
static const node_id_t C = nid_from_u32(0xC3);

static void blob(uint8_t* b, uint32_t n, uint8_t seed) {
    for (uint32_t i = 0; i < n; i++) b[i] = (uint8_t)(i * 31 + 7 + seed);
}

static SarOutOffer put(SarOut& o, const node_id_t& d, uint16_t len, uint16_t xid, uint8_t seed,
                       uint32_t now, uint8_t* slot = nullptr) {
    uint8_t b[SAR_OUT_MAX];
    blob(b, len, seed);
    return o.offer(d, b, len, xid, now, slot);
}

static SarOut* mk() {
    static SarOut o;
    o.init(GRACE, DONE_GAP, OTHER_GAP);
    return &o;
}

// peek + advance; returns false if nothing was sendable.
static bool step(SarOut& o, uint32_t now, SarOutPick* p = nullptr) {
    SarOutPick q;
    if (!o.peek(now, &q)) return false;
    o.advance(q, now);
    if (p) *p = q;
    return true;
}

// Send everything currently sendable at `now`.
static int drain(SarOut& o, uint32_t now) {
    int n = 0;
    while (step(o, now)) n++;
    return n;
}

static void test_offer_bounds() {
    SarOut& o = *mk();
    TEST_ASSERT_EQUAL(SAR_OUT_TOO_BIG, put(o, A, 0, 1, 0, 0));
    TEST_ASSERT_EQUAL(SAR_OUT_TOO_BIG, put(o, A, SAR_OUT_MAX + 1, 1, 0, 0));
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, put(o, A, SAR_OUT_MAX, 1, 0, 0));
    TEST_ASSERT_EQUAL_UINT8(1, o.used_count());
}

static void test_slot_fields() {
    SarOut& o = *mk();
    uint8_t b[400]; blob(b, 400, 3);
    uint8_t sl = 99;
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, o.offer(B, b, 400, 77, 5, &sl));
    const SarOutSlot* s = o.at(sl);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_EQUAL(SAR_OUT_WAITING, s->state);
    TEST_ASSERT_TRUE(s->dst == B);
    TEST_ASSERT_EQUAL_UINT16(400, s->len);
    TEST_ASSERT_EQUAL_UINT16(77, s->xfer_id);
    TEST_ASSERT_EQUAL_UINT32(sar_crc32(b, 400), s->crc);
    TEST_ASSERT_EQUAL_UINT8(3, s->count);
    TEST_ASSERT_EQUAL_UINT8(0, s->next_idx);
    TEST_ASSERT_EQUAL_UINT8(0, s->resend_mask);
    TEST_ASSERT_EQUAL_MEMORY(b, s->buf, 400);
    TEST_ASSERT_NULL(o.at(SAR_OUT_SLOTS));
}

static void test_single_pass() {
    SarOut& o = *mk();
    uint8_t sl;
    put(o, A, 400, 1, 0, 100, &sl);          // 3 fragments
    SarOutPick p;
    TEST_ASSERT_TRUE(o.peek(100, &p));
    TEST_ASSERT_EQUAL_UINT8(sl, p.slot);
    TEST_ASSERT_EQUAL_UINT16(0, p.idx);
    TEST_ASSERT_FALSE(p.resend);
    TEST_ASSERT_FALSE(p.last);
    // peek does not change state
    TEST_ASSERT_EQUAL(SAR_OUT_WAITING, o.at(sl)->state);
    for (uint16_t i = 0; i < 3; i++) {
        TEST_ASSERT_TRUE(step(*&o, 100 + i, &p));
        TEST_ASSERT_EQUAL_UINT16(i, p.idx);
        TEST_ASSERT_EQUAL(i == 2, p.last);
        TEST_ASSERT_EQUAL(i == 2 ? SAR_OUT_SENT : SAR_OUT_SENDING, o.at(sl)->state);
    }
    TEST_ASSERT_EQUAL_UINT32(102, o.at(sl)->sent_ms);
    TEST_ASSERT_FALSE(o.busy());
    TEST_ASSERT_FALSE(o.peek(5000, &p));
}

static void test_single_fragment_last() {
    SarOut& o = *mk();
    put(o, A, 100, 1, 0, 0);
    SarOutPick p;
    TEST_ASSERT_TRUE(step(o, 0, &p));
    TEST_ASSERT_TRUE(p.last);
    TEST_ASSERT_EQUAL(SAR_OUT_SENT, o.at(p.slot)->state);
}

static void test_other_dst_gap_no_done() {
    SarOut& o = *mk();
    put(o, A, 100, 1, 0, 0);
    put(o, B, 100, 2, 1, 0);
    TEST_ASSERT_TRUE(step(o, 0));            // A sent
    SarOutPick p;
    TEST_ASSERT_FALSE(o.peek(OTHER_GAP - 1, &p));
    TEST_ASSERT_TRUE(o.peek(OTHER_GAP, &p));
    TEST_ASSERT_TRUE(o.at(p.slot)->dst == B);   // starts without any DONE for A
}

static void test_same_dst_waits_done() {
    SarOut& o = *mk();
    put(o, A, 100, 1, 0, 0);
    put(o, A, 100, 2, 1, 0);
    TEST_ASSERT_TRUE(step(o, 0));
    SarOutPick p;
    TEST_ASSERT_FALSE(o.peek(OTHER_GAP + 5, &p));   // gap passed but A still outstanding
    TEST_ASSERT_TRUE(o.on_done(A, 1, 2000));
    o.tick(2000);
    TEST_ASSERT_FALSE(o.peek(2000, &p));            // DONE slot still holds the destination
    o.tick(2000 + DONE_GAP - 1);
    TEST_ASSERT_FALSE(o.peek(2000 + DONE_GAP - 1, &p));
    o.tick(2000 + DONE_GAP);
    TEST_ASSERT_TRUE(o.peek(2000 + DONE_GAP, &p));
    TEST_ASSERT_EQUAL_UINT16(0, p.idx);
    TEST_ASSERT_EQUAL_UINT16(2, o.at(p.slot)->xfer_id);
}

static void test_same_dst_waits_grace() {
    SarOut& o = *mk();
    put(o, A, 100, 1, 0, 0);
    put(o, A, 100, 2, 1, 0);
    TEST_ASSERT_TRUE(step(o, 0));
    SarOutPick p;
    o.tick(GRACE - 1);
    TEST_ASSERT_FALSE(o.peek(GRACE - 1, &p));
    o.tick(GRACE);
    TEST_ASSERT_TRUE(o.peek(GRACE, &p));
    TEST_ASSERT_EQUAL_UINT16(2, o.at(p.slot)->xfer_id);
}

static void test_younger_other_dst_starts() {
    SarOut& o = *mk();
    put(o, A, 100, 1, 0, 0);
    TEST_ASSERT_TRUE(step(o, 0));            // A in SENT
    put(o, A, 100, 2, 1, 0);                 // oldest WAITING, blocked by A's SENT
    put(o, B, 100, 3, 2, 0);                 // younger, different dst
    SarOutPick p;
    TEST_ASSERT_TRUE(o.peek(OTHER_GAP, &p));
    TEST_ASSERT_EQUAL_UINT16(3, o.at(p.slot)->xfer_id);
}

static void test_same_dst_order() {
    SarOut& o = *mk();
    put(o, A, 100, 1, 0, 0);
    put(o, A, 100, 2, 1, 0);
    put(o, A, 100, 3, 2, 0);
    uint16_t order[3]; int n = 0;
    uint32_t now = 0;
    for (int guard = 0; guard < 200 && n < 3; guard++, now += 100) {
        o.tick(now);
        SarOutPick p;
        if (o.peek(now, &p)) {
            order[n++] = o.at(p.slot)->xfer_id;
            o.advance(p, now);
            // ack it right away
            o.on_done(A, o.at(p.slot)->xfer_id, now);
        }
    }
    TEST_ASSERT_EQUAL(3, n);
    TEST_ASSERT_EQUAL_UINT16(1, order[0]);
    TEST_ASSERT_EQUAL_UINT16(2, order[1]);
    TEST_ASSERT_EQUAL_UINT16(3, order[2]);
}

static void test_nack_during_other_first_pass() {
    SarOut& o = *mk();
    uint8_t sa, sb;
    put(o, A, 512, 1, 0, 0, &sa);            // 4 fragments
    drain(o, 0);
    TEST_ASSERT_EQUAL(SAR_OUT_SENT, o.at(sa)->state);
    put(o, B, 400, 2, 1, 10, &sb);           // 3 fragments
    SarOutPick p;
    TEST_ASSERT_TRUE(step(o, OTHER_GAP, &p));   // B frag 0
    TEST_ASSERT_EQUAL_UINT8(sb, p.slot);
    uint16_t req[3] = {3, 1, 2};
    TEST_ASSERT_EQUAL_UINT8(3, o.on_nack(A, 1, req, 3, OTHER_GAP + 1));
    // B's first pass must finish first
    TEST_ASSERT_TRUE(step(o, OTHER_GAP + 2, &p));
    TEST_ASSERT_EQUAL_UINT8(sb, p.slot); TEST_ASSERT_EQUAL_UINT16(1, p.idx); TEST_ASSERT_FALSE(p.resend);
    TEST_ASSERT_TRUE(step(o, OTHER_GAP + 3, &p));
    TEST_ASSERT_EQUAL_UINT8(sb, p.slot); TEST_ASSERT_EQUAL_UINT16(2, p.idx); TEST_ASSERT_TRUE(p.last);
    // then A's resends, ascending
    uint16_t want[3] = {1, 2, 3};
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_TRUE(step(o, OTHER_GAP + 4 + i, &p));
        TEST_ASSERT_EQUAL_UINT8(sa, p.slot);
        TEST_ASSERT_EQUAL_UINT16(want[i], p.idx);
        TEST_ASSERT_TRUE(p.resend);
        TEST_ASSERT_EQUAL(i == 2, p.last);
    }
    TEST_ASSERT_FALSE(step(o, OTHER_GAP + 10, &p));
}

static void test_nack_refreshes_hold() {
    SarOut& o = *mk();
    uint8_t sa;
    put(o, A, 400, 1, 0, 0, &sa);
    drain(o, 0);
    TEST_ASSERT_EQUAL_UINT32(0, o.at(sa)->sent_ms);
    uint16_t req[1] = {1};
    o.on_nack(A, 1, req, 1, 8000);
    TEST_ASSERT_TRUE(o.busy());
    o.tick(GRACE + 100);                      // mask pending: not freed
    TEST_ASSERT_EQUAL(SAR_OUT_SENT, o.at(sa)->state);
    TEST_ASSERT_TRUE(step(o, 9000));
    TEST_ASSERT_EQUAL_UINT32(9000, o.at(sa)->sent_ms);
    o.tick(9000 + GRACE - 1);
    TEST_ASSERT_EQUAL(SAR_OUT_SENT, o.at(sa)->state);
    o.tick(9000 + GRACE);
    TEST_ASSERT_EQUAL(SAR_OUT_FREE, o.at(sa)->state);
}

static void test_nack_out_of_range() {
    SarOut& o = *mk();
    uint8_t sa;
    put(o, A, 400, 1, 0, 0, &sa);            // count 3
    drain(o, 0);
    uint16_t req[3] = {3, 200, 65535};
    TEST_ASSERT_EQUAL_UINT8(0, o.on_nack(A, 1, req, 3, 1));
    TEST_ASSERT_EQUAL_UINT8(0, o.at(sa)->resend_mask);
    uint16_t req2[2] = {2, 9};
    TEST_ASSERT_EQUAL_UINT8(1, o.on_nack(A, 1, req2, 2, 1));
    TEST_ASSERT_EQUAL_UINT8(4, o.at(sa)->resend_mask);
}

static void test_wrong_src_or_xfer() {
    SarOut& o = *mk();
    uint8_t sa;
    put(o, A, 400, 1, 0, 0, &sa);
    drain(o, 0);
    uint16_t req[1] = {0};
    TEST_ASSERT_EQUAL_UINT8(0, o.on_nack(B, 1, req, 1, 1));
    TEST_ASSERT_EQUAL_UINT8(0, o.on_nack(A, 2, req, 1, 1));
    TEST_ASSERT_FALSE(o.on_done(B, 1, 1));
    TEST_ASSERT_FALSE(o.on_done(A, 2, 1));
    TEST_ASSERT_EQUAL(SAR_OUT_SENT, o.at(sa)->state);
    TEST_ASSERT_EQUAL_UINT8(0, o.at(sa)->resend_mask);
}

static void test_done_clears_mask_and_state_rules() {
    SarOut& o = *mk();
    uint8_t sa, sb;
    put(o, A, 400, 1, 0, 0, &sa);
    put(o, B, 400, 2, 1, 0, &sb);
    SarOutPick p;
    TEST_ASSERT_TRUE(step(o, 0, &p));        // A frag 0: SENDING
    TEST_ASSERT_FALSE(o.on_done(A, 1, 1));   // not SENT yet
    TEST_ASSERT_EQUAL(SAR_OUT_SENDING, o.at(sa)->state);
    drain(o, 1);
    uint16_t req[2] = {0, 2};
    o.on_nack(A, 1, req, 2, 2);
    TEST_ASSERT_TRUE(o.busy());
    TEST_ASSERT_TRUE(o.on_done(A, 1, 3));
    TEST_ASSERT_EQUAL(SAR_OUT_DONE, o.at(sa)->state);
    TEST_ASSERT_EQUAL_UINT8(0, o.at(sa)->resend_mask);
    TEST_ASSERT_EQUAL_UINT32(3, o.at(sa)->sent_ms);
    TEST_ASSERT_FALSE(o.on_done(A, 1, 4));   // already DONE
    TEST_ASSERT_EQUAL_UINT8(0, o.on_nack(A, 1, req, 2, 4));   // DONE ignores NACK
    // WAITING ignores NACK
    TEST_ASSERT_EQUAL(SAR_OUT_WAITING, o.at(sb)->state);
    TEST_ASSERT_EQUAL_UINT8(0, o.on_nack(B, 2, req, 2, 4));
}

static void test_dup_rules() {
    SarOut& o = *mk();
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, put(o, A, 400, 1, 5, 0));
    TEST_ASSERT_EQUAL(SAR_OUT_DUP, put(o, A, 400, 2, 5, 0));       // WAITING dup
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, put(o, B, 400, 3, 5, 0));    // different dst
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, put(o, A, 400, 4, 6, 0));    // different bytes
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, put(o, A, 399, 5, 5, 0));    // different length
    SarOut& p = *mk();
    put(p, A, 400, 1, 5, 0);
    step(p, 0);
    TEST_ASSERT_EQUAL(SAR_OUT_DUP, put(p, A, 400, 2, 5, 1));       // SENDING dup
    drain(p, 1);
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, put(p, A, 400, 3, 5, 2));    // SENT, no resends: not dup
    SarOut& q = *mk();
    put(q, A, 400, 1, 5, 0);
    drain(q, 0);
    uint16_t req[1] = {1};
    q.on_nack(A, 1, req, 1, 1);
    TEST_ASSERT_EQUAL(SAR_OUT_DUP, put(q, A, 400, 2, 5, 2));       // SENT with resends: dup
    q.on_done(A, 1, 3);
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, put(q, A, 400, 3, 5, 4));    // DONE: not dup
}

static void test_eviction_order() {
    SarOut& o = *mk();
    uint8_t s[4];
    for (int i = 0; i < 4; i++) put(o, nid_from_u32(0x100 + i), 100, i, i, 0, &s[i]);
    // the rest of the slots hold packets that stay WAITING behind the four under test
    for (int i = 4; i < SAR_OUT_SLOTS; i++) put(o, nid_from_u32(0x100 + i % 4), 100, 100 + i, 100 + i, 0);
    TEST_ASSERT_EQUAL(SAR_OUT_FULL, put(o, A, 100, 9, 9, 0));      // all WAITING
    TEST_ASSERT_EQUAL_UINT32(0, o.evicted_count());
    // all four sent, spaced out
    uint32_t now = 0;
    for (int i = 0; i < 4; i++) { now = i * 2000; TEST_ASSERT_TRUE(step(o, now)); }
    // SENT, oldest is slot s[0]. Make s[2] and s[3] DONE; s[2] older.
    o.on_done(nid_from_u32(0x102), 2, 9000);
    o.on_done(nid_from_u32(0x103), 3, 9000);
    uint8_t ns;
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, put(o, A, 100, 20, 20, 9001, &ns));
    TEST_ASSERT_EQUAL_UINT8(s[2], ns);                             // oldest DONE first
    TEST_ASSERT_EQUAL_UINT32(1, o.evicted_count());
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, put(o, B, 100, 21, 21, 9001, &ns));
    TEST_ASSERT_EQUAL_UINT8(s[3], ns);
    TEST_ASSERT_EQUAL_UINT32(2, o.evicted_count());
    // remaining: s[0], s[1] SENT idle (oldest s[0]); two WAITING
    TEST_ASSERT_EQUAL(SAR_OUT_QUEUED, put(o, C, 100, 22, 22, 9002, &ns));
    TEST_ASSERT_EQUAL_UINT8(s[0], ns);
    TEST_ASSERT_EQUAL_UINT32(3, o.evicted_count());
    // s[1] resending, others WAITING -> FULL
    uint16_t req[1] = {0};
    o.on_nack(nid_from_u32(0x101), 1, req, 1, 9003);
    TEST_ASSERT_EQUAL(SAR_OUT_FULL, put(o, nid_from_u32(0x500), 100, 23, 23, 9003));
    TEST_ASSERT_EQUAL_UINT32(3, o.evicted_count());
}

static void test_counts() {
    SarOut& o = *mk();
    TEST_ASSERT_FALSE(o.busy());
    TEST_ASSERT_EQUAL_UINT8(0, o.used_count());
    put(o, A, 100, 1, 0, 0);
    put(o, B, 100, 2, 1, 0);
    TEST_ASSERT_TRUE(o.busy());
    TEST_ASSERT_EQUAL_UINT8(2, o.used_count());
    TEST_ASSERT_EQUAL_UINT8(2, o.waiting_count());
    step(o, 0);
    TEST_ASSERT_EQUAL_UINT8(1, o.waiting_count());
    TEST_ASSERT_TRUE(o.busy());
    step(o, OTHER_GAP);
    TEST_ASSERT_FALSE(o.busy());
    TEST_ASSERT_EQUAL_UINT8(2, o.used_count());
    TEST_ASSERT_EQUAL_UINT8(0, o.waiting_count());
    o.tick(OTHER_GAP + GRACE);
    TEST_ASSERT_EQUAL_UINT8(0, o.used_count());
}

static void test_time_wrap() {
    SarOut& o = *mk();
    uint32_t t0 = 0xFFFFFF00u;
    put(o, A, 100, 1, 0, t0);
    put(o, B, 100, 2, 1, t0);
    put(o, A, 100, 3, 2, t0);
    TEST_ASSERT_TRUE(step(o, t0));
    SarOutPick p;
    TEST_ASSERT_FALSE(o.peek(t0 + OTHER_GAP - 1, &p));   // wraps past zero
    TEST_ASSERT_TRUE(o.peek(t0 + OTHER_GAP, &p));
    TEST_ASSERT_EQUAL_UINT16(2, o.at(p.slot)->xfer_id);
    o.advance(p, t0 + OTHER_GAP);
    o.tick(t0 + GRACE - 1);                              // A (xfer 1) not yet expired
    TEST_ASSERT_EQUAL_UINT8(3, o.used_count());
    o.tick(t0 + GRACE);
    TEST_ASSERT_EQUAL_UINT8(2, o.used_count());
    TEST_ASSERT_TRUE(o.peek(t0 + GRACE, &p));            // A's next packet may start now
    TEST_ASSERT_EQUAL_UINT16(3, o.at(p.slot)->xfer_id);
}

static void test_clear_and_init() {
    SarOut& o = *mk();
    put(o, A, 100, 1, 0, 0);
    step(o, 0);
    o.clear();
    SarOutPick p;
    TEST_ASSERT_EQUAL_UINT8(0, o.used_count());
    TEST_ASSERT_FALSE(o.busy());
    TEST_ASSERT_FALSE(o.peek(0, &p));
    // pass-end memory cleared: a new packet may start immediately
    put(o, B, 100, 2, 0, 1);
    TEST_ASSERT_TRUE(o.peek(1, &p));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_offer_bounds);
    RUN_TEST(test_slot_fields);
    RUN_TEST(test_single_pass);
    RUN_TEST(test_single_fragment_last);
    RUN_TEST(test_other_dst_gap_no_done);
    RUN_TEST(test_same_dst_waits_done);
    RUN_TEST(test_same_dst_waits_grace);
    RUN_TEST(test_younger_other_dst_starts);
    RUN_TEST(test_same_dst_order);
    RUN_TEST(test_nack_during_other_first_pass);
    RUN_TEST(test_nack_refreshes_hold);
    RUN_TEST(test_nack_out_of_range);
    RUN_TEST(test_wrong_src_or_xfer);
    RUN_TEST(test_done_clears_mask_and_state_rules);
    RUN_TEST(test_dup_rules);
    RUN_TEST(test_eviction_order);
    RUN_TEST(test_counts);
    RUN_TEST(test_time_wrap);
    RUN_TEST(test_clear_and_init);
    return UNITY_END();
}
