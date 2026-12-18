#include "neighbor_table.h"
#include "link_metric.h"

namespace mesh {

Neighbor* NeighborTable::find(node_id_t id) {
    for (uint8_t i = 0; i < MAX_NEIGHBORS; i++) {
        if (slots_[i].used && slots_[i].id == id) return &slots_[i];
    }
    return nullptr;
}

const Neighbor* NeighborTable::find(node_id_t id) const {
    for (uint8_t i = 0; i < MAX_NEIGHBORS; i++) {
        if (slots_[i].used && slots_[i].id == id) return &slots_[i];
    }
    return nullptr;
}

link_addr_t NeighborTable::alloc_alias() const {
    // First free value walking cyclically from an id-derived base. Aliases are
    // only meaningful within the assigner's own space, but the radio is a
    // broadcast medium: when every node allocates from 1, a 3-node full mesh
    // hands out IDENTICAL alias sets and every directed frame numerically
    // matches every node's filter (observed live: spurious accepts/forwards/
    // ACKs-to-the-wrong-neighbour collapsed throughput ~10x). Seeding the base
    // from the node id makes numeric overlap the rare case instead of the
    // certain one; the (next_hop, prev_hop) pair check covers the remainder.
    for (uint16_t k = 0; k < 254; k++) {
        link_addr_t cand = (link_addr_t)(1 + (alias_base_ + k) % 254);
        bool taken = false;
        for (uint8_t i = 0; i < MAX_NEIGHBORS; i++) {
            if (slots_[i].used && slots_[i].my_alias == cand) { taken = true; break; }
        }
        if (!taken) return cand;
    }
    return ALIAS_NONE;  // table effectively full of aliases (shouldn't happen with 32 slots)
}

node_id_t NeighborTable::neighbor_by_link(link_addr_t next_hop, link_addr_t prev_hop) const {
    // A directed frame is ours only if BOTH header fields agree on the same
    // neighbour: next_hop is the alias WE assigned to the sender's link, prev_hop
    // the alias the sender assigned to OURS. Matching next_hop alone (the
    // pre-0.5.4 filter) is ambiguous across alias spaces — see alloc_alias().
    if (next_hop == ALIAS_NONE) return node_id_t{};
    for (uint8_t i = 0; i < MAX_NEIGHBORS; i++) {
        if (slots_[i].used && slots_[i].my_alias == next_hop &&
            slots_[i].their_alias == prev_hop)
            return slots_[i].id;
    }
    return node_id_t{};
}

Neighbor* NeighborTable::heard(node_id_t id, float q, uint32_t now_ms) {
    Neighbor* n = find(id);
    if (!n) {
        for (uint8_t i = 0; i < MAX_NEIGHBORS; i++) {
            if (!slots_[i].used) { n = &slots_[i]; break; }
        }
        if (!n) return nullptr;  // table full
        n->used        = true;
        n->id          = id;
        n->q_rx        = -1.0f;
        n->q_tx        = -1.0f;
        n->their_alias = ALIAS_NONE;
        n->told        = 0;
        n->has_up      = false;
        n->unreported  = 0;
        n->gap_last    = n->gap_prev = REPORT_GAP_START;
        n->reported    = false;
        n->my_alias    = alloc_alias();   // assign our local alias for this neighbour
    }
    n->q_rx = ewma_quality(n->q_rx, q);
    n->last_heard_ms = now_ms;
    return n;
}

void NeighborTable::set_tx_report(node_id_t id, float q) {
    Neighbor* n = find(id);
    if (n) n->q_tx = ewma_quality(n->q_tx, q);
}

bool NeighborTable::note_report(node_id_t id, bool named) {
    Neighbor* n = find(id);
    if (!n) return false;
    if (named) {
        if (n->reported) { n->gap_prev = n->gap_last; n->gap_last = (uint8_t)(n->unreported + 1); }
        n->reported   = true;
        n->unreported = 0;
        return false;
    }
    if (n->unreported < 254) n->unreported++;
    const uint16_t period = n->gap_last > n->gap_prev ? n->gap_last : n->gap_prev;
    if (n->q_tx < 0.0f || n->unreported <= 2 * period + 1) return false;
    n->q_tx = -1.0f;
    return true;
}

void NeighborTable::set_their_alias(node_id_t id, link_addr_t alias) {
    Neighbor* n = find(id);
    if (n) n->their_alias = alias;
}

void NeighborTable::set_caps(node_id_t id, uint16_t caps) {
    Neighbor* n = find(id);
    if (n) n->caps = caps;
}

bool NeighborTable::supports(node_id_t id, uint16_t cap) const {
    const Neighbor* n = find(id);
    return n && (n->caps & cap) != 0;
}

link_addr_t NeighborTable::their_alias_for(node_id_t id) const {
    const Neighbor* n = find(id);
    return n ? n->their_alias : ALIAS_NONE;
}

link_addr_t NeighborTable::my_alias_for(node_id_t id) const {
    const Neighbor* n = find(id);
    return n ? n->my_alias : ALIAS_NONE;
}

bool NeighborTable::is_my_alias(link_addr_t a) const {
    if (a == ALIAS_NONE) return false;
    for (uint8_t i = 0; i < MAX_NEIGHBORS; i++) {
        if (slots_[i].used && slots_[i].my_alias == a) return true;
    }
    return false;
}

node_id_t NeighborTable::neighbor_by_my_alias(link_addr_t a) const {
    if (a == ALIAS_NONE) return node_id_t{};
    for (uint8_t i = 0; i < MAX_NEIGHBORS; i++) {
        if (slots_[i].used && slots_[i].my_alias == a) return slots_[i].id;
    }
    return node_id_t{};
}

float NeighborTable::tx_cost(node_id_t id) const {
    const Neighbor* n = find(id);
    // Unknown q_tx -> assume the worst usable quality so a not-yet-confirmed
    // reverse link is expensive but still routable (asymmetric links are used).
    float q = (n && n->q_tx > 0.0f) ? n->q_tx : Q_MIN;
    if (q < Q_MIN) q = Q_MIN;
    return 1.0f / q;
}

uint8_t NeighborTable::prune(uint32_t now_ms, uint32_t timeout_ms,
                             node_id_t* removed, uint8_t cap) {
    uint8_t n_removed = 0;
    for (uint8_t i = 0; i < MAX_NEIGHBORS; i++) {
        if (!slots_[i].used) continue;
        if (now_ms - slots_[i].last_heard_ms > timeout_ms) {
            if (removed && n_removed < cap) removed[n_removed] = slots_[i].id;
            n_removed++;
            slots_[i].used = false;
        }
    }
    return n_removed;
}

bool NeighborTable::restarted(node_id_t id, uint16_t up_s, uint32_t now_ms) {
    Neighbor* n = find(id);
    if (!n || !n->has_up) return false;
    // The uptime it should show now, in the same wrapping 16 bits. A beacon can wait a few
    // seconds for a free channel after its uptime was written, hence the margin.
    const uint16_t expect = (uint16_t)(n->up_s + (now_ms - n->last_heard_ms) / 1000u);
    const int16_t  diff   = (int16_t)(uint16_t)(up_s - expect);
    if (diff >= -8 && diff <= 8) return false;
    n->their_alias = ALIAS_NONE;
    n->told        = 0;
    n->unreported  = 0;                      // its report rotation starts over as well
    n->gap_last    = n->gap_prev = REPORT_GAP_START;
    n->reported    = false;
    return true;
}

uint8_t NeighborTable::told_below(uint8_t times) const {
    uint8_t c = 0;
    for (uint8_t i = 0; i < MAX_NEIGHBORS; i++)
        if (slots_[i].used && slots_[i].told < times && slots_[i].q_rx >= 0.0f) c++;
    return c;
}

uint8_t NeighborTable::count() const {
    uint8_t c = 0;
    for (uint8_t i = 0; i < MAX_NEIGHBORS; i++) if (slots_[i].used) c++;
    return c;
}

} // namespace mesh
