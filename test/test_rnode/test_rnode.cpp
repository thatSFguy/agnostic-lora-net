// Host unit tests for the RNode host-protocol responder (lib/mesh/rnode.h).
//
//   pio test -e native

#include <unity.h>
#include <string.h>
#include "kiss.h"
#include "rnode.h"

using namespace mesh;

static RNodeResponder::Result run(RNodeResponder& r, RNodeReply& rep, uint8_t cmd,
                                  const uint8_t* pl = nullptr, uint16_t n = 0) {
    uint8_t f[16]; f[0] = cmd; if (n) memcpy(f + 1, pl, n);
    return r.handle(f, (uint16_t)(n + 1), &rep);
}

void setUp() {}
void tearDown() {}

static void test_detect() {
    RNodeResponder r; RNodeReply rep;
    uint8_t q = RN_DETECT_REQ;
    TEST_ASSERT_EQUAL(RNodeResponder::HANDLED, run(r, rep, RN_CMD_DETECT, &q, 1));
    TEST_ASSERT_EQUAL_UINT8(RN_CMD_DETECT, rep.cmd);
    TEST_ASSERT_EQUAL_UINT8(1, rep.len);
    TEST_ASSERT_EQUAL_UINT8(RN_DETECT_RESP, rep.data[0]);
    uint8_t bad = 0x00;                       // wrong magic: no reply
    run(r, rep, RN_CMD_DETECT, &bad, 1);
    TEST_ASSERT_EQUAL_UINT8(0, rep.len);
    run(r, rep, RN_CMD_DETECT);               // no payload: no reply
    TEST_ASSERT_EQUAL_UINT8(0, rep.len);
}

// A detect or a leave ends the previous host session: radio state back to off, so the
// firmware holds received packets until the new host has finished its handshake.
static void test_detect_and_leave_reset_radio_state() {
    RNodeResponder r; RNodeReply rep;
    uint8_t on = 1, q = RN_DETECT_REQ;
    run(r, rep, RN_CMD_RADIO_STATE, &on, 1);
    TEST_ASSERT_EQUAL_UINT8(1, r.state());
    run(r, rep, RN_CMD_DETECT, &q, 1);
    TEST_ASSERT_EQUAL_UINT8(0, r.state());
    run(r, rep, RN_CMD_RADIO_STATE, &on, 1);
    TEST_ASSERT_EQUAL(RNodeResponder::HANDLED, run(r, rep, 0x0A));
    TEST_ASSERT_EQUAL_UINT8(0, rep.len);
    TEST_ASSERT_EQUAL_UINT8(0, r.state());
}


static void test_fw_platform_mcu() {
    RNodeResponder r; RNodeReply rep; uint8_t z = 0;
    run(r, rep, RN_CMD_FW_VERSION, &z, 1);
    TEST_ASSERT_EQUAL_UINT8(2, rep.len);
    TEST_ASSERT_TRUE(rep.data[0] > 1 || (rep.data[0] == 1 && rep.data[1] >= 52));  // RNS minimum
    run(r, rep, RN_CMD_PLATFORM, &z, 1);
    TEST_ASSERT_EQUAL_UINT8(RN_PLATFORM_NRF52, rep.data[0]);
    run(r, rep, RN_CMD_MCU, &z, 1);
    TEST_ASSERT_EQUAL_UINT8(RN_MCU_NRF52, rep.data[0]);
    RNodeResponder e(RN_PLATFORM_ESP32, RN_MCU_ESP32);
    run(e, rep, RN_CMD_PLATFORM, &z, 1);
    TEST_ASSERT_EQUAL_UINT8(RN_PLATFORM_ESP32, rep.data[0]);
}

static void test_param_echo() {
    RNodeResponder r; RNodeReply rep;
    uint8_t f[4] = { 0x36, 0xC0, 0xC0, 0xC0 };       // 918.? MHz-ish, bytes incl. FEND values
    run(r, rep, RN_CMD_FREQUENCY, f, 4);
    TEST_ASSERT_EQUAL_UINT8(4, rep.len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, rep.data, 4);
    TEST_ASSERT_EQUAL_UINT32(0x36C0C0C0u, r.freq());
    uint8_t bw[4] = { 0x00, 0x03, 0xD0, 0x90 };      // 250000
    run(r, rep, RN_CMD_BANDWIDTH, bw, 4);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(bw, rep.data, 4);
    TEST_ASSERT_EQUAL_UINT32(250000u, r.bw());
    uint8_t v = 17;
    run(r, rep, RN_CMD_TXPOWER, &v, 1); TEST_ASSERT_EQUAL_UINT8(17, rep.data[0]); TEST_ASSERT_EQUAL_UINT8(1, rep.len);
    v = 9;
    run(r, rep, RN_CMD_SF, &v, 1);      TEST_ASSERT_EQUAL_UINT8(9, rep.data[0]);  TEST_ASSERT_EQUAL_UINT8(9, r.sf());
    v = 5;
    run(r, rep, RN_CMD_CR, &v, 1);      TEST_ASSERT_EQUAL_UINT8(5, rep.data[0]);  TEST_ASSERT_EQUAL_UINT8(5, r.cr());
    uint8_t al[2] = { 0x03, 0xE8 };
    run(r, rep, RN_CMD_ST_ALOCK, al, 2); TEST_ASSERT_EQUAL_UINT8_ARRAY(al, rep.data, 2); TEST_ASSERT_EQUAL_UINT8(2, rep.len);
    run(r, rep, RN_CMD_LT_ALOCK, al, 2); TEST_ASSERT_EQUAL_UINT8_ARRAY(al, rep.data, 2);
}

static void test_radio_state() {
    RNodeResponder r; RNodeReply rep; uint8_t v = 1;
    run(r, rep, RN_CMD_RADIO_STATE, &v, 1);
    TEST_ASSERT_EQUAL_UINT8(1, rep.data[0]); TEST_ASSERT_EQUAL_UINT8(1, r.state());
    v = 0xFF;                                         // ask: reports, does not change
    run(r, rep, RN_CMD_RADIO_STATE, &v, 1);
    TEST_ASSERT_EQUAL_UINT8(1, rep.data[0]); TEST_ASSERT_EQUAL_UINT8(1, r.state());
    v = 0;
    run(r, rep, RN_CMD_RADIO_STATE, &v, 1);
    TEST_ASSERT_EQUAL_UINT8(0, rep.data[0]); TEST_ASSERT_EQUAL_UINT8(0, r.state());
    v = 7;                                            // junk: no change, no reply
    run(r, rep, RN_CMD_RADIO_STATE, &v, 1);
    TEST_ASSERT_EQUAL_UINT8(0, rep.len); TEST_ASSERT_EQUAL_UINT8(0, r.state());
}

static void test_data_passthrough() {
    RNodeResponder r; RNodeReply rep; uint8_t pl[3] = { 1, 2, 3 };
    TEST_ASSERT_EQUAL(RNodeResponder::DATA, run(r, rep, RN_CMD_DATA, pl, 3));
    TEST_ASSERT_EQUAL_UINT8(0, rep.len);
    TEST_ASSERT_EQUAL(RNodeResponder::HANDLED, run(r, rep, RN_CMD_DATA));   // empty data: dropped
}

static void test_unknown_and_ignored() {
    RNodeResponder r; RNodeReply rep; uint8_t z = 0;
    TEST_ASSERT_EQUAL(RNodeResponder::UNKNOWN, run(r, rep, 0x10, &z, 1));   // KISS port-1 data: caller's call
    TEST_ASSERT_EQUAL(RNodeResponder::UNKNOWN, run(r, rep, 0x77, &z, 1));
    TEST_ASSERT_EQUAL_UINT8(0, rep.len);
    const uint8_t ign[] = { 0x0A, 0x0F, 0x21, 0x23, 0x24, 0x30, 0x40, 0x42, 0x43, 0x55, 0x66, 0x90 };
    for (unsigned i = 0; i < sizeof(ign); i++) {
        TEST_ASSERT_EQUAL(RNodeResponder::HANDLED, run(r, rep, ign[i], &z, 1));
        TEST_ASSERT_EQUAL_UINT8(0, rep.len);
    }
    TEST_ASSERT_EQUAL(RNodeResponder::UNKNOWN, r.handle(&z, 0, &rep));      // empty frame
}

static void test_malformed() {
    RNodeResponder r; RNodeReply rep; uint8_t b[4] = { 1, 2, 3, 4 };
    run(r, rep, RN_CMD_FREQUENCY, b, 3);              // short
    TEST_ASSERT_EQUAL_UINT8(0, rep.len); TEST_ASSERT_EQUAL_UINT32(0, r.freq());
    run(r, rep, RN_CMD_BANDWIDTH);                    // none
    TEST_ASSERT_EQUAL_UINT8(0, rep.len);
    run(r, rep, RN_CMD_SF, b, 2);                     // long
    TEST_ASSERT_EQUAL_UINT8(0, rep.len); TEST_ASSERT_EQUAL_UINT8(0, r.sf());
    run(r, rep, RN_CMD_ST_ALOCK, b, 1);
    TEST_ASSERT_EQUAL_UINT8(0, rep.len);
}

// Full path: RNS's startup bytes through the KISS decoder into the responder.
static void test_rns_startup_stream() {
    const uint8_t in[] = { 0xC0,0x08,0x73,0xC0, 0x50,0x00,0xC0, 0x48,0x00,0xC0, 0x49,0x00,0xC0,   // detect(): single FENDs
                           0xC0,0x01,0x36,0xDB,0xDC,0x00,0x00,0xC0 };   // freq with an escaped FEND byte
    KissDecoder d; RNodeResponder r; RNodeReply rep; int replies = 0;
    for (unsigned i = 0; i < sizeof(in); i++)
        if (d.feed(in[i])) { r.handle(d.frame(), d.len(), &rep); if (rep.len) replies++; }
    TEST_ASSERT_EQUAL(5, replies);
    TEST_ASSERT_EQUAL_UINT32(0x36C00000u, r.freq());
}

// What the Reticulum web client (js/rnode.js) asks on connect, in order. It waits for every
// answer and gives up after 10 s without one, so each must come, with the length it needs.
static void test_web_client_connect() {
    RNodeResponder r; RNodeReply rep; r.set_battery(80);
    struct { uint8_t cmd; uint8_t data[4]; uint8_t n, want; } ask[] = {
        { RN_CMD_DETECT, {0x73}, 1, 1 }, { RN_CMD_FW_VERSION, {0}, 1, 2 }, { RN_CMD_STAT_BAT, {}, 0, 1 },
        { RN_CMD_FREQUENCY, {0x36,0x0A,0x01,0x40}, 4, 4 }, { RN_CMD_BANDWIDTH, {0,0,0xF4,0x24}, 4, 4 },
        { RN_CMD_SF, {7}, 1, 1 }, { RN_CMD_CR, {5}, 1, 1 }, { RN_CMD_TXPOWER, {14}, 1, 1 }, { RN_CMD_RADIO_STATE, {1}, 1, 1 } };
    for (auto& a : ask) {
        TEST_ASSERT_EQUAL(RNodeResponder::HANDLED, run(r, rep, a.cmd, a.data, a.n));
        TEST_ASSERT_EQUAL_UINT8(a.cmd, rep.cmd); TEST_ASSERT_EQUAL_UINT8(a.want, rep.len);
        if (a.cmd == RN_CMD_STAT_BAT) TEST_ASSERT_EQUAL_UINT8(80, rep.data[0]);
    }
    TEST_ASSERT_EQUAL_UINT8(1, r.state());
    r.set_battery(255); run(r, rep, RN_CMD_STAT_BAT); TEST_ASSERT_EQUAL_UINT8(100, rep.data[0]);
}

// The signal frames in front of a packet, read back the way RNS and the phone app do.
static void test_signal_frames() {
    TEST_ASSERT_EQUAL_UINT8(157 - 92, rn_rssi_byte(-92.0f));
    TEST_ASSERT_EQUAL_UINT8(157 - 93, rn_rssi_byte(-92.6f));
    TEST_ASSERT_EQUAL_UINT8(0, rn_rssi_byte(-200.0f)); TEST_ASSERT_EQUAL_UINT8(255, rn_rssi_byte(200.0f));
    TEST_ASSERT_EQUAL_INT8(47, (int8_t)rn_snr_byte(11.75f));
    TEST_ASSERT_EQUAL_INT8(-30, (int8_t)rn_snr_byte(-7.5f));
    TEST_ASSERT_EQUAL_INT8(-128, (int8_t)rn_snr_byte(-99.0f)); TEST_ASSERT_EQUAL_INT8(127, (int8_t)rn_snr_byte(99.0f));
    TEST_ASSERT_EQUAL_UINT8(0, rn_rssi_byte(0.0f / 0.0f * 1.0f));

    uint8_t out[RN_SIGNAL_MAX + 16]; RxSignal s; s.hops = 3;
    TEST_ASSERT_EQUAL_UINT16(0, rn_signal_frames(s, out, sizeof(out)));          // not off the radio
    s.ok = true; s.rssi = -101.0f;
    TEST_ASSERT_EQUAL_UINT16(0, rn_signal_frames(s, out, RN_SIGNAL_MAX - 1));
    // Every SNR the radio can report, among them the two that need escaping
    // (-16 dB = 0xC0, -9.25 dB = 0xDB), followed by a data frame.
    for (int q = -128; q <= 127; q++) {
        s.snr = q / 4.0f;
        uint16_t n = rn_signal_frames(s, out, RN_SIGNAL_MAX);
        TEST_ASSERT_TRUE(n >= 12 && n <= RN_SIGNAL_MAX);
        const uint8_t pkt[2] = { 0xC0, 0x55 };
        n = (uint16_t)(n + kiss_encode(0, pkt, 2, out + n, (uint16_t)(sizeof(out) - n)));
        KissDecoder d; int got = 0;
        for (uint16_t i = 0; i < n; i++) if (d.feed(out[i])) {
            if (got == 0) { TEST_ASSERT_EQUAL_HEX8(0x23, d.frame()[0]); TEST_ASSERT_EQUAL(-101, (int)d.frame()[1] - 157); }
            if (got == 1) { TEST_ASSERT_EQUAL_HEX8(0x24, d.frame()[0]); TEST_ASSERT_EQUAL(q, (int)(int8_t)d.frame()[1]); }
            if (got == 2) { TEST_ASSERT_EQUAL_HEX8(0xE1, d.frame()[0]); TEST_ASSERT_EQUAL_UINT8(3, d.frame()[1]); }
            if (got == 3) { TEST_ASSERT_EQUAL_HEX8(0x00, d.frame()[0]); TEST_ASSERT_EQUAL_UINT16(3, d.len()); }
            if (got < 3) TEST_ASSERT_EQUAL_UINT16(2, d.len());
            got++;
        }
        TEST_ASSERT_EQUAL(4, got);
    }
    s.hops = 0; s.snr = 1.0f;                                                    // not known: no hop frame
    TEST_ASSERT_EQUAL_UINT16(8, rn_signal_frames(s, out, sizeof(out)));
    // The command must not read as a KISS data port, nor be one the host acts on.
    TEST_ASSERT_NOT_EQUAL(0, RN_CMD_MESH_HOPS & 0x0F);
}

static void test_hops_taken() {
    TEST_ASSERT_EQUAL_UINT8(1, hops_taken(16, 16));          // heard from the origin
    TEST_ASSERT_EQUAL_UINT8(3, hops_taken(16, 14));          // two relays
    TEST_ASSERT_EQUAL_UINT8(16, hops_taken(16, 1));
    TEST_ASSERT_EQUAL_UINT8(0, hops_taken(16, 0)); TEST_ASSERT_EQUAL_UINT8(0, hops_taken(16, 17));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_detect); RUN_TEST(test_detect_and_leave_reset_radio_state); RUN_TEST(test_fw_platform_mcu); RUN_TEST(test_param_echo);
    RUN_TEST(test_radio_state); RUN_TEST(test_data_passthrough);
    RUN_TEST(test_unknown_and_ignored); RUN_TEST(test_malformed); RUN_TEST(test_rns_startup_stream);
    RUN_TEST(test_web_client_connect); RUN_TEST(test_signal_frames); RUN_TEST(test_hops_taken);
    return UNITY_END();
}
