// Host unit tests for what a node starts with after a boot: its packet numbers and its
// Bluetooth name.
//
//   pio test -e native -f test_boot_ble

#include <string.h>
#include <unity.h>
#include "ble_name.h"
#include "boot_ids.h"
#include "forwarder.h"

using namespace mesh;

void setUp() {}
void tearDown() {}

static const node_id_t ME = nid_from_u32(0xAu), PEER = nid_from_u32(0xBu);
static const char* ID = "3B48E8AD5DA138D6DCB1038046AAA9F5";

static int delivered(Forwarder& f, uint16_t first, int n) {
    int ok = 0;
    for (int i = 0; i < n; i++) {
        PacketRef p{ PEER, ME, (uint16_t)(first + i), 4 };
        if (f.decide(p).action == Action::DELIVER) ok++;
    }
    return ok;
}

// Each number space gets its own two random bytes: none is left at a fixed start.
static void test_every_number_space_is_random() {
    const uint8_t zero[6] = {0};
    for (int i = 0; i < 6; i++) {
        uint8_t r[6] = {0}; r[i] = 0xA5;
        BootIds a = boot_ids(zero), b = boot_ids(r);
        TEST_ASSERT_EQUAL(i / 2 == 0, a.sar_xfer  != b.sar_xfer);
        TEST_ASSERT_EQUAL(i / 2 == 1, a.data_seq  != b.data_seq);
        TEST_ASSERT_EQUAL(i / 2 == 2, a.loc_pktid != b.loc_pktid);
    }
}

// The fault this guards against: a peer drops a restarted node's replies if the numbers
// begin again where they began before, and takes them all if they begin elsewhere.
static void test_replies_after_restart_are_delivered() {
    Router r(ME); Forwarder f(ME, r);
    const uint8_t boot1[6] = {1, 2, 3, 4, 0x10, 0x20}, boot2[6] = {9, 8, 7, 6, 0x77, 0x51};
    TEST_ASSERT_EQUAL(16, delivered(f, boot_ids(boot1).loc_pktid, 16));
    TEST_ASSERT_EQUAL(0,  delivered(f, boot_ids(boot1).loc_pktid, 16));
    TEST_ASSERT_EQUAL(16, delivered(f, boot_ids(boot2).loc_pktid, 16));
}

static void check_name(const char* want, bool rnode, const char* name) {
    char b[BLE_NAME_BUF]; ble_adv_name(b, sizeof(b), rnode, name, ID);
    TEST_ASSERT_EQUAL_STRING(want, b);
    TEST_ASSERT_TRUE(strlen(b) <= 29);
}
static void test_ble_name() {
    check_name("RNode SeeedProDev",          true,  "SeeedProDev");
    check_name("RNode 3B48",                 true,  "");
    check_name("ALN-Mischmesh SMA",          false, "Mischmesh SMA");
    check_name("ALN-3B48E8AD",               false, "");
    check_name("RNode 12345678901234567890", true,  "12345678901234567890");   // longest name, whole
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_every_number_space_is_random);
    RUN_TEST(test_replies_after_restart_are_delivered);
    RUN_TEST(test_ble_name);
    return UNITY_END();
}
