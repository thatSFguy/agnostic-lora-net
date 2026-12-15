// Host unit tests for the choice of fan-out targets (lib/mesh/rns_targets.h) and the packet
// count of the fan-out queue that goes with it.
//   pio test -e native
#include <string.h>
#include <unity.h>
#include "rns_fanout.h"
#include "rns_targets.h"
using namespace mesh;

void setUp() {}
void tearDown() {}

static node_id_t N(uint8_t v) { node_id_t n = {}; memset(&n, v, sizeof(n)); return n; }
static uint8_t run(RnsTargets& t, const node_id_t* reach, uint8_t n, uint32_t now, uint8_t* got) {
    uint8_t k = 0, c = t.start((uint8_t)(2 * n), [&](uint8_t i) { return i & 1 ? &reach[i / 2] : nullptr; }, now);   // every other slot empty
    node_id_t x;
    while (t.next(&x)) { uint8_t v; memcpy(&v, &x, 1); got[k++] = v; }
    TEST_ASSERT_EQUAL_UINT8(c, k); TEST_ASSERT_FALSE(t.pending());
    return k;
}

// The bench mesh: one other companion and three repeaters. Four copies became two.
void test_host_every_time_and_one_other_in_turn() {
    node_id_t r[4] = { N(1), N(2), N(3), N(4) }; uint8_t g[RnsTargets::TARGETS_CAP]; RnsTargets t; t.heard(N(3), 1000);
    int tried[5] = {};
    TEST_ASSERT_EQUAL_UINT8(4, run(t, r, 4, 2000, g)); TEST_ASSERT_EQUAL_UINT8(3, g[0]);   // the first reaches everyone
    for (int i = 0; i < 6; i++) { TEST_ASSERT_EQUAL_UINT8(2, run(t, r, 4, 2000, g)); TEST_ASSERT_EQUAL_UINT8(3, g[0]); tried[g[1]]++; }
    TEST_ASSERT_EQUAL(2, tried[1]); TEST_ASSERT_EQUAL(2, tried[2]); TEST_ASSERT_EQUAL(0, tried[3]); TEST_ASSERT_EQUAL(2, tried[4]);
}

// Without a known host eight are tried at once, and all ten get their turn.
void test_no_host_known_yet() {
    node_id_t r[10]; for (int i = 0; i < 10; i++) r[i] = N(i + 1);
    uint8_t g[RnsTargets::TARGETS_CAP]; RnsTargets t; bool seen[11] = {}; int all = 0;
    for (int p = 0; p < 2; p++) { TEST_ASSERT_EQUAL_UINT8(8, run(t, r, 10, 5, g)); for (int i = 0; i < 8; i++) { if (!seen[g[i]]) all++; seen[g[i]] = true; } }
    TEST_ASSERT_EQUAL(10, all);
    TEST_ASSERT_EQUAL_UINT8(2, run(t, r, 2, 5, g)); TEST_ASSERT_TRUE(g[0] != g[1]);      // fewer nodes: each once
    TEST_ASSERT_EQUAL_UINT8(0, run(t, r, 0, 5, g));
    t.clear(); TEST_ASSERT_EQUAL_UINT8(5, run(t, r, 5, 5, g));      // seen on the bench: with five neighbours the fifth was left out
}

// Seen on the bench: one companion had been heard right after a restart, so the only request
// went to it and one other node, and never reached the second companion.
void test_after_a_restart_every_node_is_tried_soon() {
    node_id_t r[7]; for (int i = 0; i < 7; i++) r[i] = N(i + 1);
    uint8_t g[RnsTargets::TARGETS_CAP]; RnsTargets t; t.heard(r[0], 1); bool seen[8] = {}; int all = 0;
    TEST_ASSERT_EQUAL_UINT8(2, run(t, r, 2, 2, g)); seen[g[1]] = true; all++;           // few routes yet
    { uint8_t c = run(t, r, 7, 3, g); TEST_ASSERT_EQUAL_UINT8(7, c); for (int i = 1; i < c; i++) { if (!seen[g[i]]) all++; seen[g[i]] = true; } }
    TEST_ASSERT_EQUAL(6, all);
    TEST_ASSERT_EQUAL_UINT8(2, run(t, r, 7, 4, g));                                      // then one at a time
}

// The old limit sent to the first four nodes of the routing table and never to the rest.
void test_more_than_four_hosts_all_get_a_copy() {
    node_id_t r[20]; for (int i = 0; i < 20; i++) r[i] = N(i + 1);
    uint8_t g[RnsTargets::TARGETS_CAP]; RnsTargets t; for (int i = 6; i < 16; i++) t.heard(r[i], 10);
    for (int p = 0; p < 3; p++) run(t, r, 20, 20, g);                                    // all others tried
    TEST_ASSERT_EQUAL_UINT8(11, run(t, r, 20, 20, g));
    for (int i = 0; i < 10; i++) TEST_ASSERT_EQUAL_UINT8(i + 7, g[i]);
}

void test_hosts_expire_are_replaced_and_must_be_reachable() {
    RnsTargets t; uint32_t t0 = 0xFFFFF000u; uint8_t g[RnsTargets::TARGETS_CAP];       // across the millis() wrap
    t.heard(N(1), t0);
    TEST_ASSERT_TRUE(t.is_host(N(1), t0 + RnsTargets::HOST_TTL_MS - 1));
    TEST_ASSERT_FALSE(t.is_host(N(1), t0 + RnsTargets::HOST_TTL_MS));
    t.clear(); TEST_ASSERT_EQUAL_UINT8(0, t.host_count(t0));
    for (int i = 0; i < RnsTargets::HOSTS_CAP; i++) t.heard(N(i + 1), t0 + i);
    t.heard(N(1), t0 + 50); t.heard(N(99), t0 + 60);                                   // full: 2 was silent longest
    TEST_ASSERT_EQUAL_UINT8(RnsTargets::HOSTS_CAP, t.host_count(t0 + 60));
    TEST_ASSERT_TRUE(t.is_host(N(1), t0 + 60)); TEST_ASSERT_FALSE(t.is_host(N(2), t0 + 60)); TEST_ASSERT_TRUE(t.is_host(N(99), t0 + 60));
    node_id_t r[1] = { N(99) };
    TEST_ASSERT_EQUAL_UINT8(1, run(t, r, 1, t0 + 60, g));                              // the others have no route
}

// Copies are charged one by one, and a packet pushed out of the queue half-way is noticed.
void test_queue_charge_and_serial() {
    RnsFanout f; f.init(0, 20, 5000); uint8_t k1[8] = {1}, k2[8] = {2}, k3[8] = {3}, k4[8] = {4}, d[4] = {};
    f.offer(d, 4, k1, nullptr, 0); uint32_t s = f.head_serial();
    f.charge(3000, 0); TEST_ASSERT_EQUAL_INT32(2000, f.credit_ms(0)); TEST_ASSERT_EQUAL_UINT8(1, f.queued()); TEST_ASSERT_EQUAL_UINT32(s, f.head_serial());
    f.offer(d, 4, k2, nullptr, 0); f.offer(d, 4, k3, nullptr, 0); TEST_ASSERT_EQUAL_UINT32(s, f.head_serial());
    f.offer(d, 4, k4, nullptr, 0); TEST_ASSERT_TRUE(s != f.head_serial());             // full: the head was dropped
    s = f.head_serial(); f.sent(0, 0); TEST_ASSERT_TRUE(s != f.head_serial()); TEST_ASSERT_EQUAL_UINT32(1, f.sent_count());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_host_every_time_and_one_other_in_turn);
    RUN_TEST(test_no_host_known_yet);
    RUN_TEST(test_after_a_restart_every_node_is_tried_soon);
    RUN_TEST(test_more_than_four_hosts_all_get_a_copy);
    RUN_TEST(test_hosts_expire_are_replaced_and_must_be_reachable);
    RUN_TEST(test_queue_charge_and_serial);
    return UNITY_END();
}
