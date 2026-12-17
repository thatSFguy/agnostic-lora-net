// Host tests for the announce replay store (lib/mesh/rns_replay).
#include <unity.h>
#include <string.h>
#include "rns_replay.h"

using namespace mesh;

static void dest_of(uint8_t n, uint8_t d[16]) { memset(d, n, 16); }
static uint8_t walk(const RnsReplay& r, uint32_t now, uint8_t first_bytes[RNS_REPLAY_SLOTS]) {
    uint8_t cur = 0, n = 0; const uint8_t* p; uint16_t len;
    while (r.next(&cur, &p, &len, now)) first_bytes[n++] = p[0];
    return n;
}

static void test_store_and_walk() {
    RnsReplay r; r.clear();
    uint8_t d[16], pkt[40];
    for (uint8_t i = 1; i <= 3; i++) { dest_of(i, d); memset(pkt, 0x10 + i, sizeof(pkt)); TEST_ASSERT_TRUE(r.store(d, pkt, sizeof(pkt), 1000)); }
    TEST_ASSERT_EQUAL_UINT8(3, r.count(1000));
    uint8_t fb[RNS_REPLAY_SLOTS];
    TEST_ASSERT_EQUAL_UINT8(3, walk(r, 1000, fb));
    TEST_ASSERT_EQUAL_HEX8(0x11, fb[0]); TEST_ASSERT_EQUAL_HEX8(0x13, fb[2]);
}

static void test_same_destination_replaces() {
    RnsReplay r; r.clear();
    uint8_t d[16], a[30], b[50];
    dest_of(7, d); memset(a, 0xA1, sizeof(a)); memset(b, 0xB2, sizeof(b));
    r.store(d, a, sizeof(a), 100);
    r.store(d, b, sizeof(b), 200);
    TEST_ASSERT_EQUAL_UINT8(1, r.count(200));
    uint8_t cur = 0; const uint8_t* p; uint16_t len;
    TEST_ASSERT_TRUE(r.next(&cur, &p, &len, 200));
    TEST_ASSERT_EQUAL_UINT16(50, len);
    TEST_ASSERT_EQUAL_HEX8(0xB2, p[0]);
    TEST_ASSERT_FALSE(r.next(&cur, &p, &len, 200));
}

static void test_signal_is_kept() {
    RnsReplay r; r.clear();
    uint8_t d[16], pkt[20] = {1}; RxSignal a, got;
    a.ok = true; a.rssi = -80.0f; a.snr = 5.5f;
    dest_of(1, d); r.store(d, pkt, sizeof(pkt), 0, a);
    uint8_t cur = 0; const uint8_t* p; uint16_t len;
    TEST_ASSERT_TRUE(r.next(&cur, &p, &len, 0, &got));
    TEST_ASSERT_TRUE(got.ok); TEST_ASSERT_EQUAL_FLOAT(-80.0f, got.rssi); TEST_ASSERT_EQUAL_FLOAT(5.5f, got.snr);
    r.store(d, pkt, sizeof(pkt), 1);                         // replaced by one without a signal
    cur = 0; TEST_ASSERT_TRUE(r.next(&cur, &p, &len, 1, &got)); TEST_ASSERT_FALSE(got.ok);
}

static void test_expiry() {
    RnsReplay r; r.clear();
    uint8_t d[16], pkt[20] = {1};
    dest_of(1, d); r.store(d, pkt, sizeof(pkt), 0);
    TEST_ASSERT_EQUAL_UINT8(1, r.count(RNS_REPLAY_TTL_MS - 1));
    TEST_ASSERT_EQUAL_UINT8(0, r.count(RNS_REPLAY_TTL_MS));
    uint8_t fb[RNS_REPLAY_SLOTS];
    TEST_ASSERT_EQUAL_UINT8(0, walk(r, RNS_REPLAY_TTL_MS, fb));
}

static void test_full_evicts_oldest() {
    RnsReplay r; r.clear();
    uint8_t d[16], pkt[20];
    for (uint8_t i = 0; i < RNS_REPLAY_SLOTS; i++) { dest_of(i + 1, d); memset(pkt, i + 1, sizeof(pkt)); r.store(d, pkt, sizeof(pkt), 1000 + i); }
    dest_of(99, d); memset(pkt, 99, sizeof(pkt)); r.store(d, pkt, sizeof(pkt), 5000);
    TEST_ASSERT_EQUAL_UINT8(RNS_REPLAY_SLOTS, r.count(5000));
    uint8_t fb[RNS_REPLAY_SLOTS]; uint8_t n = walk(r, 5000, fb);
    bool has1 = false, has99 = false, has2 = false;
    for (uint8_t i = 0; i < n; i++) { if (fb[i] == 1) has1 = true; if (fb[i] == 99) has99 = true; if (fb[i] == 2) has2 = true; }
    TEST_ASSERT_FALSE(has1);            // the oldest went
    TEST_ASSERT_TRUE(has99); TEST_ASSERT_TRUE(has2);
}

static void test_too_big_and_wrap() {
    RnsReplay r; r.clear();
    uint8_t d[16], big[RNS_REPLAY_PKT_MAX + 1] = {0}, pkt[10] = {5};
    dest_of(1, d);
    TEST_ASSERT_FALSE(r.store(d, big, sizeof(big), 0));
    TEST_ASSERT_FALSE(r.store(d, pkt, 0, 0));
    TEST_ASSERT_TRUE(r.store(d, big, RNS_REPLAY_PKT_MAX, 0));
    r.clear();
    r.store(d, pkt, sizeof(pkt), 0xFFFFFF00UL);          // stored just before the ms wrap
    TEST_ASSERT_EQUAL_UINT8(1, r.count(0x00000100UL));   // 512 ms later, after the wrap
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_store_and_walk);
    RUN_TEST(test_same_destination_replaces);
    RUN_TEST(test_signal_is_kept); RUN_TEST(test_expiry);
    RUN_TEST(test_full_evicts_oldest);
    RUN_TEST(test_too_big_and_wrap);
    return UNITY_END();
}
