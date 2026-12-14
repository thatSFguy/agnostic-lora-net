// Host unit tests for the Reticulum fan-out queue (lib/mesh/rns_fanout).
//
//   pio test -e native

#include <unity.h>
#include <stdio.h>
#include <string.h>
#include "rns_fanout.h"

using namespace mesh;

static void key(uint8_t* k, uint8_t v) { memset(k, v, RNS_FANOUT_KEY); }

static RnsFanoutOffer put(RnsFanout& f, uint8_t id, uint8_t slot, uint32_t now, uint8_t fill = 0) {
    uint8_t pk[RNS_FANOUT_KEY], sk[RNS_FANOUT_KEY];
    key(pk, id); key(sk, slot);
    uint8_t body[4] = {id, fill, fill, fill};
    return f.offer(body, sizeof(body), pk, slot ? sk : nullptr, now);
}
static uint8_t head_id(RnsFanout& f) {
    const uint8_t* p; uint16_t l;
    TEST_ASSERT_TRUE(f.head(&p, &l));
    return p[0];
}

static void test_size() {
    printf("sizeof(RnsFanout)=%u\n", (unsigned)sizeof(RnsFanout));
    TEST_ASSERT_TRUE(sizeof(RnsFanout) < 1100);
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
    return UNITY_END();
}
