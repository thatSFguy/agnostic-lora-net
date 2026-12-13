// rns_edge.cpp — see rns_edge.h.
#include "rns_edge.h"
#include "sha256.h"

namespace mesh {

// --- parsing / hashing -----------------------------------------------------------------

RnsParse rns_parse(const uint8_t* raw, uint16_t len, RnsPacket* out) {
    if (!raw || len < 2) return RNS_PARSE_SHORT;
    uint8_t f = raw[0];
    if (f & 0x80) return RNS_PARSE_IFAC;
    uint8_t ht = (f >> 6) & 1;
    uint16_t hdr = 2 + (ht ? 2 * RNS_HASH_LEN : RNS_HASH_LEN) + 1;   // + context byte
    if (len < hdr) return RNS_PARSE_SHORT;
    RnsPacket p;
    p.flags = f; p.hops = raw[1];
    p.header_type = ht; p.context_flag = (f >> 5) & 1; p.transport_type = (f >> 4) & 1;
    p.dest_type = (f >> 2) & 3; p.packet_type = f & 3;
    uint16_t o = 2;
    if (ht) { p.transport_id = raw + o; o += RNS_HASH_LEN; }
    p.dest = raw + o; o += RNS_HASH_LEN;
    p.context = raw[o++];
    p.data = raw + o; p.data_len = (uint16_t)(len - o);
    p.raw = raw; p.len = len;
    *out = p;
    return RNS_PARSE_OK;
}

// SHA-256 of the hashable part, dropping `trim` bytes from the end, first 16 bytes kept.
static void hashable(const RnsPacket& p, uint16_t trim, uint8_t out[RNS_HASH_LEN]) {
    uint8_t first = p.flags & 0x0F;
    uint16_t skip = p.header_type ? 2 + RNS_HASH_LEN : 2;
    Sha256 s;
    s.update(&first, 1);
    s.update(p.raw + skip, (size_t)(p.len - skip - trim));
    uint8_t h[32]; s.final(h);
    memcpy(out, h, RNS_HASH_LEN);
}

void rns_packet_hash(const RnsPacket& p, uint8_t out[RNS_HASH_LEN]) { hashable(p, 0, out); }

bool rns_link_id(const RnsPacket& p, uint8_t out[RNS_HASH_LEN]) {
    if (p.packet_type != RNS_LINKREQUEST || p.data_len < RNS_KEY_BYTES) return false;
    hashable(p, (uint16_t)(p.data_len - RNS_KEY_BYTES), out);
    return true;
}

// --- tables ------------------------------------------------------------------------------

void RnsEdge::clear() {
    memset(bind_, 0, sizeof bind_);
    memset(local_, 0, sizeof local_);
    local_used_ = local_next_ = 0;
    memset(link_, 0, sizeof link_);
    memset(rev_, 0, sizeof rev_);
    clock_ = 0;
}

int RnsEdge::bfind(const uint8_t* dest, uint32_t now) {
    for (int i = 0; i < RNS_BINDINGS_CAP; i++) {
        if (!bind_[i].touched || memcmp(bind_[i].dest, dest, RNS_HASH_LEN)) continue;
        if (expired(bind_[i].expiry, now)) { bind_[i].touched = 0; return -1; }
        return i;
    }
    return -1;
}

void RnsEdge::bput(const uint8_t* dest, node_id_t node, uint32_t now) {
    int i = bfind(dest, now);
    if (i < 0) {
        // free slot, else an expired one, else the least-recently-used
        int lru = 0;
        for (int k = 0; k < RNS_BINDINGS_CAP; k++) {
            if (!bind_[k].touched || expired(bind_[k].expiry, now)) { lru = k; break; }
            if (bind_[k].touched < bind_[lru].touched) lru = k;
        }
        i = lru;
        memcpy(bind_[i].dest, dest, RNS_HASH_LEN);
    }
    bind_[i].node = node;
    bind_[i].expiry = now + RNS_BINDING_TTL_MS;
    bind_[i].touched = tick();
}

int RnsEdge::kfind(Key* t, uint8_t n, const uint8_t* key, uint32_t now) {
    for (int i = 0; i < n; i++) {
        if (!t[i].used || memcmp(t[i].key, key, RNS_HASH_LEN)) continue;
        if (expired(t[i].expiry, now)) { t[i].used = 0; return -1; }
        return i;
    }
    return -1;
}

// Insert/refresh. When full, evicts a free/expired slot, else the entry closest to expiry
// (TTL is constant per table, so that is the oldest one — ring behaviour).
void RnsEdge::kput(Key* t, uint8_t n, const uint8_t* key, node_id_t node, uint32_t ttl, uint32_t now) {
    int i = kfind(t, n, key, now);
    if (i < 0) {
        int victim = 0;
        for (int k = 0; k < n; k++) {
            if (!t[k].used || expired(t[k].expiry, now)) { victim = k; break; }
            if ((int32_t)(t[k].expiry - t[victim].expiry) < 0) victim = k;
        }
        i = victim;
        memcpy(t[i].key, key, RNS_HASH_LEN);
    }
    t[i].node = node; t[i].expiry = now + ttl; t[i].used = 1;
}

bool RnsEdge::is_local(const uint8_t d[RNS_HASH_LEN]) const {
    for (uint8_t i = 0; i < local_used_; i++)
        if (!memcmp(local_[i], d, RNS_HASH_LEN)) return true;
    return false;
}

void RnsEdge::mark_local(const uint8_t* dest, uint32_t now) {
    if (!is_local(dest)) {
        uint8_t i;
        if (local_used_ < RNS_LOCAL_CAP) i = local_used_++;
        else { i = local_next_; local_next_ = (uint8_t)((local_next_ + 1) % RNS_LOCAL_CAP); }
        memcpy(local_[i], dest, RNS_HASH_LEN);
    }
    int b = bfind(dest, now);               // a destination we own is not remote
    if (b >= 0) bind_[b].touched = 0;
}

// --- outbound ------------------------------------------------------------------------------

RnsDecision RnsEdge::from_host(const uint8_t* pkt, uint16_t len, uint32_t now) {
    RnsDecision d;
    RnsPacket p;
    if (rns_parse(pkt, len, &p) != RNS_PARSE_OK) return d;             // NO_ROUTE

    if (p.packet_type == RNS_ANNOUNCE) { mark_local(p.dest, now); d.action = RNS_FANOUT; return d; }
    if (p.dest_type == RNS_DEST_PLAIN) { d.action = RNS_FANOUT; return d; }

    bool found = false; node_id_t node = {};
    if (p.dest_type == RNS_DEST_LINK) {
        int i = kfind(link_, RNS_LINKS_CAP, p.dest, now);
        if (i >= 0) { node = link_[i].node; found = true; link_[i].expiry = now + RNS_LINK_TTL_MS; }
    } else {
        int b = bfind(p.dest, now);
        if (b >= 0) { node = bind_[b].node; found = true; bind_[b].touched = tick(); }
        else if (p.packet_type == RNS_PROOF) {
            int r = kfind(rev_, RNS_REVERSE_CAP, p.dest, now);
            if (r >= 0) { node = rev_[r].node; found = true; }
        }
    }
    if (found && node == self_) found = false;                          // §8.1.1

    if (!found) { d.action = (p.packet_type == RNS_PROOF) ? RNS_DROP : RNS_NO_ROUTE; return d; }

    if (p.packet_type == RNS_LINKREQUEST) {
        uint8_t id[RNS_HASH_LEN];
        if (rns_link_id(p, id)) kput(link_, RNS_LINKS_CAP, id, node, RNS_LINK_TTL_MS, now);
    }
    d.action = RNS_UNICAST; d.node = node;
    return d;
}

// --- inbound ---------------------------------------------------------------------------------

bool RnsEdge::from_mesh(node_id_t src, const uint8_t* pkt, uint16_t len, uint32_t now) {
    if (src == self_) return false;                                     // loopback: no learn, no deliver
    RnsPacket p;
    if (rns_parse(pkt, len, &p) != RNS_PARSE_OK) return true;           // pass through unlearned

    switch (p.packet_type) {
    case RNS_ANNOUNCE:
        if (!is_local(p.dest) && (!verify_ || verify_(p, verify_ctx_))) bput(p.dest, src, now);
        break;
    case RNS_LINKREQUEST: {
        uint8_t id[RNS_HASH_LEN];
        if (rns_link_id(p, id)) kput(link_, RNS_LINKS_CAP, id, src, RNS_LINK_TTL_MS, now);
        break;
    }
    case RNS_DATA:
        // PLAIN traffic (path requests…) is never proved, so it gets no reverse entry.
        if (p.dest_type == RNS_DEST_SINGLE || p.dest_type == RNS_DEST_GROUP) {
            uint8_t h[RNS_HASH_LEN];
            rns_packet_hash(p, h);
            kput(rev_, RNS_REVERSE_CAP, h, src, RNS_REVERSE_TTL_MS, now);
        }
        break;
    default: break;
    }
    // Any packet for a known link keeps its pin alive (LRPROOF, link DATA, keepalives…).
    if (p.dest_type == RNS_DEST_LINK) {
        int i = kfind(link_, RNS_LINKS_CAP, p.dest, now);
        if (i >= 0) link_[i].expiry = now + RNS_LINK_TTL_MS;
    }
    return true;
}

// --- diagnostics -------------------------------------------------------------------------------

uint16_t RnsEdge::fanout_nodes(node_id_t* out, uint16_t cap, uint32_t now) {
    uint16_t n = 0;
    for (int i = 0; i < RNS_BINDINGS_CAP && n < cap; i++) {
        if (!bind_[i].touched || expired(bind_[i].expiry, now) || bind_[i].node == self_) continue;
        bool dup = false;
        for (uint16_t k = 0; k < n; k++) if (out[k] == bind_[i].node) { dup = true; break; }
        if (!dup) out[n++] = bind_[i].node;
    }
    return n;
}

uint16_t RnsEdge::binding_count(uint32_t now) const {
    uint16_t n = 0;
    for (int i = 0; i < RNS_BINDINGS_CAP; i++) if (bind_[i].touched && !expired(bind_[i].expiry, now)) n++;
    return n;
}
uint16_t RnsEdge::local_count() const { return local_used_; }
uint16_t RnsEdge::link_count(uint32_t now) const {
    uint16_t n = 0;
    for (int i = 0; i < RNS_LINKS_CAP; i++) if (link_[i].used && !expired(link_[i].expiry, now)) n++;
    return n;
}
uint16_t RnsEdge::reverse_count(uint32_t now) const {
    uint16_t n = 0;
    for (int i = 0; i < RNS_REVERSE_CAP; i++) if (rev_[i].used && !expired(rev_[i].expiry, now)) n++;
    return n;
}
uint16_t RnsEdge::dump_bindings(RnsBindingView* out, uint16_t cap, uint32_t now) const {
    uint16_t n = 0;
    for (int i = 0; i < RNS_BINDINGS_CAP && n < cap; i++) {
        if (!bind_[i].touched || expired(bind_[i].expiry, now)) continue;
        memcpy(out[n].dest, bind_[i].dest, RNS_HASH_LEN);
        out[n].node = bind_[i].node;
        out[n].ttl_s = (uint32_t)(bind_[i].expiry - now) / 1000;
        n++;
    }
    return n;
}

} // namespace mesh
