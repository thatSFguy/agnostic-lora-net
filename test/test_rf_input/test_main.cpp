// Host unit tests for the radio settings typed at the console.
//
//   pio test -e native -f test_rf_input

#include <unity.h>
#include "rf_input.h"

using namespace mesh;

void setUp() {}
void tearDown() {}

static void test_frequency() {
    TEST_ASSERT_EQUAL_UINT32(906625000, rf_freq_hz("906625000"));
    TEST_ASSERT_EQUAL_UINT32(906625000, rf_freq_hz("906.625"));
    TEST_ASSERT_EQUAL_UINT32(869525000, rf_freq_hz("869.525"));
    TEST_ASSERT_EQUAL_UINT32(2400000000u, rf_freq_hz("2400"));
}
// The badge report: `rf bw 250000` became 250000000.
static void test_bandwidth() {
    TEST_ASSERT_EQUAL_UINT32(250000, rf_bw_hz("250000"));
    TEST_ASSERT_EQUAL_UINT32(250000, rf_bw_hz("250"));
    TEST_ASSERT_EQUAL_UINT32(62500,  rf_bw_hz("62.5"));
    TEST_ASSERT_EQUAL_UINT32(62500,  rf_bw_hz("62500"));
    TEST_ASSERT_EQUAL_UINT32(7810,   rf_bw_hz("7.81"));
    TEST_ASSERT_EQUAL_UINT32(7810,   rf_bw_hz("7810"));
    TEST_ASSERT_EQUAL_UINT32(41670,  rf_bw_hz("41.67"));
    TEST_ASSERT_EQUAL_UINT32(500000, rf_bw_hz("500"));
}
static void test_nonsense() {
    const char* bad[] = {"", "abc", "-5", "0", "nan", "1e99"};
    for (const char* t : bad) {
        TEST_ASSERT_EQUAL_UINT32(0, rf_freq_hz(t));
        TEST_ASSERT_EQUAL_UINT32(0, rf_bw_hz(t));
    }
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_frequency);
    RUN_TEST(test_bandwidth);
    RUN_TEST(test_nonsense);
    return UNITY_END();
}
