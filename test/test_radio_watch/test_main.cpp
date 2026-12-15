// Host unit tests for noticing a radio that has stopped answering.
//
//   pio test -e native -f test_radio_watch

#include <unity.h>
#include "radio_watch.h"

using namespace mesh;

void setUp() {}
void tearDown() {}

static int w(bool waiting, uint32_t t0, uint32_t limit, uint32_t now, bool irq, bool refused) {
    return (int)radio_watch(waiting, t0, limit, now, irq, refused);
}

static void test_waits_until_overdue() {
    TEST_ASSERT_EQUAL((int)RadioWatch::WAIT,    w(true, 1000, 500, 1499, false, false));
    TEST_ASSERT_EQUAL((int)RadioWatch::RECOVER, w(true, 1000, 500, 1500, false, false));
    TEST_ASSERT_EQUAL((int)RadioWatch::WAIT,    w(false, 0, 500, 999999, false, false));   // listening has no end
}
static void test_missed_edge_is_not_a_fault() {
    TEST_ASSERT_EQUAL((int)RadioWatch::SERVICE, w(true, 1000, 500, 1500, true, false));
    TEST_ASSERT_EQUAL((int)RadioWatch::WAIT,    w(true, 1000, 500, 1100, true, false));    // the normal path has it
}
static void test_refused_command_recovers_at_once() {
    TEST_ASSERT_EQUAL((int)RadioWatch::RECOVER, w(false, 0, 500, 1, false, true));
    TEST_ASSERT_EQUAL((int)RadioWatch::RECOVER, w(true, 0, 500, 1, true, true));
}
static void test_clock_wrap() {
    TEST_ASSERT_EQUAL((int)RadioWatch::WAIT,    w(true, 0xFFFFFF00u, 500, 0x00000010u, false, false));
    TEST_ASSERT_EQUAL((int)RadioWatch::RECOVER, w(true, 0xFFFFFF00u, 500, 0x00000100u, false, false));
}
// The limit is always well over what a healthy radio needs, from the fastest to the slowest setting.
static void test_limits() {
    for (uint32_t air = 5; air < 20000; air = air * 2 + 1) TEST_ASSERT_TRUE(radio_tx_limit_ms(air) >= air + air / 2 + 200);
    const uint32_t bw[] = {7810, 62500, 250000, 500000};
    for (uint8_t sf = 5; sf <= 12; sf++) for (uint32_t b : bw) {
        uint32_t scan = (uint32_t)((8ull * 1000u << sf) / b);
        TEST_ASSERT_TRUE(radio_cad_limit_ms(sf, b) >= 3 * scan + 100);
    }
    TEST_ASSERT_EQUAL(165, radio_cad_limit_ms(7, 62500));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_waits_until_overdue);
    RUN_TEST(test_missed_edge_is_not_a_fault);
    RUN_TEST(test_refused_command_recovers_at_once);
    RUN_TEST(test_clock_wrap);
    RUN_TEST(test_limits);
    return UNITY_END();
}
