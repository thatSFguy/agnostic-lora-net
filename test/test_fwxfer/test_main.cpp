#include <unity.h>
#include "fwxfer.h"
using namespace mesh;

void setUp() {}
void tearDown() {}

void test_data_roundtrip() {
    uint8_t d[FWX_CHUNK], out[220];
    for (uint16_t i = 0; i < FWX_CHUNK; i++) d[i] = (uint8_t)(i * 3);
    uint16_t n = fwx_build_data(1234, d, FWX_CHUNK, out, sizeof(out));
    TEST_ASSERT_EQUAL(3 + FWX_CHUNK, n);
    TEST_ASSERT(n <= 214);                                   // fits one frame beside the 41-byte header
    uint16_t idx, len; const uint8_t* p;
    TEST_ASSERT(fwx_parse_data(out, n, &idx, &p, &len));
    TEST_ASSERT_EQUAL(1234, idx); TEST_ASSERT_EQUAL(FWX_CHUNK, len);
    TEST_ASSERT_EQUAL_MEMORY(d, p, FWX_CHUNK);
    TEST_ASSERT_EQUAL(0, fwx_build_data(1, d, FWX_CHUNK + 1, out, sizeof(out)));
    TEST_ASSERT_EQUAL(0, fwx_build_data(1, d, 10, out, 12));
    TEST_ASSERT_FALSE(fwx_parse_data(out, 3, &idx, &p, &len));
    out[0] = FWX_STATUS; TEST_ASSERT_FALSE(fwx_parse_data(out, n, &idx, &p, &len));
}

void test_receiver_tracks_chunks_and_last_length() {
    FwxRx rx;
    TEST_ASSERT_FALSE(rx.begin(0));
    TEST_ASSERT_FALSE(rx.begin(FWX_MAX_IMAGE + 1));
    TEST_ASSERT(rx.begin(FWX_MAX_IMAGE)); TEST_ASSERT_EQUAL(FWX_MAX_CHUNKS, rx.total());
    TEST_ASSERT(rx.begin(1000));                              // 5 full chunks + 40 bytes
    TEST_ASSERT_EQUAL(6, rx.total());
    TEST_ASSERT_EQUAL(FWX_CHUNK, rx.chunk_len(0)); TEST_ASSERT_EQUAL(40, rx.chunk_len(5)); TEST_ASSERT_EQUAL(0, rx.chunk_len(6));
    TEST_ASSERT(rx.wants(0, FWX_CHUNK));
    TEST_ASSERT_FALSE(rx.wants(0, 100));                      // short chunk in the middle
    TEST_ASSERT_FALSE(rx.wants(5, FWX_CHUNK));                // last chunk must be the remainder
    TEST_ASSERT(rx.wants(5, 40));
    TEST_ASSERT_FALSE(rx.wants(6, 40));                       // past the end
    rx.mark(0); rx.mark(0);
    TEST_ASSERT_EQUAL(1, rx.have());
    TEST_ASSERT_FALSE(rx.wants(0, FWX_CHUNK));                // taken once
    for (uint16_t i = 1; i < 6; i++) rx.mark(i);
    TEST_ASSERT(rx.complete());
    rx.mark(77); TEST_ASSERT_EQUAL(6, rx.have());
}

void test_missing_ranges() {
    FwxRx rx; rx.begin(100 * FWX_CHUNK);
    FwxRange r[FWX_MAX_RANGES];
    TEST_ASSERT_EQUAL(1, rx.missing(r, FWX_MAX_RANGES));
    TEST_ASSERT_EQUAL(0, r[0].start); TEST_ASSERT_EQUAL(100, r[0].count);
    for (uint16_t i = 0; i < 100; i++) if (i != 3 && i != 4 && i != 50 && i != 99) rx.mark(i);
    TEST_ASSERT_EQUAL(3, rx.missing(r, FWX_MAX_RANGES));
    TEST_ASSERT_EQUAL(3, r[0].start);  TEST_ASSERT_EQUAL(2, r[0].count);
    TEST_ASSERT_EQUAL(50, r[1].start); TEST_ASSERT_EQUAL(1, r[1].count);
    TEST_ASSERT_EQUAL(99, r[2].start); TEST_ASSERT_EQUAL(1, r[2].count);
    TEST_ASSERT_EQUAL(2, rx.missing(r, 2));                   // capped: the rest comes with the next STATUS
}

void test_status_roundtrip() {
    FwxRx rx; rx.begin(2000 * FWX_CHUNK);
    for (uint16_t i = 0; i < 2000; i++) if (i % 3) rx.mark(i);    // far more gaps than one STATUS holds
    FwxStatus s, t; rx.status(FWX_RECEIVING, &s);
    TEST_ASSERT_EQUAL(FWX_MAX_RANGES, s.n);
    uint8_t out[214];
    uint16_t n = fwx_build_status(s, out, sizeof(out));
    TEST_ASSERT_EQUAL(7 + 4 * FWX_MAX_RANGES, n);
    TEST_ASSERT(fwx_parse_status(out, n, &t));
    TEST_ASSERT_EQUAL(FWX_RECEIVING, t.state); TEST_ASSERT_EQUAL(2000, t.total); TEST_ASSERT_EQUAL(s.have, t.have);
    TEST_ASSERT_EQUAL(0, t.r[0].start); TEST_ASSERT_EQUAL(1, t.r[0].count); TEST_ASSERT_EQUAL(3, t.r[1].start);
    TEST_ASSERT_FALSE(fwx_parse_status(out, n - 1, &t));      // truncated
    out[6] = FWX_MAX_RANGES + 1; TEST_ASSERT_FALSE(fwx_parse_status(out, n, &t));
    TEST_ASSERT_EQUAL(0, fwx_build_status(s, out, 20));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_data_roundtrip);
    RUN_TEST(test_receiver_tracks_chunks_and_last_length);
    RUN_TEST(test_missing_ranges);
    RUN_TEST(test_status_roundtrip);
    return UNITY_END();
}
