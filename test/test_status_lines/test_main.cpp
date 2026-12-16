// Host unit tests for the screen text (lib/mesh/status_lines.h).   pio test -e native
#include <unity.h>
#include "status_lines.h"
using namespace mesh;
void setUp() {}
void tearDown() {}

void test_usual() {
    NodeStatus s; s.title = "Ridge North"; s.nodes = 6; s.direct = 5; s.rssi_best = -19; s.rssi_worst = -74; s.sent = 12; s.heard = 345;
    s.ble_on = true; s.pin = "012345"; s.batt_mv = 4056; s.batt_pct = 90; s.up_s = 3 * 3600 + 12 * 60;
    StatusLines l; l.format(s);
    TEST_ASSERT_EQUAL_STRING("Ridge North", l.title);
    TEST_ASSERT_EQUAL_STRING("Nodes 6  direct 5", l.line[0]);
    TEST_ASSERT_EQUAL_STRING("Signal -19..-74 dBm", l.line[1]);
    TEST_ASSERT_EQUAL_STRING("Sent 12  heard 345", l.line[2]);
    TEST_ASSERT_EQUAL_STRING("Bluetooth PIN 012345", l.line[3]);
    TEST_ASSERT_EQUAL_STRING("Bat 4.05V 90% 3h12m", l.line[4]);
}
void test_pin_only_while_someone_could_pair() {
    NodeStatus s; s.pin = "012345"; StatusLines l;
    l.format(s); TEST_ASSERT_EQUAL_STRING("Bluetooth off", l.line[3]);
    s.ble_on = s.ble_connected = true; l.format(s); TEST_ASSERT_EQUAL_STRING("Bluetooth connected", l.line[3]);
}
void test_alone_and_unknown_battery() {
    NodeStatus s; s.up_s = 59; StatusLines l; l.format(s);
    TEST_ASSERT_EQUAL_STRING("No other node heard", l.line[1]); TEST_ASSERT_EQUAL_STRING("Up 0m", l.line[4]);
    s.direct = 1; s.rssi_best = s.rssi_worst = -120; l.format(s); TEST_ASSERT_EQUAL_STRING("Signal -120 dBm", l.line[1]);
}
void test_the_longest_values_fit() {
    NodeStatus s; s.title = "A name of twenty chr"; s.nodes = 63; s.direct = 32; s.rssi_best = -100; s.rssi_worst = -130; s.sent = s.heard = 4294967295u;
    s.ble_on = true; s.pin = "999999"; s.batt_mv = 4200; s.batt_pct = 100; s.up_s = 99 * 86400 + 23 * 3600;
    StatusLines l; l.format(s);
    TEST_ASSERT_EQUAL_STRING("A name of twenty c", l.title);
    TEST_ASSERT_EQUAL_STRING("Signal -100..-130 dBm", l.line[1]);
    TEST_ASSERT_EQUAL_STRING("Tx 4294M  Rx 4294M", l.line[2]);
    TEST_ASSERT_EQUAL_STRING("Bat 4.20V 100% 99d23h", l.line[4]);
    s.sent = s.heard = 99999; l.format(s); TEST_ASSERT_EQUAL_STRING("Tx 99999  Rx 99999", l.line[2]);
}
int main() { UNITY_BEGIN(); RUN_TEST(test_usual); RUN_TEST(test_pin_only_while_someone_could_pair); RUN_TEST(test_alone_and_unknown_battery); RUN_TEST(test_the_longest_values_fit); return UNITY_END(); }
