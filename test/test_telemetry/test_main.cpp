// Host unit tests for the sparse telemetry codec + cache (lib/mesh/telemetry).
//
//   pio test -e native

#include <unity.h>
#include <initializer_list>
#include "telemetry.h"
#include "board_id.h"

using namespace mesh;

static void test_batt_roundtrip() {
    uint8_t b[8];
    uint16_t n = telem_build_batt(4052, 90, 0, b, sizeof(b));
    TEST_ASSERT_EQUAL_UINT16(4, n);
    TelemMsg m;
    TEST_ASSERT_TRUE(telem_parse(b, n, &m));
    TEST_ASSERT_EQUAL_UINT8(TELEM_BATT, m.kind);
    TEST_ASSERT_EQUAL_UINT16(4052, m.mv);
    TEST_ASSERT_EQUAL_UINT8(90, m.pct_plus1);
}

static void test_query_roundtrip() {
    uint8_t b[32];   // a 16-byte-id QUERY is 17 bytes
    uint16_t n = telem_build_query(nid_from_u32(0x9828F51Bu), b, sizeof(b));
    TEST_ASSERT_EQUAL_UINT16(17, n);
    TelemMsg m;
    TEST_ASSERT_TRUE(telem_parse(b, n, &m));
    TEST_ASSERT_EQUAL_UINT8(TELEM_QUERY, m.kind);
    TEST_ASSERT_TRUE(m.target == nid_from_u32(0x9828F51Bu));
    // target 0 is not a node
    TEST_ASSERT_EQUAL_UINT16(0, telem_build_query(nid_from_u32(0), b, sizeof(b)));
}

static void test_reply_roundtrip() {
    // nbr 0 carries measured RF (snr/rssi); nbr 1 is unmeasured (0/0). flags = companion.
    TelemNbr nbrs[2] = { {nid_from_u32(0xD97EEC3Au), 99, 100, -4, -95},
                         {nid_from_u32(0xB51EEC13u), 87, 0, 0, 0} };
    uint8_t b[128];   // REPLY with two 16-byte-id nbr entries
    uint16_t n = telem_build_reply(4021, 86, 1234, 22, 9, TELEM_FLAG_COMPANION, "0.7.0", "Pixel Node", nbrs, 2, 0, b, sizeof(b));
    TEST_ASSERT_TRUE(n > 0);
    TelemMsg m;
    TEST_ASSERT_TRUE(telem_parse(b, n, &m));
    TEST_ASSERT_EQUAL_STRING("Pixel Node", m.name);   // friendly name round-trips (with a space)
    TEST_ASSERT_EQUAL_UINT8(TELEM_REPLY, m.kind);
    TEST_ASSERT_EQUAL_UINT16(4021, m.mv);
    TEST_ASSERT_EQUAL_UINT8(86, m.pct_plus1);
    TEST_ASSERT_EQUAL_UINT16(1234, m.uptime_min);
    TEST_ASSERT_EQUAL_INT8(22, m.power_dbm);
    TEST_ASSERT_EQUAL_UINT8(9, m.sf);
    TEST_ASSERT_EQUAL_UINT8(TELEM_FLAG_COMPANION, m.flags & TELEM_FLAG_COMPANION); // role flag round-trips
    TEST_ASSERT_EQUAL_STRING("0.7.0", m.fw);
    TEST_ASSERT_EQUAL_UINT8(2, m.n_nbrs);
    TEST_ASSERT_TRUE(m.nbrs[0].id == nid_from_u32(0xD97EEC3Au));
    TEST_ASSERT_EQUAL_UINT8(100, m.nbrs[0].q_tx);
    TEST_ASSERT_EQUAL_INT8(-4, m.nbrs[0].snr);        // per-neighbour SNR survives the round-trip
    TEST_ASSERT_EQUAL_INT16(-95, m.nbrs[0].rssi);     // negative rssi survives (signed i16)
    TEST_ASSERT_TRUE(m.nbrs[1].id == nid_from_u32(0xB51EEC13u));
    TEST_ASSERT_EQUAL_INT8(0, m.nbrs[1].snr);         // unmeasured stays 0
    TEST_ASSERT_EQUAL_INT16(0, m.nbrs[1].rssi);
}

static void test_parse_rejects_malformed() {
    uint8_t junk[3] = { TELEM_REPLY, 0, 0 };
    TelemMsg m;
    TEST_ASSERT_FALSE(telem_parse(junk, sizeof(junk), &m));     // truncated reply
    uint8_t bad[5] = { 99, 0, 0, 0, 0 };
    TEST_ASSERT_FALSE(telem_parse(bad, sizeof(bad), &m));       // unknown kind
    // reply whose nbr count overruns the buffer
    TelemNbr nbrs[1] = { {nid_from_u32(1), 1, 1, 0, 0} };
    uint8_t b[128];
    uint16_t n = telem_build_reply(1, 1, 1, 10, 9, 0, "x", "", nbrs, 1, 0, b, sizeof(b));
    b[n - 22] = 5;                                              // n_nbrs byte (one 21 B entry trails it): claim 5, carry 1
    TEST_ASSERT_FALSE(telem_parse(b, n, &m));
}

// Cells from SixCell (https://github.com/thatSFguy/SixCell), level 13.
static void test_cell_text_and_bytes() {
    struct { uint32_t cell; const char* text; } v[] = {
        {0x80858694u, "G22RD5"}, {0x487604C4u, "91V09H"}, {0x6B12AE64u, "DC9AWS"}, {0xB000076Cu, "P000EV"} };
    char t[CELL_TEXT + 1]; uint8_t b[CELL_BYTES];
    for (auto& c : v) {
        TEST_ASSERT_TRUE(cell_ok(c.cell));
        TEST_ASSERT_EQUAL_STRING(c.text, cell_text(c.cell, t));
        TEST_ASSERT_EQUAL_UINT32(c.cell, cell_parse(c.text));
        cell_write(b, c.cell);
        TEST_ASSERT_EQUAL_UINT32(c.cell, cell_read(b));
    }
    TEST_ASSERT_EQUAL_UINT8(0x80, v[0].cell >> 24);                    // face first: big-endian
    TEST_ASSERT_EQUAL_UINT32(0x80858694u, cell_parse("g22rd5"));
    TEST_ASSERT_EQUAL_STRING("none", cell_text(0, t));
    const char* bad[] = { "", "G22RD", "G22RD55", "G22RD4", "G22RDU", "Z22RD5", "off", "G22 D5" };
    for (auto s : bad) TEST_ASSERT_EQUAL_UINT32(0, cell_parse(s));     // short, long, other level, not base32, no such face
    const uint8_t other[4] = { 0x80, 0x85, 0x86, 0x90 };
    TEST_ASSERT_EQUAL_UINT32(0, cell_read(other));
}

static void test_batt_with_location() {
    uint8_t b[8]; TelemMsg m;
    TEST_ASSERT_EQUAL_UINT16(8, telem_build_batt(4052, 90, 0x80858694u, b, sizeof(b)));
    TEST_ASSERT_TRUE(telem_parse(b, 8, &m));
    TEST_ASSERT_EQUAL_UINT16(4052, m.mv);
    TEST_ASSERT_EQUAL_UINT32(0x80858694u, m.cell);
    TEST_ASSERT_TRUE(telem_parse(b, 4, &m));                           // without one, as before
    TEST_ASSERT_EQUAL_UINT32(0, m.cell);
    TEST_ASSERT_TRUE(telem_parse(b, 7, &m));                           // cut short: battery only
    TEST_ASSERT_EQUAL_UINT32(0, m.cell);
    b[7] = 0;                                                          // not a cell: battery only
    TEST_ASSERT_TRUE(telem_parse(b, 8, &m));
    TEST_ASSERT_EQUAL_UINT16(4052, m.mv);
    TEST_ASSERT_EQUAL_UINT32(0, m.cell);
    TEST_ASSERT_EQUAL_UINT16(0, telem_build_batt(4052, 90, 0x80858694u, b, 7));
}

static void test_reply_with_location_and_room() {
    TelemNbr nbrs[TELEM_NBR_MAX];
    for (uint8_t i = 0; i < TELEM_NBR_MAX; i++) nbrs[i] = { nid_from_u32(i + 1u), 90, 80, 5, -90 };
    const char* fw = "0.18.0-79-gabcdef"; const char* name = "a name of 20 letters";
    const uint16_t frame = 255 - 41;                                   // MAX_PAYLOAD - HEADER_BYTES
    TEST_ASSERT_EQUAL_UINT8(8, telem_reply_room(fw, name, 0, frame));
    TEST_ASSERT_EQUAL_UINT8(7, telem_reply_room(fw, name, 0x80858694u, frame));
    TEST_ASSERT_EQUAL_UINT8(TELEM_NBR_MAX, telem_reply_room(fw, name, 0, 1000));
    TEST_ASSERT_EQUAL_UINT8(0, telem_reply_room(fw, name, 0, 20));
    uint8_t b[255]; TelemMsg m;
    for (uint32_t cell : { 0u, 0x80858694u }) {
        uint8_t k = telem_reply_room(fw, name, cell, frame);
        uint16_t n = telem_build_reply(1, 1, 1, 10, 9, 0, fw, name, nbrs, k, cell, b, frame);
        TEST_ASSERT_TRUE(n > 0);
        TEST_ASSERT_EQUAL_UINT16(0, telem_build_reply(1, 1, 1, 10, 9, 0, fw, name, nbrs, (uint8_t)(k + 1), cell, b, frame));
        TEST_ASSERT_TRUE(telem_parse(b, n, &m));
        TEST_ASSERT_EQUAL_UINT8(k, m.n_nbrs);
        TEST_ASSERT_EQUAL_UINT32(cell, m.cell);
    }
}

static void test_reply_with_settings() {
    TelemNbr nbrs[TELEM_NBR_MAX];
    for (uint8_t i = 0; i < TELEM_NBR_MAX; i++) nbrs[i] = { nid_from_u32(i + 1u), 90, 80, 5, -90 };
    const char* fw = "0.19.0-6-gabcdef"; const char* name = "a name of 20 letters";
    const uint16_t frame = 255 - 41;
    TelemSettings set; set.cut_mv = 3300; set.resume_mv = 3600; set.beacon_s = 120; set.sleep = true;
    set.board = BOARD_WHY_2025BADGE_ESP32C6;
    uint8_t b[255]; TelemMsg m;
    for (uint32_t cell : { 0u, 0x80858694u }) {
        uint8_t k = telem_reply_room(fw, name, cell, frame, true);
        TEST_ASSERT_TRUE(k <= telem_reply_room(fw, name, cell, frame));
        uint16_t n = telem_build_reply(1, 1, 1, 10, 9, 0, fw, name, nbrs, k, cell, &set, b, frame);
        TEST_ASSERT_TRUE(n > 0);
        TEST_ASSERT_EQUAL_UINT16(0, telem_build_reply(1, 1, 1, 10, 9, 0, fw, name, nbrs, (uint8_t)(k + 1), cell, &set, b, frame));
        TEST_ASSERT_TRUE(telem_parse(b, n, &m));
        TEST_ASSERT_EQUAL_UINT8(k, m.n_nbrs);
        TEST_ASSERT_EQUAL_UINT32(cell, m.cell);
        TEST_ASSERT_TRUE(m.has_settings);
        TEST_ASSERT_EQUAL_UINT16(3300, m.cut_mv);
        TEST_ASSERT_EQUAL_UINT16(3600, m.resume_mv);
        TEST_ASSERT_EQUAL_UINT16(120, m.beacon_s);
        TEST_ASSERT_TRUE(m.sleep);
        TEST_ASSERT_EQUAL_UINT8(BOARD_WHY_2025BADGE_ESP32C6, m.board);
        // firmware from before the board byte: its settings, and no board
        n = (uint16_t)(n - TELEM_BOARD_BYTES);
        TEST_ASSERT_TRUE(telem_parse(b, n, &m));
        TEST_ASSERT_TRUE(m.has_settings);
        TEST_ASSERT_TRUE(m.sleep);
        TEST_ASSERT_EQUAL_UINT8(BOARD_UNKNOWN, m.board);
        // a reader of the layout before: the cell, the settings after it ignored
        TEST_ASSERT_TRUE(telem_parse(b, (uint16_t)(n - TELEM_SETTINGS_BYTES), &m));
        TEST_ASSERT_FALSE(m.has_settings);
        TEST_ASSERT_EQUAL_UINT32(cell, m.cell);
    }
    // no settings given: as before, and the reader says so
    uint16_t n = telem_build_reply(1, 1, 1, 10, 9, 0, "x", "", nbrs, 1, 0, nullptr, b, sizeof(b));
    TEST_ASSERT_TRUE(telem_parse(b, n, &m));
    TEST_ASSERT_FALSE(m.has_settings);
    // all off
    TelemSettings off;
    n = telem_build_reply(1, 1, 1, 10, 9, 0, "x", "", nbrs, 1, 0, &off, b, sizeof(b));
    TEST_ASSERT_TRUE(telem_parse(b, n, &m));
    TEST_ASSERT_TRUE(m.has_settings);
    TEST_ASSERT_EQUAL_UINT16(0, m.cut_mv);
    TEST_ASSERT_FALSE(m.sleep);
}

static void test_board_names() {
    TEST_ASSERT_NULL(board_name(BOARD_UNKNOWN));
    TEST_ASSERT_NULL(board_name(BOARD_COUNT));
    TEST_ASSERT_NULL(board_name(255));
    for (uint8_t i = 1; i < BOARD_COUNT; i++) {
        TEST_ASSERT_NOT_NULL(board_name(i));
        TEST_ASSERT_TRUE(strlen(board_name(i)) <= 32);          // fits the [set] line
        for (uint8_t k = 1; k < i; k++) TEST_ASSERT_TRUE(strcmp(board_name(i), board_name(k)) != 0);
    }
    TEST_ASSERT_EQUAL_STRING("generic-promicro-nrf52840", board_name(2));   // numbers are on the air: fixed
    TEST_ASSERT_EQUAL_STRING("why-2025badge-esp32c6", board_name(13));
    TEST_ASSERT_EQUAL_STRING("lilygo-tdeck-esp32s3", board_name(14));
}

static void test_cache_upsert_and_eviction() {
    TelemCache c;
    c.upsert(nid_from_u32(0xAAAA0001u), 4000, 81, 0, 1000);
    c.upsert(nid_from_u32(0xAAAA0001u), 3900, 71, 0, 2000);          // refresh, not duplicate
    TelemCache::View v[TELEM_CACHE_CAP + 2];
    TEST_ASSERT_EQUAL_UINT16(1, c.snapshot(v, TELEM_CACHE_CAP, 3000));
    TEST_ASSERT_EQUAL_UINT16(3900, v[0].mv);
    TEST_ASSERT_EQUAL_UINT32(1000, v[0].age_ms);
    c.upsert(nid_from_u32(0xAAAA0001u), 3900, 71, 0x80858694u, 2000);
    c.snapshot(v, TELEM_CACHE_CAP, 3000);
    TEST_ASSERT_EQUAL_UINT32(0x80858694u, v[0].cell);
    c.upsert(nid_from_u32(0xAAAA0001u), 3900, 71, 0, 2000);       // the node removed its location
    c.snapshot(v, TELEM_CACHE_CAP, 3000);
    TEST_ASSERT_EQUAL_UINT32(0, v[0].cell);
    // fill beyond capacity: the stalest entry is evicted
    for (uint32_t i = 0; i < TELEM_CACHE_CAP + 1; i++)
        c.upsert(nid_from_u32(0xBBBB0000u + i), 3700, 51, 0, 10000 + i);
    uint16_t n = c.snapshot(v, TELEM_CACHE_CAP + 2, 20000);
    TEST_ASSERT_EQUAL_UINT16(TELEM_CACHE_CAP, n);
    for (uint16_t i = 0; i < n; i++)
        TEST_ASSERT_FALSE(v[i].origin == nid_from_u32(0xAAAA0001u));  // oldest (refreshed at 2000) evicted
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_batt_roundtrip);
    RUN_TEST(test_cell_text_and_bytes);
    RUN_TEST(test_batt_with_location);
    RUN_TEST(test_reply_with_location_and_room);
    RUN_TEST(test_reply_with_settings);
    RUN_TEST(test_board_names);
    RUN_TEST(test_query_roundtrip);
    RUN_TEST(test_reply_roundtrip);
    RUN_TEST(test_parse_rejects_malformed);
    RUN_TEST(test_cache_upsert_and_eviction);
    return UNITY_END();
}
