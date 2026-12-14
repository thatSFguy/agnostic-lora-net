// Host unit tests for the multi-slot SAR reassembly pool (lib/mesh/sar_pool).
//
//   pio test -e native

#include <unity.h>
#include "sar_pool.h"

using namespace mesh;

static void make_blob(uint8_t* b, uint32_t n, uint8_t seed) {
    for (uint32_t i = 0; i < n; i++) b[i] = (uint8_t)(i * 31 + 7 + seed);
}

struct Xfer {
    uint8_t  blob[SAR_POOL_MAX];
    uint32_t len;
    uint16_t id;
    uint32_t crc;
    uint16_t count;
};

static void mk(Xfer& x, uint32_t len, uint16_t id, uint8_t seed) {
    x.len = len; x.id = id;
    make_blob(x.blob, len, seed);
    x.crc = sar_crc32(x.blob, len);
    x.count = sar_frag_count(len);
}

static SarPoolAdd feed(SarPool& p, node_id_t src, const Xfer& x, uint16_t idx, uint32_t now,
                       SarPoolSlot** s = nullptr) {
    uint8_t f[SAR_HDR_BYTES + SAR_CHUNK];
    uint16_t n = sar_build_fragment(x.blob, x.len, x.id, x.crc, idx, f, sizeof(f));
    TEST_ASSERT_TRUE(n > 0);
    return p.add(src, f, n, now, s);
}

static const node_id_t A = nid_from_u32(0xA1);
static const node_id_t B = nid_from_u32(0xB2);

static void test_in_order_and_reverse() {
    SarPool p; Xfer x; mk(x, 400, 5, 0);
    SarPoolSlot* s = nullptr;
    TEST_ASSERT_EQUAL(SAR_POOL_NEW, feed(p, A, x, 0, 10, &s));
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_FALSE(s->complete());
    TEST_ASSERT_EQUAL(SAR_POOL_MORE, feed(p, A, x, 1, 11));
    TEST_ASSERT_EQUAL(SAR_POOL_MORE, feed(p, A, x, 2, 12));
    TEST_ASSERT_TRUE(s->verify());
    TEST_ASSERT_EQUAL_MEMORY(x.blob, s->buf, 400);

    SarPool q;
    TEST_ASSERT_EQUAL(SAR_POOL_NEW, feed(q, A, x, 2, 10, &s));
    feed(q, A, x, 1, 11); feed(q, A, x, 0, 12);
    TEST_ASSERT_TRUE(s->verify());
    TEST_ASSERT_EQUAL_MEMORY(x.blob, s->buf, 400);
}

static void test_two_senders_interleaved() {
    SarPool p; Xfer x, y; mk(x, 400, 1, 0); mk(y, 300, 2, 9);
    for (uint16_t i = 0; i < 3; i++) {
        feed(p, A, x, i, 100 + i);
        if (i < y.count) feed(p, B, y, i, 100 + i);
    }
    SarPoolSlot* sa = p.find(A, 1); SarPoolSlot* sb = p.find(B, 2);
    TEST_ASSERT_NOT_NULL(sa); TEST_ASSERT_NOT_NULL(sb);
    TEST_ASSERT_TRUE(sa->verify()); TEST_ASSERT_TRUE(sb->verify());
    TEST_ASSERT_EQUAL_MEMORY(x.blob, sa->buf, 400);
    TEST_ASSERT_EQUAL_MEMORY(y.blob, sb->buf, 300);
}

static void test_same_xfer_id_two_senders() {
    SarPool p; Xfer x, y; mk(x, 400, 7, 0); mk(y, 400, 7, 50);
    for (uint16_t i = 0; i < 3; i++) { feed(p, A, x, i, 5); feed(p, B, y, i, 5); }
    SarPoolSlot* sa = p.find(A, 7); SarPoolSlot* sb = p.find(B, 7);
    TEST_ASSERT_TRUE(sa != sb);
    TEST_ASSERT_TRUE(sa->verify()); TEST_ASSERT_TRUE(sb->verify());
    TEST_ASSERT_EQUAL_MEMORY(x.blob, sa->buf, 400);
    TEST_ASSERT_EQUAL_MEMORY(y.blob, sb->buf, 400);
}

static void test_dup_keeps_bookkeeping() {
    SarPool p; Xfer x; mk(x, 400, 5, 0);
    SarPoolSlot* s = nullptr;
    feed(p, A, x, 0, 10, &s);
    s->delivered = true; s->nack_rounds = 3;
    TEST_ASSERT_EQUAL(SAR_POOL_DUP, feed(p, A, x, 0, 50, &s));
    TEST_ASSERT_TRUE(s->delivered);
    TEST_ASSERT_EQUAL_UINT8(3, s->nack_rounds);
    TEST_ASSERT_EQUAL_UINT32(50, s->last_ms);
    TEST_ASSERT_EQUAL_UINT8(1, s->got_count);
}

static void test_dup_after_completion() {
    SarPool p; Xfer x; mk(x, 400, 5, 0);
    SarPoolSlot* s = nullptr;
    for (uint16_t i = 0; i < 3; i++) feed(p, A, x, i, 10, &s);
    TEST_ASSERT_TRUE(s->verify());
    s->delivered = true;
    TEST_ASSERT_EQUAL(SAR_POOL_DUP, feed(p, A, x, 1, 20, &s));
    TEST_ASSERT_TRUE(s->delivered);
    TEST_ASSERT_TRUE(s->complete());
}

static void test_new_xfer_new_slot() {
    SarPool p; Xfer x, y; mk(x, 400, 1, 0); mk(y, 400, 2, 3);
    feed(p, A, x, 0, 1); 
    TEST_ASSERT_EQUAL(SAR_POOL_NEW, feed(p, A, y, 0, 2));
    TEST_ASSERT_EQUAL_UINT8(2, p.active_count());
    TEST_ASSERT_TRUE(p.find(A, 1) != p.find(A, 2));
}

static void test_evict_oldest_complete() {
    SarPool p; Xfer x[4];
    for (int i = 0; i < 4; i++) mk(x[i], 100, (uint16_t)(i + 1), (uint8_t)i);
    feed(p, A, x[0], 0, 300);      // all three complete; xfer 2 is the oldest
    feed(p, A, x[1], 0, 100);
    Xfer z; mk(z, 100, 9, 4); feed(p, A, z, 0, 200);
    TEST_ASSERT_EQUAL_UINT8(0, p.active_count());
    TEST_ASSERT_EQUAL(SAR_POOL_NEW, feed(p, A, x[3], 0, 400));
    TEST_ASSERT_NULL(p.find(A, 2));
    TEST_ASSERT_NOT_NULL(p.find(A, 1));
    TEST_ASSERT_NOT_NULL(p.find(A, 9));
    TEST_ASSERT_EQUAL_UINT32(0, p.evicted_count());
}

static void test_evict_prefers_complete_over_incomplete() {
    SarPool p; Xfer a, b, c, d; mk(a, 100, 1, 0); mk(b, 400, 2, 0); mk(c, 400, 3, 0); mk(d, 100, 4, 0);
    feed(p, A, a, 0, 500);          // complete, but newest
    feed(p, A, b, 0, 100);          // incomplete, older
    feed(p, A, c, 0, 200);
    feed(p, A, d, 0, 600);
    TEST_ASSERT_NULL(p.find(A, 1));
    TEST_ASSERT_EQUAL_UINT32(0, p.evicted_count());
}

static void test_evict_stalest_incomplete() {
    SarPool p; Xfer x[4];
    for (int i = 0; i < 4; i++) mk(x[i], 400, (uint16_t)(i + 1), (uint8_t)i);
    feed(p, A, x[0], 0, 200); feed(p, A, x[1], 0, 100); feed(p, A, x[2], 0, 300);
    TEST_ASSERT_EQUAL_UINT8(3, p.active_count());
    TEST_ASSERT_EQUAL(SAR_POOL_NEW, feed(p, A, x[3], 0, 400));
    TEST_ASSERT_NULL(p.find(A, 2));
    TEST_ASSERT_EQUAL_UINT32(1, p.evicted_count());
}

static void test_size_limits() {
    SarPool p; Xfer big, ok;
    mk(big, 512, 1, 0);
    uint8_t f[SAR_HDR_BYTES + SAR_CHUNK];
    // 513: build by hand with a 513-byte header (sar_build_fragment has no limit).
    static uint8_t blob513[513]; make_blob(blob513, 513, 0);
    uint32_t crc = sar_crc32(blob513, 513);
    for (uint16_t i = 0; i < sar_frag_count(513); i++) {
        uint16_t n = sar_build_fragment(blob513, 513, 1, crc, i, f, sizeof(f));
        TEST_ASSERT_EQUAL(SAR_POOL_REJECT, p.add(A, f, n, 0, nullptr));
    }
    TEST_ASSERT_EQUAL_UINT8(0, p.active_count());
    mk(ok, 512, 2, 0);
    SarPoolSlot* s = nullptr;
    for (uint16_t i = 0; i < 4; i++) feed(p, A, ok, i, 0, &s);
    TEST_ASSERT_TRUE(s->verify());
    TEST_ASSERT_EQUAL_MEMORY(ok.blob, s->buf, 512);
}

static void test_malformed() {
    SarPool p; Xfer x; mk(x, 400, 5, 0);
    uint8_t f[SAR_HDR_BYTES + SAR_CHUNK];
    uint16_t n = sar_build_fragment(x.blob, x.len, x.id, x.crc, 0, f, sizeof(f));
    uint8_t g[sizeof(f)];

    memcpy(g, f, n); g[0] = 'X';
    TEST_ASSERT_EQUAL(SAR_POOL_REJECT, p.add(A, g, n, 0, nullptr));
    memcpy(g, f, n); g[6] = 3; g[7] = 0;                 // idx 3 >= count 3
    TEST_ASSERT_EQUAL(SAR_POOL_REJECT, p.add(A, g, n, 0, nullptr));
    TEST_ASSERT_EQUAL(SAR_POOL_REJECT, p.add(A, f, n - 1, 0, nullptr));
    memcpy(g, f, n); g[8] = 4;                           // count 4 != frag_count(400)
    TEST_ASSERT_EQUAL(SAR_POOL_REJECT, p.add(A, g, n, 0, nullptr));
    memcpy(g, f, n); g[8] = 0; g[9] = 0;                 // count 0
    TEST_ASSERT_EQUAL(SAR_POOL_REJECT, p.add(A, g, n, 0, nullptr));
    memcpy(g, f, n); g[10] = g[11] = g[12] = g[13] = 0;  // total_len 0
    TEST_ASSERT_EQUAL(SAR_POOL_REJECT, p.add(A, g, n, 0, nullptr));
    TEST_ASSERT_EQUAL(SAR_POOL_REJECT, p.add(A, f, 5, 0, nullptr));
    TEST_ASSERT_EQUAL_UINT8(0, p.active_count());

    // Contradicting crc for a known transfer.
    TEST_ASSERT_EQUAL(SAR_POOL_NEW, p.add(A, f, n, 0, nullptr));
    uint16_t n1 = sar_build_fragment(x.blob, x.len, x.id, x.crc ^ 1, 1, g, sizeof(g));
    TEST_ASSERT_EQUAL(SAR_POOL_REJECT, p.add(A, g, n1, 1, nullptr));
    SarPoolSlot* s = p.find(A, 5);
    TEST_ASSERT_EQUAL_UINT8(1, s->got_count);
    TEST_ASSERT_EQUAL_UINT32(0, s->last_ms);
}

static void test_corruption_caught() {
    SarPool p; Xfer x; mk(x, 400, 5, 0);
    SarPoolSlot* s = nullptr;
    x.blob[200] ^= 0xFF;            // flip after the crc was computed
    uint32_t good = sar_crc32(x.blob, 400) ; (void)good;
    Xfer y = x; y.blob[200] ^= 0xFF; // y has the original data and original crc
    // send fragments 0,2 from y's original data, fragment 1 from corrupted x (same header)
    feed(p, A, y, 0, 1, &s); feed(p, A, x, 1, 1); feed(p, A, y, 2, 1);
    TEST_ASSERT_TRUE(s->complete());
    TEST_ASSERT_FALSE(s->verify());
}

static void test_missing() {
    SarPool p; Xfer x; mk(x, 512, 5, 0);
    SarPoolSlot* s = nullptr;
    feed(p, A, x, 1, 1, &s); feed(p, A, x, 3, 1);
    uint16_t m[8];
    TEST_ASSERT_EQUAL_UINT16(2, s->missing(m, 8));
    TEST_ASSERT_EQUAL_UINT16(0, m[0]); TEST_ASSERT_EQUAL_UINT16(2, m[1]);
    TEST_ASSERT_EQUAL_UINT16(1, s->missing(m, 1));
    feed(p, A, x, 0, 1); feed(p, A, x, 2, 1);
    TEST_ASSERT_EQUAL_UINT16(0, s->missing(m, 8));
}

static void test_total_len_helper() {
    Xfer x; mk(x, 400, 5, 0);
    uint8_t f[SAR_HDR_BYTES + SAR_CHUNK];
    uint16_t n = sar_build_fragment(x.blob, x.len, x.id, x.crc, 0, f, sizeof(f));
    TEST_ASSERT_EQUAL_UINT32(400, sar_fragment_total_len(f, n));
    TEST_ASSERT_EQUAL_UINT32(0, sar_fragment_total_len(f, SAR_HDR_BYTES - 1));
    f[1] = 'x';
    TEST_ASSERT_EQUAL_UINT32(0, sar_fragment_total_len(f, n));
}

static void test_time_wrap() {
    SarPool p; Xfer x[4];
    for (int i = 0; i < 4; i++) mk(x[i], 400, (uint16_t)(i + 1), (uint8_t)i);
    // stalest is xfer 1 (just before the wrap); xfer 2 is after the wrap.
    feed(p, A, x[1], 0, 5);
    feed(p, A, x[0], 0, 0xFFFFFF00u);
    feed(p, A, x[2], 0, 0xFFFFFFF0u);
    feed(p, A, x[3], 0, 20);
    TEST_ASSERT_NULL(p.find(A, 1));
    TEST_ASSERT_NOT_NULL(p.find(A, 2));
    TEST_ASSERT_NOT_NULL(p.find(A, 3));
    TEST_ASSERT_EQUAL_UINT32(1, p.evicted_count());
}

static void test_release_clear() {
    SarPool p; Xfer x, y; mk(x, 400, 1, 0); mk(y, 400, 2, 0);
    SarPoolSlot *s = nullptr;
    feed(p, A, x, 0, 1, &s); feed(p, B, y, 0, 1);
    p.release(s);
    TEST_ASSERT_NULL(p.find(A, 1));
    TEST_ASSERT_NOT_NULL(p.find(B, 2));
    TEST_ASSERT_EQUAL_UINT8(1, p.active_count());
    TEST_ASSERT_EQUAL(SAR_POOL_NEW, feed(p, A, x, 0, 2, &s));   // starts fresh
    TEST_ASSERT_EQUAL_UINT8(1, s->got_count);
    p.clear();
    TEST_ASSERT_EQUAL_UINT8(0, p.active_count());
    TEST_ASSERT_NULL(p.find(B, 2));
    TEST_ASSERT_NULL(p.at(SAR_POOL_SLOTS));
    TEST_ASSERT_NOT_NULL(p.at(0));
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_in_order_and_reverse);
    RUN_TEST(test_two_senders_interleaved);
    RUN_TEST(test_same_xfer_id_two_senders);
    RUN_TEST(test_dup_keeps_bookkeeping);
    RUN_TEST(test_dup_after_completion);
    RUN_TEST(test_new_xfer_new_slot);
    RUN_TEST(test_evict_oldest_complete);
    RUN_TEST(test_evict_prefers_complete_over_incomplete);
    RUN_TEST(test_evict_stalest_incomplete);
    RUN_TEST(test_size_limits);
    RUN_TEST(test_malformed);
    RUN_TEST(test_corruption_caught);
    RUN_TEST(test_missing);
    RUN_TEST(test_total_len_helper);
    RUN_TEST(test_time_wrap);
    RUN_TEST(test_release_clear);
    return UNITY_END();
}
