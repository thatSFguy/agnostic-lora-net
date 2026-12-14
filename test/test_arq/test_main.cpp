// Host unit tests for the hop-by-hop link ARQ engine (lib/mesh/link_arq).
//
//   pio test -e native

#include <unity.h>
#include "link_arq.h"

using namespace mesh;

static const uint8_t FRAME[8] = {1, 2, 3, 4, 5, 6, 7, 8};

// Captures retransmit callbacks from tick().
struct Cap {
    int      resends  = 0;
    uint16_t last_len = 0;
};
static bool cap_fn(void* ctx, const uint8_t* /*frame*/, uint16_t len) {
    Cap* c = (Cap*)ctx;
    c->resends++;
    c->last_len = len;
    return true;
}
static bool busy_fn(void* ctx, const uint8_t*, uint16_t) { ((Cap*)ctx)->resends++; return false; }

// A retry the caller could not queue (the previous copy is still waiting) is not spent.
static void test_unqueued_retry_is_not_spent() {
    LinkArq arq; Cap cap;
    arq.track(9, nid_from_u32(2), FRAME, sizeof(FRAME), 0, 100, 2);
    for (uint32_t t = 100; t <= 1000; t += 100) TEST_ASSERT_EQUAL_UINT8(0, arq.tick(t, busy_fn, &cap));
    TEST_ASSERT_EQUAL_INT(10, cap.resends);
    TEST_ASSERT_EQUAL_UINT8(1, arq.pending_count());          // still alive after ten refusals
    TEST_ASSERT_EQUAL_UINT8(0, arq.retries_used(9));
    arq.tick(1100, cap_fn, &cap);
    TEST_ASSERT_EQUAL_UINT8(1, arq.retries_used(9));
    arq.tick(1200, cap_fn, &cap);
    TEST_ASSERT_EQUAL_UINT8(2, arq.retries_used(9));
    TEST_ASSERT_EQUAL_UINT8(1, arq.tick(1300, cap_fn, &cap)); // both retries used: given up
    TEST_ASSERT_EQUAL_UINT8(0, arq.retries_used(9));
}


// An ACK clears the pending frame; nothing is retransmitted afterwards.
static void test_ack_clears_pending() {
    LinkArq arq;
    Cap cap;
    uint8_t seq = arq.next_seq();
    TEST_ASSERT_TRUE(arq.track(seq, nid_from_u32(0xB), FRAME, sizeof(FRAME), 1000));
    TEST_ASSERT_EQUAL_UINT8(1, arq.pending_count());

    TEST_ASSERT_TRUE(arq.on_ack(seq));
    TEST_ASSERT_EQUAL_UINT8(0, arq.pending_count());
    TEST_ASSERT_EQUAL_UINT32(1, arq.acked_count());

    arq.tick(1000000, cap_fn, &cap);     // long after — nothing pending
    TEST_ASSERT_EQUAL_INT(0, cap.resends);
}

// A frame with no ACK is retransmitted once its timeout elapses, not before.
static void test_timeout_triggers_resend() {
    LinkArq arq;
    Cap cap;
    uint8_t seq = arq.next_seq();
    arq.track(seq, nid_from_u32(0xB), FRAME, sizeof(FRAME), 1000, /*timeout*/500, /*retries*/3);

    arq.tick(1499, cap_fn, &cap);        // not due yet
    TEST_ASSERT_EQUAL_INT(0, cap.resends);

    arq.tick(1500, cap_fn, &cap);        // due
    TEST_ASSERT_EQUAL_INT(1, cap.resends);
    TEST_ASSERT_EQUAL_UINT16(sizeof(FRAME), cap.last_len);
    TEST_ASSERT_EQUAL_UINT8(1, arq.pending_count());   // still waiting
}

// After exhausting retries the frame is given up (dropped), not resent forever.
static void test_retries_exhaust_then_drop() {
    LinkArq arq;
    Cap cap;
    uint8_t seq = arq.next_seq();
    arq.track(seq, nid_from_u32(0xB), FRAME, sizeof(FRAME), 0, /*timeout*/100, /*retries*/2);

    TEST_ASSERT_EQUAL_UINT8(0, arq.tick(100, cap_fn, &cap));  // resend 1
    TEST_ASSERT_EQUAL_UINT8(0, arq.tick(200, cap_fn, &cap));  // resend 2
    TEST_ASSERT_EQUAL_UINT8(1, arq.tick(300, cap_fn, &cap));  // give up -> 1 dropped

    TEST_ASSERT_EQUAL_INT(2, cap.resends);
    TEST_ASSERT_EQUAL_UINT8(0, arq.pending_count());
    TEST_ASSERT_EQUAL_UINT32(1, arq.dropped_count());
}

// An ACK for an unknown sequence does nothing and leaves real pending intact.
static void test_unmatched_ack_ignored() {
    LinkArq arq;
    uint8_t seq = arq.next_seq();
    arq.track(seq, nid_from_u32(0xB), FRAME, sizeof(FRAME), 1000);

    TEST_ASSERT_FALSE(arq.on_ack((uint8_t)(seq + 7)));
    TEST_ASSERT_EQUAL_UINT8(1, arq.pending_count());
    TEST_ASSERT_EQUAL_UINT32(0, arq.acked_count());
}

// The pending table has a fixed capacity; overflow is refused (frame still sent).
static void test_pending_table_full() {
    LinkArq arq;
    for (uint8_t i = 0; i < ARQ_MAX_PENDING; i++) {
        TEST_ASSERT_TRUE(arq.track(arq.next_seq(), nid_from_u32(0xB), FRAME, sizeof(FRAME), 1000));
    }
    TEST_ASSERT_FALSE(arq.track(arq.next_seq(), nid_from_u32(0xB), FRAME, sizeof(FRAME), 1000));
    TEST_ASSERT_EQUAL_UINT8(ARQ_MAX_PENDING, arq.pending_count());
}

// A late ACK still stops further retransmission.
static void test_ack_stops_resend() {
    LinkArq arq;
    Cap cap;
    uint8_t seq = arq.next_seq();
    arq.track(seq, nid_from_u32(0xB), FRAME, sizeof(FRAME), 0, /*timeout*/100, /*retries*/3);

    arq.tick(100, cap_fn, &cap);         // one resend
    TEST_ASSERT_EQUAL_INT(1, cap.resends);
    TEST_ASSERT_TRUE(arq.on_ack(seq));   // ACK arrives
    arq.tick(1000, cap_fn, &cap);        // no more resends
    TEST_ASSERT_EQUAL_INT(1, cap.resends);
}

// on_sent() restarts the wait from the moment the frame actually left the queue.
static void test_on_sent_restarts_wait() {
    LinkArq arq;
    Cap cap;
    uint8_t seq = arq.next_seq();
    arq.track(seq, nid_from_u32(0xB), FRAME, sizeof(FRAME), 0, /*timeout*/1000, /*retries*/3);
    TEST_ASSERT_TRUE(arq.on_sent(seq, 800, /*timeout*/300));   // sat queued for 800 ms
    arq.tick(1000, cap_fn, &cap);        // the queued-time deadline no longer applies
    TEST_ASSERT_EQUAL_INT(0, cap.resends);
    arq.tick(1100, cap_fn, &cap);        // 800 + 300
    TEST_ASSERT_EQUAL_INT(1, cap.resends);
    arq.tick(1399, cap_fn, &cap);        // retransmit waits use the new timeout
    TEST_ASSERT_EQUAL_INT(1, cap.resends);
    arq.tick(1400, cap_fn, &cap);
    TEST_ASSERT_EQUAL_INT(2, cap.resends);
    TEST_ASSERT_FALSE(arq.on_sent((uint8_t)(seq + 9), 0, 100));
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_ack_clears_pending);
    RUN_TEST(test_on_sent_restarts_wait);
    RUN_TEST(test_unqueued_retry_is_not_spent);
    RUN_TEST(test_timeout_triggers_resend);
    RUN_TEST(test_retries_exhaust_then_drop);
    RUN_TEST(test_unmatched_ack_ignored);
    RUN_TEST(test_pending_table_full);
    RUN_TEST(test_ack_stops_resend);
    return UNITY_END();
}
