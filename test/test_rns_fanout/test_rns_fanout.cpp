// Host unit tests for the Reticulum fan-out queue (lib/mesh/rns_fanout).
//
//   pio test -e native

#include <unity.h>
#include <stdio.h>
#include <string.h>
#include "rns_fanout.h"

using namespace mesh;

static void key(uint8_t* k, uint8_t v) { memset(k, v, RNS_FANOUT_KEY); }

static RnsFanoutOffer put(RnsFanout& f, uint8_t id, uint8_t slot, uint32_t now, uint8_t fill = 0, bool own = false) {
    uint8_t pk[RNS_FANOUT_KEY], sk[RNS_FANOUT_KEY];
    key(pk, id); key(sk, slot);
    uint8_t body[4] = {id, fill, fill, fill};
    return f.offer(body, sizeof(body), pk, slot ? sk : nullptr, now, own);
}
static uint8_t head_id(RnsFanout& f) {
    const uint8_t* p; uint16_t l;
    TEST_ASSERT_TRUE(f.head(&p, &l));
    return p[0];
}

static void test_size() {
    printf("sizeof(RnsFanout)=%u\n", (unsigned)sizeof(RnsFanout));
    TEST_ASSERT_TRUE(sizeof(RnsFanout) < 1850);
}

static void test_starts_ready_full_credit() {
    RnsFanout f; f.init(0, 20, 500);
    TEST_ASSERT_FALSE(f.ready(0));              // empty queue
    TEST_ASSERT_EQUAL_INT32(500, f.credit_ms(0));
    put(f, 1, 0, 0);
    TEST_ASSERT_TRUE(f.ready(0));
}

static void test_sent_charges_and_boundary() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 0, 0); put(f, 2, 0, 0);
    f.sent(1000, 0);                            // credit -500
    TEST_ASSERT_EQUAL_INT32(-500, f.credit_ms(0));
    TEST_ASSERT_FALSE(f.ready(0));
    TEST_ASSERT_FALSE(f.ready(25000));          // exactly 0 credit: not above zero
    TEST_ASSERT_EQUAL_INT32(0, f.credit_ms(25000));
    TEST_ASSERT_TRUE(f.ready(25050));           // 25050*0.02 = 501 -> +1
}

static void test_credit_caps_at_burst() {
    RnsFanout f; f.init(0, 20, 500);
    TEST_ASSERT_EQUAL_INT32(500, f.credit_ms(1000000));
    put(f, 1, 0, 0);
    f.sent(100, 1000000);
    TEST_ASSERT_EQUAL_INT32(400, f.credit_ms(1000000));
    TEST_ASSERT_EQUAL_INT32(500, f.credit_ms(1000000 + 0xF0000000u));  // huge idle gap
}

static void test_submillisecond_remainder() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 0, 0);
    f.sent(500, 0);                             // credit 0
    for (uint32_t t = 1; t <= 1000; t++) f.credit_ms(t);   // 1 ms steps
    TEST_ASSERT_EQUAL_INT32(20, f.credit_ms(1000));
    for (uint32_t t = 1001; t <= 5000; t++) f.credit_ms(t);
    TEST_ASSERT_EQUAL_INT32(100, f.credit_ms(5000));
}

static void test_wrap() {
    uint32_t t0 = 0xFFFFFC00u;                  // 1024 ms before wrap
    RnsFanout f; f.init(t0, 20, 500);
    put(f, 1, 0, t0);
    f.sent(500, t0);                            // credit 0
    TEST_ASSERT_EQUAL_INT32(0, f.credit_ms(t0));
    // 5000 ms later -> now wrapped to small value
    uint32_t t1 = t0 + 5000u;
    TEST_ASSERT_TRUE(t1 < t0);
    TEST_ASSERT_EQUAL_INT32(100, f.credit_ms(t1));
}

static void test_duplicate_and_ttl() {
    RnsFanout f; f.init(0, 20, 500);
    TEST_ASSERT_EQUAL_INT(RNS_FO_QUEUED, put(f, 1, 0, 0));
    TEST_ASSERT_EQUAL_INT(RNS_FO_DUPLICATE, put(f, 1, 0, 1000));
    TEST_ASSERT_EQUAL_UINT8(1, f.queued());
    TEST_ASSERT_EQUAL_UINT32(1, f.dup_count());
    f.sent(0, 1000);                            // queue empty, still remembered
    TEST_ASSERT_EQUAL_INT(RNS_FO_DUPLICATE, put(f, 1, 0, RNS_FANOUT_SEEN_TTL_MS - 1));
    TEST_ASSERT_EQUAL_INT(RNS_FO_QUEUED, put(f, 1, 0, RNS_FANOUT_SEEN_TTL_MS));
}

static void test_seen_overwrites_oldest() {
    RnsFanout f; f.init(0, 20, 500);
    for (uint8_t i = 1; i <= RNS_FANOUT_SEEN + 1; i++) {
        put(f, i, 0, i);
        f.drop_head();
    }
    // key 1 was the oldest and was overwritten; key 2 still remembered
    TEST_ASSERT_EQUAL_INT(RNS_FO_QUEUED, put(f, 1, 0, 100));
    f.drop_head();
    TEST_ASSERT_EQUAL_INT(RNS_FO_DUPLICATE, put(f, 3, 0, 101));
}

static void test_replace_in_place() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 10, 0, 0xA1);
    put(f, 2, 11, 0, 0xA2);
    put(f, 3, 12, 0, 0xA3);
    TEST_ASSERT_EQUAL_INT(RNS_FO_REPLACED, put(f, 4, 10, 1, 0xB4));   // supersedes head
    TEST_ASSERT_EQUAL_UINT8(3, f.queued());
    TEST_ASSERT_EQUAL_UINT32(1, f.replaced_count());
    const uint8_t* p; uint16_t l;
    TEST_ASSERT_TRUE(f.head(&p, &l));
    TEST_ASSERT_EQUAL_UINT8(4, p[0]);
    TEST_ASSERT_EQUAL_UINT8(0xB4, p[1]);
    f.sent(0, 1); TEST_ASSERT_EQUAL_UINT8(2, head_id(f));
    f.sent(0, 1); TEST_ASSERT_EQUAL_UINT8(3, head_id(f));
    // replaced packet's key is seen too
    TEST_ASSERT_EQUAL_INT(RNS_FO_DUPLICATE, put(f, 4, 10, 2));
}

static void test_full_drops_oldest() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 0, 0); put(f, 2, 0, 0); put(f, 3, 0, 0);
    TEST_ASSERT_EQUAL_INT(RNS_FO_FULL, put(f, 4, 0, 0));
    TEST_ASSERT_EQUAL_UINT8(3, f.queued());
    TEST_ASSERT_EQUAL_UINT32(1, f.lost_count());
    TEST_ASSERT_EQUAL_UINT8(2, head_id(f)); f.sent(0, 0);
    TEST_ASSERT_EQUAL_UINT8(3, head_id(f)); f.sent(0, 0);
    TEST_ASSERT_EQUAL_UINT8(4, head_id(f));
    // the dropped packet was recorded as seen
    TEST_ASSERT_EQUAL_INT(RNS_FO_DUPLICATE, put(f, 1, 0, 1));
}

static void test_too_big() {
    RnsFanout f; f.init(0, 20, 500);
    static uint8_t big[RNS_FANOUT_PKT_MAX + 1];
    uint8_t pk[RNS_FANOUT_KEY]; key(pk, 9);
    TEST_ASSERT_EQUAL_INT(RNS_FO_TOO_BIG, f.offer(big, sizeof(big), pk, nullptr, 0));
    TEST_ASSERT_EQUAL_UINT8(0, f.queued());
    TEST_ASSERT_EQUAL_UINT32(1, f.lost_count());
    TEST_ASSERT_EQUAL_INT(RNS_FO_QUEUED, f.offer(big, RNS_FANOUT_PKT_MAX, pk, nullptr, 0));
}

static void test_fifo_and_counters() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 0, 0); put(f, 2, 0, 0); put(f, 3, 0, 0);
    TEST_ASSERT_EQUAL_UINT8(1, head_id(f)); f.sent(10, 0);
    TEST_ASSERT_EQUAL_UINT8(2, head_id(f)); f.sent(10, 0);
    TEST_ASSERT_EQUAL_UINT8(3, head_id(f)); f.sent(10, 0);
    const uint8_t* p; uint16_t l;
    TEST_ASSERT_FALSE(f.head(&p, &l));
    TEST_ASSERT_EQUAL_UINT32(3, f.sent_count());
}

static void test_drop_head_no_charge() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 0, 0); put(f, 2, 0, 0);
    f.drop_head();
    TEST_ASSERT_EQUAL_UINT8(1, f.queued());
    TEST_ASSERT_EQUAL_UINT8(2, head_id(f));
    TEST_ASSERT_EQUAL_INT32(500, f.credit_ms(0));
    TEST_ASSERT_EQUAL_UINT32(0, f.sent_count());
}

static void test_clear() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 0, 0); put(f, 2, 0, 0);
    f.sent(200, 0);
    f.clear();
    TEST_ASSERT_EQUAL_UINT8(0, f.queued());
    TEST_ASSERT_EQUAL_INT32(300, f.credit_ms(0));       // credit kept
    TEST_ASSERT_EQUAL_INT(RNS_FO_QUEUED, put(f, 1, 0, 1));  // seen list cleared
    TEST_ASSERT_EQUAL_INT(RNS_FO_QUEUED, put(f, 2, 0, 1));
}

static void test_debt_uncapped() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 0, 0);
    f.sent(100000, 0);
    TEST_ASSERT_EQUAL_INT32(-99500, f.credit_ms(0));
}

// --- the host's own announces ---

static void test_own_goes_ahead_and_is_not_pushed_out() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 0, 0); put(f, 2, 0, 0);                                  // two route requests
    TEST_ASSERT_EQUAL_INT(RNS_FO_QUEUED, put(f, 3, 30, 0, 0, true));
    TEST_ASSERT_EQUAL_UINT8(3, head_id(f));                            // announce first
    for (uint8_t i = 10; i < 20; i++) TEST_ASSERT_EQUAL_INT(RNS_FO_FULL, put(f, i, 0, 0));
    TEST_ASSERT_EQUAL_UINT8(3, head_id(f)); f.sent(0, 0);
    TEST_ASSERT_EQUAL_UINT8(18, head_id(f)); f.sent(0, 0);             // the newest two requests
    TEST_ASSERT_EQUAL_UINT8(19, head_id(f)); f.sent(0, 0);
    TEST_ASSERT_EQUAL_UINT8(0, f.queued());
}

static void test_own_keep_their_order_before_relayed() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 10, 0);                                                  // relayed announce
    put(f, 2, 20, 0, 0, true); put(f, 3, 30, 0, 0, true);
    TEST_ASSERT_EQUAL_INT(RNS_FO_REPLACED, put(f, 4, 10, 0));          // keys moved with the slots
    TEST_ASSERT_EQUAL_INT(RNS_FO_REPLACED, put(f, 5, 30, 0, 0, true));
    TEST_ASSERT_EQUAL_UINT8(2, head_id(f)); f.sent(0, 0);
    TEST_ASSERT_EQUAL_UINT8(5, head_id(f)); f.sent(0, 0);
    TEST_ASSERT_EQUAL_UINT8(4, head_id(f));
}

static void test_full_of_own() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 10, 0, 0, true); put(f, 2, 20, 0, 0, true); put(f, 3, 30, 0, 0, true);
    TEST_ASSERT_EQUAL_INT(RNS_FO_REFUSED, put(f, 4, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(1, f.lost_count());
    TEST_ASSERT_EQUAL_INT(RNS_FO_FULL, put(f, 5, 50, 0, 0, true));     // oldest own gives way
    TEST_ASSERT_EQUAL_UINT8(2, head_id(f)); f.sent(0, 0);
    TEST_ASSERT_EQUAL_INT(RNS_FO_QUEUED, put(f, 4, 0, 0));             // refused was not "seen"
}

static void test_packet_going_out_is_left_alone() {
    RnsFanout f; f.init(0, 20, 500);
    put(f, 1, 10, 0, 0, true);
    uint32_t s = f.head_serial();
    f.charge(10, 0);                                                   // first copy went out
    TEST_ASSERT_EQUAL_INT(RNS_FO_QUEUED, put(f, 2, 10, 0, 0, true));   // newer: waits, not swapped in
    TEST_ASSERT_EQUAL_INT(RNS_FO_REPLACED, put(f, 3, 10, 0, 0, true)); // replaces the waiting one
    TEST_ASSERT_EQUAL_UINT8(1, head_id(f));
    TEST_ASSERT_EQUAL_UINT8(2, f.queued());
    f.sent(10, 0);
    TEST_ASSERT_TRUE(s != f.head_serial());
    TEST_ASSERT_EQUAL_UINT8(3, head_id(f)); f.sent(0, 0);

    put(f, 4, 0, 0); s = f.head_serial(); f.charge(10, 0);             // a request going out
    put(f, 5, 10, 0, 0, true); put(f, 6, 0, 0); put(f, 7, 0, 0); put(f, 8, 20, 0, 0, true);
    TEST_ASSERT_EQUAL_UINT32(s, f.head_serial());                      // neither overtaken nor dropped
    TEST_ASSERT_EQUAL_UINT8(4, head_id(f)); f.sent(10, 0);
    TEST_ASSERT_EQUAL_UINT8(5, head_id(f)); f.sent(10, 0);
    TEST_ASSERT_EQUAL_UINT8(8, head_id(f));
}

static void test_start_credit() {
    RnsFanout f; f.init(0, 20, 5000, 20000);
    TEST_ASSERT_EQUAL_INT32(20000, f.credit_ms(60000));                // kept, not topped up
    put(f, 1, 10, 60000, 0, true);
    for (int i = 0; i < 7; i++) f.charge(1000, 60000);
    f.sent(1000, 60000);                                               // an announce to 8 nodes
    put(f, 2, 10, 60000, 0, true);
    TEST_ASSERT_TRUE(f.ready(60000));                                  // the next one can go at once
    f.sent(10000, 60000);                                              // credit 2000
    TEST_ASSERT_EQUAL_INT32(5000, f.credit_ms(60000 + 1000000));       // from then on the normal cap
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_size);
    RUN_TEST(test_starts_ready_full_credit);
    RUN_TEST(test_sent_charges_and_boundary);
    RUN_TEST(test_credit_caps_at_burst);
    RUN_TEST(test_submillisecond_remainder);
    RUN_TEST(test_wrap);
    RUN_TEST(test_duplicate_and_ttl);
    RUN_TEST(test_seen_overwrites_oldest);
    RUN_TEST(test_replace_in_place);
    RUN_TEST(test_full_drops_oldest);
    RUN_TEST(test_too_big);
    RUN_TEST(test_fifo_and_counters);
    RUN_TEST(test_drop_head_no_charge);
    RUN_TEST(test_clear);
    RUN_TEST(test_debt_uncapped);
    RUN_TEST(test_own_goes_ahead_and_is_not_pushed_out);
    RUN_TEST(test_own_keep_their_order_before_relayed);
    RUN_TEST(test_full_of_own);
    RUN_TEST(test_packet_going_out_is_left_alone);
    RUN_TEST(test_start_credit);
    return UNITY_END();
}
