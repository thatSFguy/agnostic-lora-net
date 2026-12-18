// Host unit tests for the portable routing core (lib/mesh). No hardware, no
// Arduino — the same logic that runs on the nRF52, driven by synthetic topologies.
//
//   pio test -e native
//
// What's proven here is the project's core novelty: link-quality
// routing, and independent forward/return paths over asymmetric links (Req 3).

#include <unity.h>
#include <vector>
#include <functional>
#include "router.h"
#include "link_metric.h"
#include "capabilities.h"

using namespace mesh;

// Node IDs used across the tests.
static const node_id_t NA = nid_from_u32(0xA), NB = nid_from_u32(0xB), NC = nid_from_u32(0xC), ND = nid_from_u32(0xD);

// A tiny synchronous distance-vector simulator. `q(from,to)` is the DIRECTIONAL
// receive quality of a frame sent by `from` and heard at `to` (0 == no link).
struct Sim {
    std::vector<Router*> nodes;
    std::function<float(node_id_t, node_id_t)> q;
    uint32_t now = 1000;

    Router* get(node_id_t id) {
        for (Router* n : nodes) if (n->id() == id) return n;
        return nullptr;
    }

    // One DV round: every active node builds its announce from current state,
    // then all announces are delivered (broadcast) to in-range neighbours.
    void round(const std::vector<node_id_t>& active) {
        std::vector<Announce> ann(active.size());
        for (size_t i = 0; i < active.size(); i++) get(active[i])->build_announce(ann[i]);

        for (size_t i = 0; i < active.size(); i++) {
            node_id_t s = active[i];
            for (node_id_t r : active) {
                if (r == s) continue;
                float qsr = q(s, r);              // quality heard at r from s
                if (qsr <= 0.0f) continue;        // out of range
                get(r)->on_beacon(s, qsr, ann[i], now);
            }
        }
        now += 10000;                            // one beacon period
    }

    void converge(const std::vector<node_id_t>& active, int rounds) {
        for (int i = 0; i < rounds; i++) round(active);
    }
};

// --- link metric -----------------------------------------------------------
static void test_link_metric_monotonic_and_clamped() {
    float q_low  = quality_from_rf(-30.0f, -100.0f);  // below demod floor
    float q_mid  = quality_from_rf(-5.0f,  -100.0f);
    float q_high = quality_from_rf(15.0f,  -100.0f);   // above "good"

    TEST_ASSERT_TRUE(q_low <= q_mid);
    TEST_ASSERT_TRUE(q_mid <= q_high);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, Q_MIN, q_low);    // clamped to floor
    TEST_ASSERT_FLOAT_WITHIN(0.001f, Q_MAX, q_high);   // clamped to ceiling
}

static void test_link_metric_ewma() {
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.5f, ewma_quality(-1.0f, 0.5f));   // first sample taken as-is
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.5f, ewma_quality(0.5f, 0.5f));    // steady state
    float up = ewma_quality(0.2f, 1.0f);                                  // moves toward sample
    TEST_ASSERT_TRUE(up > 0.2f && up < 1.0f);
}

// --- routing: line topology A-B-C ------------------------------------------
static void test_line_topology() {
    Router A(NA), B(NB), C(NC);
    Sim sim; sim.nodes = {&A, &B, &C};
    sim.q = [](node_id_t f, node_id_t t) -> float {
        auto link = [&](node_id_t x, node_id_t y) {
            return (f == x && t == y) || (f == y && t == x);
        };
        if (link(NA, NB)) return 0.9f;
        if (link(NB, NC)) return 0.9f;
        return 0.0f;                              // A and C cannot hear each other
    };

    sim.converge({NA, NB, NC}, 8);

    // A reaches C only through B; the return is symmetric here.
    TEST_ASSERT_TRUE(NB == A.next_hop(NC));
    TEST_ASSERT_TRUE(NB == C.next_hop(NA));
    TEST_ASSERT_TRUE(NB == A.next_hop(NB));   // direct neighbour
}

// --- routing: asymmetric ring, independent per-direction paths (Req 3) -----
// Strong "clockwise" ring A->B->C->D->A; weak counter-clockwise. The best path
// A->C must differ from the best path C->A.
static void test_asymmetric_per_direction() {
    Router A(NA), B(NB), C(NC), D(ND);
    Sim sim; sim.nodes = {&A, &B, &C, &D};
    sim.q = [](node_id_t f, node_id_t t) -> float {
        // Strong direction = 0.9, weak reverse = 0.1, around the ring.
        if (f == NA && t == NB) return 0.9f;
        if (f == NB && t == NA) return 0.1f;
        if (f == NB && t == NC) return 0.9f;
        if (f == NC && t == NB) return 0.1f;
        if (f == NC && t == ND) return 0.9f;
        if (f == ND && t == NC) return 0.1f;
        if (f == ND && t == NA) return 0.9f;
        if (f == NA && t == ND) return 0.1f;
        return 0.0f;
    };

    sim.converge({NA, NB, NC, ND}, 16);

    // Forward A->C goes the strong clockwise way (via B); return C->A goes the
    // strong clockwise way from C's perspective (via D). Different paths — exactly
    // the asymmetric-routing premise.
    TEST_ASSERT_TRUE(NB == A.next_hop(NC));
    TEST_ASSERT_TRUE(ND == C.next_hop(NA));
}

// --- routing: reroute when the preferred relay goes silent ------------------
static void test_reroute_on_relay_loss() {
    Router A(NA), B(NB), C(NC), D(ND);
    Sim sim; sim.nodes = {&A, &B, &C, &D};
    sim.q = [](node_id_t f, node_id_t t) -> float {
        auto link = [&](node_id_t x, node_id_t y) {
            return (f == x && t == y) || (f == y && t == x);
        };
        if (link(NA, NB)) return 0.9f;   // cheap relay
        if (link(NB, NC)) return 0.9f;
        if (link(NA, ND)) return 0.6f;   // pricier backup relay
        if (link(ND, NC)) return 0.6f;
        return 0.0f;
    };

    sim.converge({NA, NB, NC, ND}, 12);
    TEST_ASSERT_TRUE(NB == A.next_hop(NC));   // prefers the cheap path via B

    // B goes silent. Age everyone past the neighbour timeout and let routes that
    // depended on B fall away.
    sim.now += NEIGHBOR_TIMEOUT_MS + 10000;
    for (Router* n : sim.nodes) n->tick(sim.now);

    sim.converge({NA, NC, ND}, 12);                // B no longer transmits
    TEST_ASSERT_TRUE(ND == A.next_hop(NC));   // rerouted onto the backup
    TEST_ASSERT_TRUE(ND == C.next_hop(NA));
}

// --- administrative link block forces a multi-hop path (Tier-1 "block a link") ---
// All three nodes are in direct range of each other (full triangle). Blocking the
// A<->C link makes A and C route to each other *through B*, even though they could
// hear each other directly.
static void test_blocked_link_forces_relay() {
    Router A(NA), B(NB), C(NC);
    Sim sim; sim.nodes = {&A, &B, &C};
    sim.q = [](node_id_t f, node_id_t t) -> float {
        auto link = [&](node_id_t x, node_id_t y) {
            return (f == x && t == y) || (f == y && t == x);
        };
        if (link(NA, NB) || link(NB, NC) || link(NA, NC)) return 0.9f;  // full mesh
        return 0.0f;
    };

    // Block the direct A<->C link at both ends (what the controller would push to
    // each endpoint to block that link).
    TEST_ASSERT_TRUE(A.block(NC));
    TEST_ASSERT_TRUE(C.block(NA));

    sim.converge({NA, NB, NC}, 8);

    // A and C now reach each other only via B; B still reaches both directly.
    TEST_ASSERT_TRUE(NB == A.next_hop(NC));
    TEST_ASSERT_TRUE(NB == C.next_hop(NA));
    TEST_ASSERT_TRUE(NC == B.next_hop(NC));
    TEST_ASSERT_TRUE(A.is_blocked(NC));
}

// --- a neighbour that stops hearing us ---
// C can hear A but no longer the other way round (here: C blocks A). C's beacons still
// arrive at A, only without a report about A. A must notice and go round through B.
static void test_neighbour_that_stops_hearing_us() {
    Router A(NA), B(NB), C(NC);
    Sim sim; sim.nodes = {&A, &B, &C};
    sim.q = [](node_id_t, node_id_t) -> float { return 0.9f; };       // full mesh
    sim.converge({NA, NB, NC}, 8);
    TEST_ASSERT_TRUE(NC == A.next_hop(NC));                            // direct

    TEST_ASSERT_TRUE(C.block(NA));
    sim.now += NEIGHBOR_TIMEOUT_MS + 10000;
    C.tick(sim.now);                                                   // C forgets A
    sim.converge({NA, NB, NC}, 2);
    TEST_ASSERT_TRUE(NC == A.next_hop(NC));                            // two beacons without us: normal
    sim.converge({NA, NB, NC}, 12);
    TEST_ASSERT_TRUE(NB == A.next_hop(NC));                            // silent: through B
    TEST_ASSERT_TRUE(A.neighbors().find(NC)->q_tx < 0.0f);
    TEST_ASSERT_TRUE(NC == B.next_hop(NC));                            // B is not affected

    C.unblock(NA);                                                     // C hears A again
    sim.converge({NA, NB, NC}, 3);
    TEST_ASSERT_TRUE(NC == A.next_hop(NC));                            // direct again at once
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.9f, A.neighbors().find(NC)->q_tx);
}

// Reports rotate: a neighbour with many neighbours names us only every few beacons. That
// alone must never make the link look silent, also when one such beacon is lost.
static void test_rotating_reports_are_not_silence() {
    NeighborTable t; const node_id_t n = nid_from_u32(0x77);
    t.heard(n, 0.9f, 0);
    auto beacon = [&](bool named) { if (named) t.set_tx_report(n, 0.9f); return t.note_report(n, named); };
    beacon(true); beacon(true);                                        // newly met: reported twice
    for (int rot = 0; rot < 6; rot++) {                                // then every 8th beacon
        for (int i = 0; i < 7; i++) TEST_ASSERT_FALSE(beacon(false));
        if (rot != 3) beacon(true);                                    // one report lost on the air
        else TEST_ASSERT_FALSE(beacon(false));
    }
    TEST_ASSERT_TRUE(t.find(n)->q_tx > 0.0f);
    bool silent = false;
    for (int i = 0; i < 34 && !silent; i++) silent = beacon(false);    // now it really stops (the lost report doubled the wait)
    TEST_ASSERT_TRUE(silent);
    TEST_ASSERT_TRUE(t.find(n)->q_tx < 0.0f);
    TEST_ASSERT_FALSE(beacon(false));                                  // said once
}

// --- capability negotiation end to end (Task 2) ---
// Capabilities advertised in a node's announce must reach its neighbours'
// tables so a feature can gate on neighbor_supports(). Simulate two peers whose
// firmware advertises different capability sets and confirm each learns the
// other's, while an unadvertised bit and an unknown neighbour both read false.
static void test_capability_propagation() {
    Router A(NA), B(NB);
    Sim sim; sim.nodes = {&A, &B};
    sim.q = [](node_id_t, node_id_t) { return 0.9f; };   // A<->B in range

    // build_announce() stamps NODE_CAPS; to model heterogeneous peers we deliver
    // announces with explicit cap sets (as if each ran different firmware).
    Announce annA, annB;
    A.build_announce(annA); annA.caps = CAP_SELECTIVE_ACK | CAP_SESSION_ADDR;
    B.build_announce(annB); annB.caps = CAP_SELECTIVE_ACK;   // supports fewer

    A.on_beacon(NB, 0.9f, annB, 1000);
    B.on_beacon(NA, 0.9f, annA, 1000);

    // A learned B's set; B learned A's set.
    TEST_ASSERT_TRUE(A.neighbor_supports(NB, CAP_SELECTIVE_ACK));
    TEST_ASSERT_FALSE(A.neighbor_supports(NB, CAP_SESSION_ADDR));   // B didn't advertise it
    TEST_ASSERT_TRUE(B.neighbor_supports(NA, CAP_SELECTIVE_ACK));
    TEST_ASSERT_TRUE(B.neighbor_supports(NA, CAP_SESSION_ADDR));

    // An unknown neighbour supports nothing (safe default for a mixed mesh).
    TEST_ASSERT_FALSE(A.neighbor_supports(NC, CAP_SELECTIVE_ACK));
}

// A legacy neighbour (announce with no caps -> caps == 0 after decode) is
// learned as supporting nothing, so any capability-gated feature stays off.
static void test_legacy_neighbor_supports_nothing() {
    Router A(NA), B(NB);
    Announce annB; B.build_announce(annB); annB.caps = 0;   // legacy: no capabilities
    A.on_beacon(NB, 0.9f, annB, 1000);
    TEST_ASSERT_FALSE(A.neighbor_supports(NB, CAP_SELECTIVE_ACK));
    TEST_ASSERT_FALSE(A.neighbor_supports(NB, CAP_SESSION_ADDR));
}

void setUp() {}
void tearDown() {}

// A beacon has room for only a few routes and reports. Both rotate, so over successive
// beacons everything is advertised, and nothing is listed twice in one beacon.
void test_announce_rotates_routes() {
    Router R(NA);
    Announce in; in.origin = NB; in.n_reports = 0; in.caps = 0; in.n_routes = 5;
    for (uint8_t i = 0; i < 5; i++) {
        in.routes[i].dst = nid_from_u32(0x100 + i); in.routes[i].next_hop = NB;
        in.routes[i].cost = 16; in.routes[i].hops = 1;
    }
    R.on_beacon(NB, 1.0f, in, 1000);          // R now has self + NB + 5 routes via NB = 7

    bool seen[7] = {};
    for (uint16_t rot = 0; rot < 4; rot++) {             // 2 routes fit: 4 beacons cover 7
        Announce a; R.build_announce(a, rot, MAX_NEIGHBORS, 2);
        TEST_ASSERT_EQUAL_UINT8(7, a.n_routes);
        for (uint8_t s = 0; s < 2; s++) {                // the two that would be serialised
            const node_id_t d = a.routes[s].dst;
            if (d == NA) seen[5] = true;
            if (d == NB) seen[6] = true;
            for (uint8_t i = 0; i < 5; i++) if (d == nid_from_u32(0x100 + i)) seen[i] = true;
        }
        for (uint8_t i = 0; i < a.n_routes; i++)
            for (uint8_t j = (uint8_t)(i + 1); j < a.n_routes; j++)
                TEST_ASSERT_FALSE(a.routes[i].dst == a.routes[j].dst);
    }
    for (uint8_t i = 0; i < 7; i++) TEST_ASSERT_TRUE(seen[i]);
}

// With more neighbours than report slots, every neighbour is still reported in turn.
void test_announce_rotates_reports() {
    Router R(NA);
    Announce empty; empty.n_reports = 0; empty.n_routes = 0; empty.caps = 0;
    for (uint8_t i = 0; i < 6; i++) R.on_beacon(nid_from_u32(0x200 + i), 1.0f, empty, 1000);

    Announce told; R.build_announce(told);
    for (uint8_t i = 0; i < TOLD_ENOUGH; i++) R.announced(told, told.n_reports);
    bool seen[6] = {};
    for (uint16_t rot = 0; rot < 3; rot++) {
        Announce a; R.build_announce(a, rot, 2, 2);
        TEST_ASSERT_EQUAL_UINT8(2, a.n_reports);
        TEST_ASSERT_FALSE(a.reports[0].id == a.reports[1].id);
        for (uint8_t s = 0; s < 2; s++)
            for (uint8_t i = 0; i < 6; i++) if (a.reports[s].id == nid_from_u32(0x200 + i)) seen[i] = true;
    }
    for (uint8_t i = 0; i < 6; i++) TEST_ASSERT_TRUE(seen[i]);
    Announce all; R.build_announce(all);                 // no limit: everything, as before
    TEST_ASSERT_EQUAL_UINT8(6, all.n_reports);

    // A neighbour just met goes first whatever the rotation, and is not listed twice.
    const node_id_t met = nid_from_u32(0x300);
    TEST_ASSERT_TRUE(R.on_beacon(met, 1.0f, empty, 2000));
    for (uint16_t rot = 0; rot < 3; rot++) {
        Announce a; R.build_announce(a, rot, 2, 2);
        TEST_ASSERT_EQUAL_UINT8(2, a.n_reports);
        TEST_ASSERT_TRUE(a.reports[0].id == met);
        TEST_ASSERT_FALSE(a.reports[1].id == met);
    }
}

// After our own restart every neighbour waits for its first report: the first beacon gives
// them all the room there is, and the routes get theirs back once everybody has been told.
void test_first_beacon_reports_everybody() {
    const uint16_t ROOM = 111;                           // a signed beacon: 6 reports, or 2 + 2 routes
    Router R(NA);
    Announce empty; empty.n_reports = 0; empty.n_routes = 0; empty.caps = 0;
    TEST_ASSERT_EQUAL_UINT8(2, R.reports_for(ROOM));
    for (uint8_t i = 0; i < 8; i++) R.on_beacon(nid_from_u32(0x200 + i), 1.0f, empty, 1000);
    TEST_ASSERT_EQUAL_UINT8(8, R.neighbors().untold());

    bool seen[8] = {};
    // 6 of 8; the other 2 and 4 for the second time; the last 4 for the second time; as usual
    const uint8_t want[4] = {6, 6, 4, 2}, left[4] = {2, 0, 0, 0};
    for (uint16_t rot = 0; rot < 4; rot++) {
        Announce a; R.build_announce(a, rot, R.reports_for(ROOM), 2);
        TEST_ASSERT_EQUAL_UINT8(want[rot], a.n_reports);
        if (rot < 2) for (uint8_t s = 0; s < a.n_reports; s++)
            for (uint8_t i = 0; i < 8; i++) if (a.reports[s].id == nid_from_u32(0x200 + i)) seen[i] = true;
        R.announced(a, a.n_reports);
        TEST_ASSERT_EQUAL_UINT8(left[rot], R.neighbors().untold());
    }
    for (uint8_t i = 0; i < 8; i++) TEST_ASSERT_TRUE(seen[i]);
}

// A neighbour's restart shows in the uptime its beacons carry, also when its first beacon
// was lost, and the 18-hour wrap of that counter is not a restart.
void test_neighbour_restart_seen_from_uptime() {
    Router R(NA);
    Announce a; a.origin = NB; a.n_routes = 0; a.caps = 0;
    a.n_reports = 1; a.reports[0].id = NA; a.reports[0].q = 1.0f; a.reports[0].alias = 7;
    Announce empty; empty.origin = NB; empty.n_reports = 0; empty.n_routes = 0; empty.caps = 0;
    Announce out;

    TEST_ASSERT_TRUE(R.on_beacon(NB, 1.0f, a, 1000, 65500));             // met
    R.build_announce(out); R.announced(out, out.n_reports);
    TEST_ASSERT_FALSE(R.on_beacon(NB, 1.0f, empty, 41000, 4));           // 40 s on: wrapped
    TEST_ASSERT_EQUAL_UINT8(7, R.link_addr_for(NB));
    TEST_ASSERT_FALSE(R.on_beacon(NB, 1.0f, empty, 81000, 40));          // sent 4 s late
    TEST_ASSERT_EQUAL_UINT8(0, R.neighbors().untold());

    TEST_ASSERT_TRUE(R.on_beacon(NB, 1.0f, empty, 141000, 30));          // up 30 s, not 100
    TEST_ASSERT_EQUAL_UINT8(ALIAS_NONE, R.link_addr_for(NB));            // its old alias is void
    TEST_ASSERT_EQUAL_UINT8(1, R.neighbors().untold());
    TEST_ASSERT_FALSE(R.on_beacon(NB, 1.0f, a, 151000, 40));             // noticed once only
    TEST_ASSERT_EQUAL_UINT8(7, R.link_addr_for(NB));
    TEST_ASSERT_TRUE(R.on_beacon(NB, 1.0f, a, 171000, 5));               // its report is kept
    TEST_ASSERT_EQUAL_UINT8(7, R.link_addr_for(NB));
}

// The beacon itself is the route to its sender: no self-route needs to be in the announce.
void test_beacon_gives_direct_route() {
    Router R(NA);
    Announce empty; empty.n_reports = 0; empty.n_routes = 0; empty.caps = 0;
    R.on_beacon(NB, 1.0f, empty, 1000);
    TEST_ASSERT_TRUE(R.next_hop(NB) == NB);
    const Route* r = R.routes().find(NB);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT8(1, r->hops);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_link_metric_monotonic_and_clamped);
    RUN_TEST(test_link_metric_ewma);
    RUN_TEST(test_line_topology);
    RUN_TEST(test_asymmetric_per_direction);
    RUN_TEST(test_reroute_on_relay_loss);
    RUN_TEST(test_blocked_link_forces_relay);
    RUN_TEST(test_capability_propagation);
    RUN_TEST(test_legacy_neighbor_supports_nothing);
    RUN_TEST(test_announce_rotates_routes);
    RUN_TEST(test_neighbour_that_stops_hearing_us);
    RUN_TEST(test_rotating_reports_are_not_silence);
    RUN_TEST(test_announce_rotates_reports);
    RUN_TEST(test_first_beacon_reports_everybody);
    RUN_TEST(test_neighbour_restart_seen_from_uptime);
    RUN_TEST(test_beacon_gives_direct_route);
    return UNITY_END();
}
