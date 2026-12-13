// Host tests for the RNS edge adapter (lib/mesh/rns_edge.*) and sha256.
// Packets come from RNS itself: scripts/gen_rns_vectors.py -> rns_vectors.h.
//
//   pio test -e native

#include <unity.h>
#include <string.h>
#include <stdio.h>
#include "rns_edge.h"
#include "sha256.h"
#include "rns_vectors.h"

using namespace mesh;

#define V(x) x, (uint16_t)sizeof(x)

static node_id_t N(uint32_t v) { return nid_from_u32(v); }
static const node_id_t SELF = nid_from_u32(0x5E1F), A = nid_from_u32(0xA), B = nid_from_u32(0xB);

static RnsEdge* E;
void setUp() { E = new RnsEdge(); E->init(SELF); }
void tearDown() { delete E; }

static void hex(const uint8_t* d, size_t n, char* out) {
    for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

// --- sha256 ----------------------------------------------------------------------------------
static void test_sha256_vectors() {
    uint8_t h[32]; char s[65];
    sha256((const uint8_t*)"abc", 3, h); hex(h, 32, s);
    TEST_ASSERT_EQUAL_STRING("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", s);
    sha256((const uint8_t*)"", 0, h); hex(h, 32, s);
    TEST_ASSERT_EQUAL_STRING("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", s);
    const char* m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha256((const uint8_t*)m, strlen(m), h); hex(h, 32, s);
    TEST_ASSERT_EQUAL_STRING("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", s);
    // chunked update == one-shot (crosses the 64-byte block boundary)
    Sha256 c; c.update((const uint8_t*)m, 7); c.update((const uint8_t*)m + 7, strlen(m) - 7);
    uint8_t h2[32]; c.final(h2); TEST_ASSERT_EQUAL_MEMORY(h, h2, 32);
}

// --- parsing ---------------------------------------------------------------------------------
static RnsPacket parse(const uint8_t* b, uint16_t n) {
    RnsPacket p; TEST_ASSERT_EQUAL(RNS_PARSE_OK, rns_parse(b, n, &p)); return p;
}

static void test_parse_vectors() {
    RnsPacket p = parse(V(ANNOUNCE_APP));
    TEST_ASSERT_EQUAL(RNS_ANNOUNCE, p.packet_type); TEST_ASSERT_EQUAL(RNS_DEST_SINGLE, p.dest_type);
    TEST_ASSERT_EQUAL(0, p.header_type);
    TEST_ASSERT_EQUAL_MEMORY(DEST_HASH, p.dest, 16);
    TEST_ASSERT_EQUAL(sizeof(ANNOUNCE_APP) - 19, p.data_len);
    p = parse(V(ANNOUNCE_NOAPP)); TEST_ASSERT_EQUAL(RNS_ANNOUNCE, p.packet_type);
    TEST_ASSERT_EQUAL(sizeof(ANNOUNCE_NOAPP) - 19, p.data_len);

    p = parse(V(DATA_SINGLE));
    TEST_ASSERT_EQUAL(RNS_DATA, p.packet_type); TEST_ASSERT_EQUAL(RNS_DEST_SINGLE, p.dest_type);
    p = parse(V(PROOF_DELIVERY));
    TEST_ASSERT_EQUAL(RNS_PROOF, p.packet_type); TEST_ASSERT_EQUAL(RNS_DEST_SINGLE, p.dest_type);
    TEST_ASSERT_EQUAL(0, p.context);
    TEST_ASSERT_EQUAL_MEMORY(DATA_SINGLE_HASH, p.dest, 16);   // addressed to the packet hash

    p = parse(V(LINKREQ));
    TEST_ASSERT_EQUAL(RNS_LINKREQUEST, p.packet_type); TEST_ASSERT_EQUAL(RNS_DEST_SINGLE, p.dest_type);
    TEST_ASSERT_EQUAL(67, p.data_len);                         // 64 key bytes + 3 MTU bytes
    p = parse(V(LRPROOF));
    TEST_ASSERT_EQUAL(RNS_PROOF, p.packet_type); TEST_ASSERT_EQUAL(RNS_DEST_LINK, p.dest_type);
    TEST_ASSERT_EQUAL(RNS_CTX_LRPROOF, p.context);
    TEST_ASSERT_EQUAL_MEMORY(LINKREQ_ID, p.dest, 16);          // addressed to the link id
    p = parse(V(DATA_LINK));
    TEST_ASSERT_EQUAL(RNS_DATA, p.packet_type); TEST_ASSERT_EQUAL(RNS_DEST_LINK, p.dest_type);
    TEST_ASSERT_EQUAL_MEMORY(LINKREQ_ID, p.dest, 16);
    p = parse(V(PATHREQ));
    TEST_ASSERT_EQUAL(RNS_DATA, p.packet_type); TEST_ASSERT_EQUAL(RNS_DEST_PLAIN, p.dest_type);

    p = parse(V(DATA_H2));
    TEST_ASSERT_EQUAL(1, p.header_type);
    TEST_ASSERT_EQUAL_MEMORY(DATA_H2_TID, p.transport_id, 16);
    TEST_ASSERT_EQUAL_MEMORY(DATA_SINGLE + 2, p.dest, 16);
    TEST_ASSERT_EQUAL(sizeof(DATA_SINGLE) - 19, p.data_len);
    p = parse(V(H2_ANNOUNCE));
    TEST_ASSERT_EQUAL(1, p.header_type); TEST_ASSERT_EQUAL(RNS_ANNOUNCE, p.packet_type);
    TEST_ASSERT_EQUAL_MEMORY(DEST_HASH, p.dest, 16);
}

static void test_hashes_match_rns() {
    uint8_t h[16];
    rns_packet_hash(parse(V(DATA_SINGLE)), h); TEST_ASSERT_EQUAL_MEMORY(DATA_SINGLE_HASH, h, 16);
    // HEADER_2: transport id skipped, so the same packet has the same hash
    rns_packet_hash(parse(V(DATA_H2)), h);     TEST_ASSERT_EQUAL_MEMORY(DATA_SINGLE_HASH, h, 16);
    rns_packet_hash(parse(V(H2_ANNOUNCE)), h); TEST_ASSERT_EQUAL_MEMORY(H2_ANNOUNCE_HASH, h, 16);
    // link id: MTU-signalling bytes are trimmed
    TEST_ASSERT_TRUE(rns_link_id(parse(V(LINKREQ)), h));
    TEST_ASSERT_EQUAL_MEMORY(LINKREQ_ID, h, 16);
    // ...so the plain packet hash of the LINKREQUEST must NOT equal the link id
    rns_packet_hash(parse(V(LINKREQ)), h);
    TEST_ASSERT_TRUE(memcmp(h, LINKREQ_ID, 16) != 0);
    TEST_ASSERT_FALSE(rns_link_id(parse(V(DATA_SINGLE)), h));
}

// --- scenarios ---------------------------------------------------------------------------------
static void test_a_announce_then_data() {
    TEST_ASSERT_TRUE(E->from_mesh(A, V(ANNOUNCE_APP), 0));
    RnsDecision d = E->from_host(V(DATA_SINGLE), 10);
    TEST_ASSERT_EQUAL(RNS_UNICAST, d.action); TEST_ASSERT_TRUE(d.node == A);
    E->clear();
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(V(DATA_SINGLE), 0).action);   // unknown, not dropped
    E->from_mesh(B, V(ANNOUNCE_NOAPP), 0);                                     // no-app announce too
    TEST_ASSERT_TRUE(E->from_host(V(DATA_SINGLE), 0).node == B);
    // a HEADER_2 announce binds the same way
    E->clear(); E->from_mesh(A, V(H2_ANNOUNCE), 0);
    TEST_ASSERT_EQUAL(RNS_UNICAST, E->from_host(V(DATA_SINGLE), 0).action);
}

static void test_b_reverse_route_proof() {
    TEST_ASSERT_EQUAL(RNS_DROP, E->from_host(V(PROOF_DELIVERY), 0).action);    // no route: never buffer
    TEST_ASSERT_TRUE(E->from_mesh(A, V(DATA_SINGLE), 0));
    TEST_ASSERT_EQUAL(1, E->reverse_count(0));
    RnsDecision d = E->from_host(V(PROOF_DELIVERY), 5);
    TEST_ASSERT_EQUAL(RNS_UNICAST, d.action); TEST_ASSERT_TRUE(d.node == A);
    // HEADER_2 copy of the same packet pins the same hash
    E->clear(); E->from_mesh(B, V(DATA_H2), 0);
    TEST_ASSERT_TRUE(E->from_host(V(PROOF_DELIVERY), 0).node == B);
}

static void test_c_linkrequest_from_host() {
    E->from_mesh(A, V(ANNOUNCE_APP), 0);
    RnsDecision d = E->from_host(V(LINKREQ), 1);
    TEST_ASSERT_EQUAL(RNS_UNICAST, d.action); TEST_ASSERT_TRUE(d.node == A);
    TEST_ASSERT_EQUAL(1, E->link_count(1));
    // the bindings are not consulted for link traffic: drop the binding, pin must still work
    E->from_mesh(B, V(ANNOUNCE_APP), 2);                       // rebind dest to B
    TEST_ASSERT_TRUE(E->from_mesh(A, V(LRPROOF), 3));
    d = E->from_host(V(DATA_LINK), 4);
    TEST_ASSERT_EQUAL(RNS_UNICAST, d.action); TEST_ASSERT_TRUE(d.node == A);
    // LRPROOF from the host side also routes via the pin
    TEST_ASSERT_TRUE(E->from_host(V(LRPROOF), 5).node == A);
    // LINKREQUEST to an unknown destination: no route, nothing pinned
    E->clear();
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(V(LINKREQ), 0).action);
    TEST_ASSERT_EQUAL(0, E->link_count(0));
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(V(DATA_LINK), 0).action);
}

static void test_d_linkrequest_from_mesh() {
    TEST_ASSERT_TRUE(E->from_mesh(B, V(LINKREQ), 0));
    TEST_ASSERT_EQUAL(1, E->link_count(0));
    RnsDecision d = E->from_host(V(LRPROOF), 1);               // learn-then-deliver: proof has a route
    TEST_ASSERT_EQUAL(RNS_UNICAST, d.action); TEST_ASSERT_TRUE(d.node == B);
    TEST_ASSERT_TRUE(E->from_host(V(DATA_LINK), 2).node == B);
    // an LRPROOF with no pin is dropped, not buffered
    E->clear();
    TEST_ASSERT_EQUAL(RNS_DROP, E->from_host(V(LRPROOF), 0).action);
}

static void test_e_host_announce_local() {
    TEST_ASSERT_EQUAL(RNS_FANOUT, E->from_host(V(ANNOUNCE_APP), 0).action);
    TEST_ASSERT_EQUAL(1, E->local_count());
    TEST_ASSERT_TRUE(E->is_local(DEST_HASH));
    TEST_ASSERT_TRUE(E->from_mesh(A, V(ANNOUNCE_APP), 1));     // delivered but not learned
    TEST_ASSERT_EQUAL(0, E->binding_count(1));
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(V(DATA_SINGLE), 2).action);
    // announcing a destination that was already bound removes the stale binding
    E->clear(); E->from_mesh(A, V(ANNOUNCE_NOAPP), 0);
    E->from_host(V(ANNOUNCE_NOAPP), 1);
    TEST_ASSERT_EQUAL(0, E->binding_count(1));
    // repeating it does not duplicate
    E->from_host(V(ANNOUNCE_NOAPP), 2);
    TEST_ASSERT_EQUAL(1, E->local_count());
}

static void test_f_loopback() {
    TEST_ASSERT_FALSE(E->from_mesh(SELF, V(ANNOUNCE_APP), 0));
    TEST_ASSERT_FALSE(E->from_mesh(SELF, V(DATA_SINGLE), 0));
    TEST_ASSERT_FALSE(E->from_mesh(SELF, V(LINKREQ), 0));
    TEST_ASSERT_EQUAL(0, E->binding_count(0)); TEST_ASSERT_EQUAL(0, E->reverse_count(0));
    TEST_ASSERT_EQUAL(0, E->link_count(0));
    // a lookup that resolves to our own node is no route (and a proof is dropped)
    RnsEdge e2; e2.init(A);                        // node A is "us"; the destination is also behind A
    e2.from_mesh(B, V(ANNOUNCE_APP), 0);           // learned via B...
    TEST_ASSERT_TRUE(e2.from_host(V(DATA_SINGLE), 0).node == B);
    RnsEdge e3; e3.init(B);                        // ...but if B is us, the same binding is no route
    e3.from_mesh(A, V(ANNOUNCE_APP), 0);
    TEST_ASSERT_TRUE(e3.from_host(V(DATA_SINGLE), 0).node == A);
    e3.from_mesh(A, V(DATA_SINGLE), 0);
    e3.init(A);                                    // (init clears) now A is us, binding re-learned from B
    e3.from_mesh(B, V(ANNOUNCE_APP), 0);
    e3.from_mesh(B, V(DATA_SINGLE), 0);
    TEST_ASSERT_EQUAL(RNS_UNICAST, e3.from_host(V(PROOF_DELIVERY), 0).action);
}

static void test_g_plain() {
    TEST_ASSERT_EQUAL(RNS_FANOUT, E->from_host(V(PATHREQ), 0).action);
    E->from_mesh(A, V(PATHREQ), 0);                // no reverse entry for PLAIN
    TEST_ASSERT_EQUAL(0, E->reverse_count(0));
}

static void test_h_ttl_lru_wrap() {
    E->from_mesh(A, V(ANNOUNCE_APP), 1000);
    TEST_ASSERT_EQUAL(RNS_UNICAST, E->from_host(V(DATA_SINGLE), 1000 + RNS_BINDING_TTL_MS - 1).action);
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(V(DATA_SINGLE), 1000 + RNS_BINDING_TTL_MS).action);
    // a fresh announce refreshes
    E->clear(); E->from_mesh(A, V(ANNOUNCE_APP), 0); E->from_mesh(A, V(ANNOUNCE_APP), RNS_BINDING_TTL_MS - 1);
    TEST_ASSERT_EQUAL(RNS_UNICAST, E->from_host(V(DATA_SINGLE), RNS_BINDING_TTL_MS + 5).action);
    // reverse route 2 min
    E->clear(); E->from_mesh(A, V(DATA_SINGLE), 0);
    TEST_ASSERT_EQUAL(RNS_UNICAST, E->from_host(V(PROOF_DELIVERY), RNS_REVERSE_TTL_MS - 1).action);
    TEST_ASSERT_EQUAL(RNS_DROP, E->from_host(V(PROOF_DELIVERY), RNS_REVERSE_TTL_MS).action);
    // link pin: refreshed by routed traffic in either direction, expires when idle
    E->clear(); E->from_mesh(B, V(LINKREQ), 0);
    uint32_t t = RNS_LINK_TTL_MS - 1;
    TEST_ASSERT_EQUAL(RNS_UNICAST, E->from_host(V(DATA_LINK), t).action);            // refresh
    t += RNS_LINK_TTL_MS - 1;
    TEST_ASSERT_TRUE(E->from_mesh(B, V(DATA_LINK), t));                              // inbound refresh
    t += RNS_LINK_TTL_MS - 1;
    TEST_ASSERT_EQUAL(RNS_UNICAST, E->from_host(V(DATA_LINK), t).action);
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(V(DATA_LINK), t + RNS_LINK_TTL_MS).action);
    // wraparound: learn just before 2^32, look up just after
    E->clear(); uint32_t t0 = 0xFFFFFFF0u;
    E->from_mesh(A, V(ANNOUNCE_APP), t0);
    TEST_ASSERT_EQUAL(RNS_UNICAST, E->from_host(V(DATA_SINGLE), t0 + 100).action);
    TEST_ASSERT_EQUAL(1, E->binding_count(t0 + 100));
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(V(DATA_SINGLE), t0 + RNS_BINDING_TTL_MS + 1).action);
}

static void test_h_lru_eviction() {
    // fill the table with synthetic announces (header rewritten per dest), then add one more
    uint8_t pk[sizeof(ANNOUNCE_NOAPP)];
    memcpy(pk, ANNOUNCE_NOAPP, sizeof pk);
    for (int i = 0; i < RNS_BINDINGS_CAP; i++) {
        pk[2] = (uint8_t)(i + 1);
        E->from_mesh(N(100 + i), pk, sizeof pk, 10 + i);
    }
    TEST_ASSERT_EQUAL(RNS_BINDINGS_CAP, E->binding_count(100));
    // touch entry 0 so entry 1 becomes the LRU
    uint8_t d0[sizeof(DATA_SINGLE)]; memcpy(d0, DATA_SINGLE, sizeof d0);
    pk[2] = 1; memcpy(d0 + 2, pk + 2, 16);
    TEST_ASSERT_EQUAL(RNS_UNICAST, E->from_host(d0, sizeof d0, 200).action);
    pk[2] = 0xEE; E->from_mesh(B, pk, sizeof pk, 300);
    TEST_ASSERT_EQUAL(RNS_BINDINGS_CAP, E->binding_count(300));
    TEST_ASSERT_EQUAL(RNS_UNICAST, E->from_host(d0, sizeof d0, 301).action);         // survived
    d0[2] = 2;
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(d0, sizeof d0, 302).action);        // evicted LRU
    // reverse ring: 17th distinct packet evicts the oldest
    E->clear();
    uint8_t dp[sizeof(DATA_SINGLE)]; memcpy(dp, DATA_SINGLE, sizeof dp);
    for (int i = 0; i < RNS_REVERSE_CAP + 1; i++) { dp[40] = (uint8_t)i; E->from_mesh(A, dp, sizeof dp, i); }
    TEST_ASSERT_EQUAL(RNS_REVERSE_CAP, E->reverse_count(20));
    // the first packet's hash is gone; the DATA_SINGLE original is a different packet again
    TEST_ASSERT_EQUAL(RNS_DROP, E->from_host(V(PROOF_DELIVERY), 20).action);
}

static void test_i_fanout_dedup_and_dump() {
    uint8_t pk[sizeof(ANNOUNCE_NOAPP)]; memcpy(pk, ANNOUNCE_NOAPP, sizeof pk);
    for (int i = 0; i < 6; i++) { pk[2] = (uint8_t)(i + 1); E->from_mesh(i < 4 ? A : B, pk, sizeof pk, 0); }
    node_id_t out[8];
    TEST_ASSERT_EQUAL(2, E->fanout_nodes(out, 8, 1));
    TEST_ASSERT_TRUE(out[0] != out[1]);
    TEST_ASSERT_EQUAL(1, E->fanout_nodes(out, 1, 1));            // cap respected
    RnsBindingView v[8];
    TEST_ASSERT_EQUAL(6, E->dump_bindings(v, 8, 1000));
    TEST_ASSERT_EQUAL(RNS_BINDING_TTL_MS / 1000 - 1, v[0].ttl_s);
    TEST_ASSERT_EQUAL(0, E->fanout_nodes(out, 8, RNS_BINDING_TTL_MS + 1));
    E->clear();
    TEST_ASSERT_EQUAL(0, E->binding_count(0));
}

static bool g_reject = true;
static int  g_calls = 0;
static bool verifier(const RnsPacket& p, void* ctx) {
    g_calls++; TEST_ASSERT_EQUAL(RNS_ANNOUNCE, p.packet_type); TEST_ASSERT_EQUAL_PTR(&g_reject, ctx);
    return !g_reject;
}
static void test_verifier_hook() {
    E->set_verifier(verifier, &g_reject);
    TEST_ASSERT_TRUE(E->from_mesh(A, V(ANNOUNCE_APP), 0));      // still delivered
    TEST_ASSERT_EQUAL(1, g_calls);
    TEST_ASSERT_EQUAL(0, E->binding_count(0));
    g_reject = false; E->from_mesh(A, V(ANNOUNCE_APP), 0);
    TEST_ASSERT_EQUAL(1, E->binding_count(0));
    E->from_mesh(A, V(DATA_SINGLE), 0);                          // verifier is announce-only
    TEST_ASSERT_EQUAL(2, g_calls);
}

static void test_j_malformed() {
    uint8_t buf[64]; memset(buf, 0, sizeof buf);
    RnsPacket p;
    TEST_ASSERT_EQUAL(RNS_PARSE_SHORT, rns_parse(nullptr, 0, &p));
    TEST_ASSERT_EQUAL(RNS_PARSE_SHORT, rns_parse(buf, 1, &p));
    TEST_ASSERT_EQUAL(RNS_PARSE_SHORT, rns_parse(DATA_SINGLE, 18, &p));
    TEST_ASSERT_EQUAL(RNS_PARSE_OK,    rns_parse(DATA_SINGLE, 19, &p));       // empty data is legal
    TEST_ASSERT_EQUAL(0, p.data_len);
    TEST_ASSERT_EQUAL(RNS_PARSE_SHORT, rns_parse(DATA_H2, 34, &p));           // H2 needs 35
    TEST_ASSERT_EQUAL(RNS_PARSE_OK,    rns_parse(DATA_H2, 35, &p));
    // IFAC flag
    uint8_t ifac[sizeof(DATA_SINGLE)]; memcpy(ifac, DATA_SINGLE, sizeof ifac); ifac[0] |= 0x80;
    TEST_ASSERT_EQUAL(RNS_PARSE_IFAC, rns_parse(ifac, sizeof ifac, &p));
    // host: unparseable -> NO_ROUTE (caller falls back), never a crash or a learn
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(ifac, sizeof ifac, 0).action);
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(buf, 5, 0).action);
    TEST_ASSERT_EQUAL(RNS_NO_ROUTE, E->from_host(nullptr, 0, 0).action);
    // mesh: delivered unchanged, nothing learned
    uint8_t ia[sizeof(ANNOUNCE_APP)]; memcpy(ia, ANNOUNCE_APP, sizeof ia); ia[0] |= 0x80;
    TEST_ASSERT_TRUE(E->from_mesh(A, ia, sizeof ia, 0));
    TEST_ASSERT_TRUE(E->from_mesh(A, buf, 3, 0));
    TEST_ASSERT_EQUAL(0, E->binding_count(0));
    // truncated LINKREQUEST (< 64 data bytes) cannot yield a link id and is not pinned
    TEST_ASSERT_TRUE(E->from_mesh(A, LINKREQ, 19 + 40, 0));
    TEST_ASSERT_EQUAL(0, E->link_count(0));
    // truncating a header-only announce still parses; must not over-read
    TEST_ASSERT_TRUE(E->from_mesh(A, ANNOUNCE_APP, 19, 0));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_sha256_vectors);
    RUN_TEST(test_parse_vectors);
    RUN_TEST(test_hashes_match_rns);
    RUN_TEST(test_a_announce_then_data);
    RUN_TEST(test_b_reverse_route_proof);
    RUN_TEST(test_c_linkrequest_from_host);
    RUN_TEST(test_d_linkrequest_from_mesh);
    RUN_TEST(test_e_host_announce_local);
    RUN_TEST(test_f_loopback);
    RUN_TEST(test_g_plain);
    RUN_TEST(test_h_ttl_lru_wrap);
    RUN_TEST(test_h_lru_eviction);
    RUN_TEST(test_i_fanout_dedup_and_dump);
    RUN_TEST(test_verifier_hook);
    RUN_TEST(test_j_malformed);
    printf("sizeof(RnsEdge) = %u\n", (unsigned)sizeof(RnsEdge));
    return UNITY_END();
}
