// control.h — the Tier-1 signed control plane (write path), power-first slice.
//
// READS are open (telemetry.h — the air is already public); WRITES require an
// Ed25519 signature from the network controller. Node ids authenticate nothing
// (FICR-derived, collidable): the signature + a persisted monotonic counter are
// the entire trust model. No unsigned message may ever change node state.
//
// Wire layout (LE) inside a PKT_CONTROL payload (v2: 16-byte node ids):
//   COMMAND: u8 ver=2 | u8 cmd | id[16] target | i8 arg | u32 counter | sig[64]
//     cmd 1 = POWER   (arg = TX dBm to apply)
//     cmd 2 = CONFIRM (arg = the dBm being confirmed — disarms the revert)
//   signature: Ed25519 over "AGN-CTRL-1" || the 23 unsigned bytes (domain-tagged
//   so a control signature can never be confused with any future signed thing).
//
//   ACK (UNSIGNED, success-only): u8 ver=2 | u8 cmd|0x80 | id[16] origin | i8 applied
//                                 | u8 provisional | u32 counter
//   Nodes hold no keypair, so ACKs are informational: they can be forged, but a
//   forged "success" only lies to a UI — it cannot change state. Failures are
//   logged locally and NEVER acked (an auth-failure oracle helps only attackers).
//
// Replay protection: the controller signs a strictly-increasing counter; each
// node persists the highest accepted value and rejects anything not above it.
// The dead-man rail (power DECREASES revert in 60 s unless CONFIRMed) lives in
// the firmware, not here — this module is pure codec + crypto.
#pragma once

#include <stdint.h>
#include "mesh_types.h"

namespace mesh {

enum CtrlCmd : uint8_t { CTRL_POWER = 1, CTRL_CONFIRM = 2, CTRL_BLOCK = 3, CTRL_UNBLOCK = 4,
                         CTRL_BLE = 5,      // CTRL_BLE: arg 1=enable advertising, 0=disable
                         CTRL_RETUNE = 6,   // CTRL_RETUNE: cfg[13] = PHY to apply (see below)
                         CTRL_SET = 7 };    // CTRL_SET: one persisted setting, key + 32-byte value

// CTRL_SET keys. The value field is always 32 bytes, zero-padded; integers are little-endian.
enum CtrlSetKey : uint8_t {
    CTRL_SET_REBOOT  = 1,   // value ignored: reboot after the ACK has gone out
    CTRL_SET_NAME    = 2,   // UTF-8 name, NUL-padded (all zero = clear)
    CTRL_SET_BEACON  = 3,   // u16 seconds, 5..600; 0 = automatic
    // 4 was a "mobile" flag: retired, refused like any unknown key. Do not reuse.
    CTRL_SET_SLEEP   = 5,   // u8 0/1: MCU sleeps between radio events
    CTRL_SET_LOWBATT = 6,   // u16 cut-off mV | u16 resume mV; cut-off 0 = disabled
    CTRL_SET_CTRLKEY = 7,   // 32-byte Ed25519 public key that replaces the controller key
    CTRL_SET_FW      = 8,   // firmware manifest: u32 image size | blake2b-224 of the image (28 bytes)
    CTRL_SET_FWGO    = 9,   // install the staged image with this blake2b-224 (28 bytes), then restart
    CTRL_SET_LOC     = 10,  // location: 4 bytes, a map cell (cell.h); all zero = none
};
constexpr uint16_t CTRL_SET_VAL = 32;

enum CtrlVerdict : uint8_t { CTRL_OK = 0, CTRL_MALFORMED, CTRL_BAD_SIG, CTRL_REPLAY };

constexpr uint8_t  CTRL_VER       = 2;   // v2: 16-byte node ids (was 4-byte in v1)
// POWER/CONFIRM/BLE unsigned header: ver|cmd|target(16)|arg|counter = 23 bytes.
// BLOCK/UNBLOCK insert a 16-byte `aux` (the victim id) before the counter -> 39 bytes.
// RETUNE inserts a 13-byte PHY config blob before the counter -> 35 bytes. Branch on cmd.
constexpr uint16_t CTRL_MSG_BYTES = 23 + 64;   // POWER/CONFIRM/BLE: unsigned + signature
constexpr uint16_t CTRL_BLK_BYTES = 39 + 64;   // BLOCK/UNBLOCK: + 16-byte victim id
// RETUNE PHY blob (LE): freq_hz(u32) | bw_hz(u32) | sf(u8) | cr(u8) | sync(u8) | preamble(u16).
// PHY only — TX power stays under CTRL_POWER (and its dead-man rail), never touched by RETUNE.
constexpr uint16_t CTRL_RETUNE_CFG = 13;
constexpr uint16_t CTRL_RTN_BYTES = 22 + CTRL_RETUNE_CFG + 64;   // ver|cmd|target(16)|cfg(13)|counter(4)+sig = 99
// SET: ver|cmd|target(16)|key(1)|value(32)|counter(4) = 55 unsigned bytes, + signature = 119.
constexpr uint16_t CTRL_SET_BYTES = 19 + CTRL_SET_VAL + 4 + 64;
constexpr uint16_t CTRL_MAX_BYTES = CTRL_SET_BYTES;   // largest command; size any buffer with this
constexpr uint16_t CTRL_ACK_BYTES = 24;        // ver|cmd|origin(16)|applied|provisional|counter

struct CtrlMsg {
    uint8_t   cmd     = 0;
    node_id_t target  = {};    // recipient: the node that applies the command
    int8_t    arg     = 0;     // POWER: dBm. BLOCK: TTL minutes (0 = firmware default)
    node_id_t aux     = {};    // BLOCK/UNBLOCK: the victim id to block/unblock (else 0)
    uint32_t  counter = 0;
    uint8_t   cfg[CTRL_RETUNE_CFG] = {};   // RETUNE: the PHY blob (opaque to the codec)
    uint8_t   key = 0;                     // SET: which setting (CtrlSetKey)
    uint8_t   val[CTRL_SET_VAL] = {};      // SET: its value
};

struct CtrlAck {
    uint8_t   cmd         = 0;     // original cmd (high bit stripped)
    node_id_t origin      = {};
    int8_t    applied     = 0;
    uint8_t   provisional = 0;     // 1 = will revert unless confirmed
    uint32_t  counter     = 0;
};

// Build a signed POWER/CONFIRM command (11-byte layout). `seckey` is the 64-byte
// Ed25519 secret key (monocypher layout). Returns bytes written, or 0 on bad args/cap.
uint16_t ctrl_build(uint8_t cmd, node_id_t target, int8_t arg, uint32_t counter,
                    const uint8_t seckey[64], uint8_t* out, uint16_t cap);

// Build a signed BLOCK/UNBLOCK command (15-byte layout). `target` is the recipient that
// will apply the block; `victim` is the link/node it should drop; `ttl_min` (BLOCK only)
// is the auto-expiry the node enforces unless renewed (0 = firmware default). Returns
// bytes written (CTRL_BLK_BYTES), or 0 on bad args/cap.
uint16_t ctrl_build_block(uint8_t cmd, node_id_t target, node_id_t victim, int8_t ttl_min,
                          uint32_t counter, const uint8_t seckey[64], uint8_t* out, uint16_t cap);

// Build a signed RETUNE command. `cfg` is the CTRL_RETUNE_CFG-byte PHY blob (freq/bw/sf/
// cr/sync/preamble, LE — opaque here; the firmware packs/unpacks it). Returns CTRL_RTN_BYTES
// or 0 on bad args/cap.
uint16_t ctrl_build_retune(node_id_t target, const uint8_t cfg[CTRL_RETUNE_CFG],
                           uint32_t counter, const uint8_t seckey[64], uint8_t* out, uint16_t cap);

// Build a signed SET command: `key` is a CtrlSetKey, `val` its 32-byte zero-padded value.
// Returns CTRL_SET_BYTES or 0 on bad args/cap.
uint16_t ctrl_build_set(node_id_t target, uint8_t key, const uint8_t val[CTRL_SET_VAL],
                        uint32_t counter, const uint8_t seckey[64], uint8_t* out, uint16_t cap);

// Parse + verify a command against `pubkey` and the replay floor `min_counter`
// (accepts only counter > min_counter). On CTRL_OK, `out` is filled.
CtrlVerdict ctrl_verify(const uint8_t* msg, uint16_t len, const uint8_t pubkey[32],
                        uint32_t min_counter, CtrlMsg* out);

// Is this payload a control ACK (vs a command)?
bool ctrl_is_ack(const uint8_t* msg, uint16_t len);

uint16_t ctrl_build_ack(uint8_t cmd, node_id_t origin, int8_t applied,
                        uint8_t provisional, uint32_t counter,
                        uint8_t* out, uint16_t cap);
bool     ctrl_parse_ack(const uint8_t* msg, uint16_t len, CtrlAck* out);

} // namespace mesh
