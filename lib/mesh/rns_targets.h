// rns_targets.h: which nodes get a copy of a Reticulum fan-out packet (announce, path request).
//
// Every copy is a unicast and costs airtime from a small budget, while most nodes of a mesh
// are repeaters with no Reticulum host. So a copy goes to every node known to have a host
// (it sent us Reticulum traffic), and to ONE other node, a different one each time, to find
// hosts we have not heard of. Several at once are tried while no host is known, and after a
// start until every node had one: else a request right after a restart misses most hosts.
//
// Copies are released one at a time with next(); the caller sends each when the node is
// idle. No limit on how many hosts get one. Pure logic, time injected, no heap.
// Unit-tested in test/test_rns_targets.
#pragma once
#include <stdint.h>
#include "mesh_types.h"

namespace mesh {

class RnsTargets {
public:
    static const uint8_t  HOSTS_CAP    = 16;
    static const uint8_t  TARGETS_CAP  = HOSTS_CAP + 8;
    static const uint8_t  PROBES_FIRST = 8;                     // at once, until all were tried
    static const uint32_t HOST_TTL_MS  = 24UL * 3600 * 1000;    // apps announce about hourly at the slowest

    void clear() { for (Host& h : hosts_) h.used = false; count_ = pos_ = 0; next_probe_ = 0; }

    // `node` sent us a Reticulum packet: it has a host. When full, the one silent longest goes.
    void heard(node_id_t node, uint32_t now) {
        Host* pick = nullptr;
        for (Host& h : hosts_) if (h.used && h.node == node) { h.t = now; return; }
        for (Host& h : hosts_) {
            if (!live(h, now)) { pick = &h; break; }
            if (!pick || (uint32_t)(now - h.t) > (uint32_t)(now - pick->t)) pick = &h;
        }
        pick->node = node; pick->t = now; pick->used = true;
    }
    bool is_host(node_id_t node, uint32_t now) const {
        for (const Host& h : hosts_) if (live(h, now) && h.node == node) return true;
        return false;
    }
    uint8_t host_count(uint32_t now) const { uint8_t n = 0; for (const Host& h : hosts_) n += live(h, now); return n; }

    // Choose the targets for a new packet. `at(i)`, for i < n, gives a reachable node or
    // nullptr for a slot to skip (unused, ourselves). Hosts come first. Returns how many
    // copies there will be.
    template <class At> uint8_t start(uint8_t n, At at, uint32_t now) {
        count_ = pos_ = 0;
        uint8_t others = 0;
        for (uint8_t i = 0; i < n; i++) {
            const node_id_t* r = at(i);
            if (!r) continue;
            if (!is_host(*r, now)) others++;
            else if (count_ < HOSTS_CAP) list_[count_++] = *r;
        }
        uint8_t probes = count_ && next_probe_ >= others ? 1 : PROBES_FIRST;
        if (probes > others) probes = others;
        for (uint8_t k = 0; k < probes; k++) {
            uint8_t want = (uint8_t)(next_probe_ % others); if (++next_probe_ == 0) next_probe_ = 256;   // stays "all tried"
            for (uint8_t i = 0; i < n; i++) {
                const node_id_t* r = at(i);
                if (r && !is_host(*r, now) && want-- == 0) { list_[count_++] = *r; break; }
            }
        }
        return count_;
    }
    bool pending() const { return pos_ < count_; }
    bool next(node_id_t* out) { if (!pending()) return false; *out = list_[pos_++]; return true; }
    void cancel() { count_ = pos_ = 0; }

private:
    struct Host { node_id_t node; uint32_t t; bool used; };
    static bool live(const Host& h, uint32_t now) { return h.used && (uint32_t)(now - h.t) < HOST_TTL_MS; }
    Host      hosts_[HOSTS_CAP] = {};
    node_id_t list_[TARGETS_CAP] = {};
    uint8_t   count_ = 0, pos_ = 0;
    uint16_t  next_probe_ = 0;
};

}  // namespace mesh
