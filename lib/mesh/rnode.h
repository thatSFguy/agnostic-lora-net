// rnode.h — RNode host-protocol responder for the USB KISS mode (header-only,
// portable, host-tested).
//
// Reticulum's RNodeInterface configures a KISS "modem" at start-up and refuses
// to come online unless it answers. This module answers just enough of that
// handshake (verified against RNS 1.6.2 RNodeInterface.py) for an unmodified
// rnsd to accept the node as an RNode:
//
//   host sends                       node must reply (same cmd, KISS frame)
//   DETECT  [0x73]                   DETECT [0x46]            (else "not detected")
//   FW_VERSION [0x00]                FW_VERSION [maj][min]    (RNS needs >= 1.52)
//   PLATFORM [0x00] / MCU [0x00]     one byte each
//   FREQUENCY/BANDWIDTH [u32 BE]     echo   } RNS compares frequency (+-100 Hz),
//   TXPOWER/SF/CR [u8]               echo   } bandwidth, txpower, sf and radio
//   RADIO_STATE [0|1|0xFF=ask]       echo   } state with what it sent, and aborts
//   ST/LT_ALOCK [u16 BE]             echo     on mismatch (CR is not compared)
//   STAT_BAT []                      battery percent, one byte. RNS never asks; the Reticulum
//                                    web client does, and gives up connecting without it.
//
//   node sends, unasked              before each received packet (DATA frame)
//   STAT_RSSI [dBm + 157]            signal of the last radio hop: for a relayed packet
//   STAT_SNR  [dB * 4, signed]       that is the relay, not the packet's origin
//   MESH_HOPS [1..16]                radio hops the packet took: 1 = heard from its origin.
//                                    OURS, not part of the RNode protocol; hosts skip commands
//                                    they do not know. 0xE1 is free in RNode_Firmware, its CE
//                                    fork and RNS 1.6.2, and its low nibble is not 0, which
//                                    would read as packet data of another KISS port.
//
// Radio parameters are SHADOW values only: stored and echoed, never applied —
// the real PHY is the mesh's. Data (cmd 0x00) is reported to the caller, which
// forwards it exactly as plain KISS does. Everything else RNS may send (leave,
// stats, random, framebuffer, ...) is accepted and ignored.
#pragma once

#include <stdint.h>

#include "kiss.h"

namespace mesh {

constexpr uint8_t RN_CMD_DATA = 0x00, RN_CMD_FREQUENCY = 0x01, RN_CMD_BANDWIDTH = 0x02,
                  RN_CMD_TXPOWER = 0x03, RN_CMD_SF = 0x04, RN_CMD_CR = 0x05,
                  RN_CMD_RADIO_STATE = 0x06, RN_CMD_DETECT = 0x08,
                  RN_CMD_ST_ALOCK = 0x0B, RN_CMD_LT_ALOCK = 0x0C, RN_CMD_STAT_BAT = 0x27,
                  RN_CMD_STAT_RSSI = 0x23, RN_CMD_STAT_SNR = 0x24, RN_CMD_MESH_HOPS = 0xE1,
                  RN_CMD_PLATFORM = 0x48, RN_CMD_MCU = 0x49, RN_CMD_FW_VERSION = 0x50;
constexpr uint8_t RN_DETECT_REQ = 0x73, RN_DETECT_RESP = 0x46;
constexpr uint8_t RN_PLATFORM_ESP32 = 0x80, RN_PLATFORM_NRF52 = 0x70;
constexpr uint8_t RN_MCU_ESP32 = 0x81, RN_MCU_NRF52 = 0x71;
constexpr uint8_t RN_FW_MAJ = 1, RN_FW_MIN = 74;     // RNS requires >= 1.52

// Signal of a received packet. ok = false: it did not come off the radio.
struct RxSignal {
    float rssi = 0, snr = 0;
    bool  ok = false;
    uint8_t hops = 0;                                         // radio hops taken, 0 = not known
};

// Radio hops behind a frame that left its origin with `start` and arrives with `ttl`.
inline uint8_t hops_taken(uint8_t start, uint8_t ttl) {
    return (ttl == 0 || ttl > start) ? 0 : (uint8_t)(start - ttl + 1);
}

inline uint8_t rn_clamp_round(float v, int lo, int hi) {
    if (!(v > (float)lo)) return (uint8_t)lo;                 // NaN lands here too
    if (v >= (float)hi)   return (uint8_t)hi;
    return (uint8_t)(int)(v < 0 ? v - 0.5f : v + 0.5f);
}
inline uint8_t rn_rssi_byte(float dbm) { return rn_clamp_round(dbm + 157.0f, 0, 255); }
inline uint8_t rn_snr_byte(float db)   { return rn_clamp_round(db * 4.0f, -128, 127); }   // two's complement

// The signal and hop frames that go ahead of a packet's DATA frame. Returns bytes written:
// 0 if there is no signal to report or `cap` is under RN_SIGNAL_MAX.
constexpr uint16_t RN_SIGNAL_MAX = 15;                        // 3 * (FEND cmd escaped-byte FEND)
inline uint16_t rn_signal_frames(const RxSignal& s, uint8_t* out, uint16_t cap) {
    if (!s.ok || cap < RN_SIGNAL_MAX) return 0;
    const uint8_t r = rn_rssi_byte(s.rssi), q = rn_snr_byte(s.snr);
    uint16_t n = kiss_encode(RN_CMD_STAT_RSSI, &r, 1, out, cap);
    n = (uint16_t)(n + kiss_encode(RN_CMD_STAT_SNR, &q, 1, out + n, (uint16_t)(cap - n)));
    if (s.hops) n = (uint16_t)(n + kiss_encode(RN_CMD_MESH_HOPS, &s.hops, 1, out + n, (uint16_t)(cap - n)));
    return n;
}

struct RNodeReply {
    uint8_t cmd = 0;
    uint8_t data[4] = {0, 0, 0, 0};
    uint8_t len = 0;      // 0 = no reply
};

class RNodeResponder {
public:
    enum Result : uint8_t {
        UNKNOWN,   // not an RNode command: caller applies its legacy KISS rules
        DATA,      // cmd 0x00 with payload: forward frame[1..] to the mesh
        HANDLED,   // consumed; send `reply` if reply.len != 0
    };

    RNodeResponder(uint8_t platform = RN_PLATFORM_NRF52, uint8_t mcu = RN_MCU_NRF52)
        : platform_(platform), mcu_(mcu) {}

    void set_battery(uint8_t pct) { battery_ = pct > 100 ? 100 : pct; }   // 0 = empty or not known

    // frame[0] = cmd, frame[1..len) = payload (as KissDecoder delivers it).
    Result handle(const uint8_t* frame, uint16_t len, RNodeReply* reply) {
        reply->len = 0;
        if (len < 1) return UNKNOWN;
        const uint8_t cmd = frame[0];
        const uint8_t* p = frame + 1;
        const uint16_t n = (uint16_t)(len - 1);
        reply->cmd = cmd;
        switch (cmd) {
        case RN_CMD_DATA:
            return n ? DATA : HANDLED;
        case RN_CMD_DETECT:
            // A detect starts a new host session: the radio is off until the host turns
            // it on again (as on a real RNode), so the caller holds received packets
            // back until the handshake is over.
            if (n >= 1 && p[0] == RN_DETECT_REQ) { state_ = 0; put1(reply, RN_DETECT_RESP); }
            return HANDLED;
        case RN_CMD_FW_VERSION:
            reply->data[0] = RN_FW_MAJ; reply->data[1] = RN_FW_MIN; reply->len = 2;
            return HANDLED;
        case RN_CMD_PLATFORM: put1(reply, platform_); return HANDLED;
        case RN_CMD_MCU:      put1(reply, mcu_);      return HANDLED;
        case RN_CMD_STAT_BAT: put1(reply, battery_);  return HANDLED;
        case RN_CMD_FREQUENCY: if (n == 4) { freq_ = be32(p); echo32(reply, freq_); } return HANDLED;
        case RN_CMD_BANDWIDTH: if (n == 4) { bw_ = be32(p);   echo32(reply, bw_); }   return HANDLED;
        case RN_CMD_TXPOWER:   if (n == 1) { txp_ = p[0]; put1(reply, txp_); }        return HANDLED;
        case RN_CMD_SF:        if (n == 1) { sf_ = p[0];  put1(reply, sf_); }         return HANDLED;
        case RN_CMD_CR:        if (n == 1) { cr_ = p[0];  put1(reply, cr_); }         return HANDLED;
        case RN_CMD_RADIO_STATE:
            if (n == 1 && (p[0] == 0 || p[0] == 1)) state_ = p[0];
            if (n == 1 && (p[0] == 0 || p[0] == 1 || p[0] == 0xFF)) put1(reply, state_);
            return HANDLED;
        case RN_CMD_ST_ALOCK:  if (n == 2) { st_ = (uint16_t)(p[0] << 8 | p[1]); echo16(reply, st_); } return HANDLED;
        case RN_CMD_LT_ALOCK:  if (n == 2) { lt_ = (uint16_t)(p[0] << 8 | p[1]); echo16(reply, lt_); } return HANDLED;
        // Known RNode commands we accept and ignore. Listed so the low-nibble-0
        // ones (0x30 blink, 0x40 random, 0x90 error, ...) are not mistaken for
        // KISS port-N data by the caller.
        case 0x0A: state_ = 0; return HANDLED;      // LEAVE: host is going away
        case 0x07: case 0x0F:
        case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26:
        case 0x28: case 0x29:
        case 0x30: case 0x40: case 0x41: case 0x42: case 0x43: case 0x46:
        case 0x51: case 0x55: case 0x66: case 0x90:
            return HANDLED;
        default:
            return UNKNOWN;
        }
    }

    // shadow state, for tests / diagnostics
    uint32_t freq() const { return freq_; }
    uint32_t bw() const { return bw_; }
    uint8_t  txpower() const { return txp_; }
    uint8_t  sf() const { return sf_; }
    uint8_t  cr() const { return cr_; }
    uint8_t  state() const { return state_; }

private:
    static uint32_t be32(const uint8_t* p) {
        return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    }
    static void put1(RNodeReply* r, uint8_t v) { r->data[0] = v; r->len = 1; }
    static void echo16(RNodeReply* r, uint16_t v) { r->data[0] = (uint8_t)(v >> 8); r->data[1] = (uint8_t)v; r->len = 2; }
    static void echo32(RNodeReply* r, uint32_t v) {
        r->data[0] = (uint8_t)(v >> 24); r->data[1] = (uint8_t)(v >> 16);
        r->data[2] = (uint8_t)(v >> 8);  r->data[3] = (uint8_t)v; r->len = 4;
    }
    uint8_t  platform_, mcu_, battery_ = 0;
    uint32_t freq_ = 0, bw_ = 0;
    uint16_t st_ = 0, lt_ = 0;
    uint8_t  txp_ = 0, sf_ = 0, cr_ = 0, state_ = 0;
};

} // namespace mesh
