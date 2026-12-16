// Host unit tests for the crystal correction (lib/mesh/freq_trim.h).   pio test -e native
#include <unity.h>
#include "freq_trim.h"
using namespace mesh;
void setUp() {}
void tearDown() {}

void test_corrects_after_four_frames() {
    FreqTrim t; const int e[4] = {-12700, -11974, -12900, -12426};
    for (int i = 0; i < 3; i++) TEST_ASSERT_FALSE(t.heard(e[i]));
    TEST_ASSERT_TRUE(t.heard(e[3])); TEST_ASSERT_EQUAL_INT32(-12500, t.hz());
}
void test_good_radio_is_left_alone() {
    FreqTrim t; for (int i = 0; i < 500; i++) TEST_ASSERT_FALSE(t.heard(i % 2 ? 900 : -300));
    TEST_ASSERT_EQUAL_INT32(0, t.hz());
}
void test_follows_a_slow_drift() {
    FreqTrim t; int32_t off = 12000;
    for (int i = 0; i < 1000; i++) { off += 5; t.heard(off - t.hz()); }
    TEST_ASSERT_INT_WITHIN(1500, off, t.hz());
}
void test_remembered_value_needs_more_frames_to_move() {
    FreqTrim t; t.set(-12500);
    for (int i = 0; i < 31; i++) TEST_ASSERT_FALSE(t.heard(4000));
    TEST_ASSERT_TRUE(t.heard(4000)); TEST_ASSERT_EQUAL_INT32(-10500, t.hz());
}
void test_limits() {
    FreqTrim t; t.set(99999); TEST_ASSERT_EQUAL_INT32(0, t.hz());
    for (int i = 0; i < 400; i++) t.heard(20000);
    TEST_ASSERT_EQUAL_INT32(30000, t.hz());
}
// Two crystal radios that hear only each other meet in the middle and then stay there.
void test_two_crystals_settle() {
    FreqTrim a, b; int moves = 0;
    for (int i = 0; i < 2000; i++) {
        const int32_t fa = 12000 + a.hz(), fb = -8000 + b.hz();
        const bool m = a.heard(fb - fa) | b.heard(fa - fb);
        if (i > 1000 && m) moves++;
    }
    const int32_t d = (12000 + a.hz()) - (-8000 + b.hz());
    TEST_ASSERT_INT_WITHIN(1500, 0, d); TEST_ASSERT_EQUAL_INT(0, moves);
}
// A wrong remembered value must not leave the node deaf for good.
void test_silence_tries_without() {
    FreqTrim t; TEST_ASSERT_FALSE(t.silent());
    t.set(-12781); TEST_ASSERT_TRUE(t.silent()); TEST_ASSERT_EQUAL_INT32(0, t.hz()); TEST_ASSERT_EQUAL_INT32(-12781, t.known());
    TEST_ASSERT_TRUE(t.silent()); TEST_ASSERT_EQUAL_INT32(-12781, t.hz());
    t.silent(); for (int i = 0; i < 4; i++) t.heard(12600);          // heard again: a fresh start
    TEST_ASSERT_EQUAL_INT32(12600, t.hz()); TEST_ASSERT_EQUAL_INT32(12600, t.known());
}
int main() { UNITY_BEGIN(); RUN_TEST(test_corrects_after_four_frames); RUN_TEST(test_good_radio_is_left_alone); RUN_TEST(test_follows_a_slow_drift);
    RUN_TEST(test_remembered_value_needs_more_frames_to_move); RUN_TEST(test_limits); RUN_TEST(test_two_crystals_settle); RUN_TEST(test_silence_tries_without); return UNITY_END(); }
