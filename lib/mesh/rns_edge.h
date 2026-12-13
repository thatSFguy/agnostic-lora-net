// rns_edge.h — edge-node adapter: reads just enough of a Reticulum (RNS) packet to route
// it over the unicast-only mesh. Sits at the node a client (USB KISS / BLE) is attached to;
// forwarding nodes never see it. Nothing is decrypted. Host-testable, no Arduino, no heap.
//
// It moves the client-side rules of docs/INTEGRATING-AGNOSTIC-LORA-NET.md §7/§8 into the
// node (each was a shipped bug there):
//   * ANNOUNCE from the client -> FANOUT; its dest hash becomes LOCAL (§8.2.2)
//   * PLAIN destination (path requests…) -> FANOUT, never buffered (§8.2.3)
//   * LINKREQUEST either way pins link_id -> node; link traffic uses the pin only (§8.2.4)
//   * inbound DATA pins truncated-packet-hash -> node for delivery PROOFs; a PROOF with
//     no route is DROPPED, never buffered (§8.2.5)
//   * inbound ANNOUNCE binds dest hash -> source node (§8.2.6)
//   * learn BEFORE delivery (§7); no learning from our own node id or for LOCAL
//     destinations (loopbacks, §8.1.1-3); a route that resolves to our own node = no route.
//
// Wire format and hashes verified against RNS 1.3.5 (Packet.py, Link.py, Transport.py):
//   header  : flags(1) hops(1) [transport_id(16) if HEADER_2] dest(16) context(1) data…
//   flags   : b7 IFAC | b6 header type | b5 context flag | b4 transport type |
//             b3-2 dest type (0 SINGLE,1 GROUP,2 PLAIN,3 LINK) | b1-0 type
//             (0 DATA,1 ANNOUNCE,2 LINKREQUEST,3 PROOF)
//   packet hash : SHA-256( (flags & 0x0F) || raw[2:] )      for HEADER_1
//                 SHA-256( (flags & 0x0F) || raw[18:] )     for HEADER_2 (transport id skipped)
//                 truncated to the first 16 bytes (Packet.get_hashable_part / getTruncatedHash)
//   link id     : same hash over the LINKREQUEST's hashable part with every byte of `data`
//                 beyond the 64-byte key material trimmed from the END (the 3 MTU-signalling
//                 bytes are excluded) (Link.link_id_from_lr_packet)
//   delivery PROOF : PROOF, dest type SINGLE, context 0, addressed to the proved packet's
//                 truncated hash (Packet.ProofDestination)
//   LRPROOF     : PROOF, context 0xFF, flags carry dest type LINK, addressed to the link id
//                 (Packet.get_packed_flags / pack)
#pragma once

#include <stdint.h>
#include <string.h>
#include "mesh_types.h"

namespace mesh {

// --- RNS constants -----------------------------------------------------------------
constexpr uint8_t RNS_HASH_LEN   = 16;     // truncated hash / destination hash length
constexpr uint8_t RNS_KEY_BYTES  = 64;     // LINKREQUEST key material (Link.ECPUBSIZE)
constexpr uint8_t RNS_CTX_LRPROOF = 0xFF;

enum RnsPacketType : uint8_t { RNS_DATA = 0, RNS_ANNOUNCE = 1, RNS_LINKREQUEST = 2, RNS_PROOF = 3 };
enum RnsDestType   : uint8_t { RNS_DEST_SINGLE = 0, RNS_DEST_GROUP = 1, RNS_DEST_PLAIN = 2, RNS_DEST_LINK = 3 };

// --- sizing (named so the wiring / tests can see them) -------------------------------
constexpr uint8_t  RNS_BINDINGS_CAP   = 32;
constexpr uint8_t  RNS_LOCAL_CAP      = 4;
constexpr uint8_t  RNS_LINKS_CAP      = 8;
constexpr uint8_t  RNS_REVERSE_CAP    = 16;
constexpr uint32_t RNS_BINDING_TTL_MS = 30UL * 60 * 1000;
constexpr uint32_t RNS_LINK_TTL_MS    = 15UL * 60 * 1000;
constexpr uint32_t RNS_REVERSE_TTL_MS = 2UL * 60 * 1000;

// A parsed header. Pointers alias the caller's buffer (valid while it is).
struct RnsPacket {
    uint8_t        flags = 0, hops = 0, context = 0;
    uint8_t        header_type = 0, context_flag = 0, transport_type = 0;
    uint8_t        dest_type = 0, packet_type = 0;
    const uint8_t* transport_id = nullptr;   // 16 B, HEADER_2 only
    const uint8_t* dest = nullptr;           // 16 B destination hash (link id for link traffic)
    const uint8_t* data = nullptr;
    uint16_t       data_len = 0;
    const uint8_t* raw = nullptr;
    uint16_t       len = 0;
};

enum RnsParse : uint8_t { RNS_PARSE_OK = 0, RNS_PARSE_SHORT = 1, RNS_PARSE_IFAC = 2 };

// Parse the header. IFAC-flagged packets cannot be parsed (the header is obfuscated).
RnsParse rns_parse(const uint8_t* raw, uint16_t len, RnsPacket* out);

// Truncated (16 B) packet hash — what a delivery PROOF is addressed to.
void rns_packet_hash(const RnsPacket& p, uint8_t out[RNS_HASH_LEN]);
// Link id of a LINKREQUEST. False if `p` is not a LINKREQUEST with >= 64 data bytes.
bool rns_link_id(const RnsPacket& p, uint8_t out[RNS_HASH_LEN]);

// Optional announce check, consulted by from_mesh() BEFORE learning from an ANNOUNCE.
// Return false to refuse the binding (the packet is still delivered). Default: none = accept.
// A signature check (Ed25519 over the announce) can be plugged in here later.
typedef bool (*RnsAnnounceVerifier)(const RnsPacket& announce, void* ctx);

enum RnsAction : uint8_t { RNS_UNICAST = 0, RNS_FANOUT, RNS_DROP, RNS_NO_ROUTE };
struct RnsDecision {
    RnsAction action = RNS_NO_ROUTE;
    node_id_t node   = {};          // valid only for RNS_UNICAST
};

struct RnsBindingView { uint8_t dest[RNS_HASH_LEN]; node_id_t node; uint32_t ttl_s; };

class RnsEdge {
public:
    void init(node_id_t self) { clear(); self_ = self; }
    void clear();                                   // forget every table (keeps self + verifier)
    void set_verifier(RnsAnnounceVerifier fn, void* ctx) { verify_ = fn; verify_ctx_ = ctx; }

    // A packet the attached client wants to send.
    RnsDecision from_host(const uint8_t* pkt, uint16_t len, uint32_t now_ms);

    // A packet that arrived over the mesh from `src`, about to be handed to the client.
    // Learns first. Returns true if it should be delivered (false only for a loopback).
    bool from_mesh(node_id_t src, const uint8_t* pkt, uint16_t len, uint32_t now_ms);

    // Distinct nodes currently in the binding table (excludes our own id). Returns count
    // written (<= cap).
    uint16_t fanout_nodes(node_id_t* out, uint16_t cap, uint32_t now_ms);

    // Diagnostics (live = unexpired).
    uint16_t binding_count(uint32_t now_ms) const;
    uint16_t local_count() const;
    uint16_t link_count(uint32_t now_ms) const;
    uint16_t reverse_count(uint32_t now_ms) const;
    uint16_t dump_bindings(RnsBindingView* out, uint16_t cap, uint32_t now_ms) const;
    bool     is_local(const uint8_t dest[RNS_HASH_LEN]) const;

private:
    struct Binding {                 // dest -> node, LRU by `touched` (0 = free)
        uint8_t   dest[RNS_HASH_LEN];
        node_id_t node;
        uint32_t  expiry;
        uint32_t  touched;
    };
    struct Key {                     // link pin / reverse route: key -> node
        uint8_t   key[RNS_HASH_LEN];
        node_id_t node;
        uint32_t  expiry;
        uint8_t   used;
    };

    node_id_t self_ = {};
    Binding   bind_[RNS_BINDINGS_CAP];
    uint8_t   local_[RNS_LOCAL_CAP][RNS_HASH_LEN];
    uint8_t   local_used_ = 0, local_next_ = 0;
    Key       link_[RNS_LINKS_CAP];
    Key       rev_[RNS_REVERSE_CAP];
    uint32_t  clock_ = 0;
    RnsAnnounceVerifier verify_ = nullptr;
    void*     verify_ctx_ = nullptr;

    uint32_t tick() { if (++clock_ == 0) clock_ = 1; return clock_; }
    static bool expired(uint32_t expiry, uint32_t now) { return (int32_t)(now - expiry) >= 0; }
    int  bfind(const uint8_t* dest, uint32_t now);
    void bput(const uint8_t* dest, node_id_t node, uint32_t now);
    static int  kfind(Key* t, uint8_t n, const uint8_t* key, uint32_t now);
    static void kput(Key* t, uint8_t n, const uint8_t* key, node_id_t node, uint32_t ttl, uint32_t now);
    void mark_local(const uint8_t* dest, uint32_t now);
};

} // namespace mesh
