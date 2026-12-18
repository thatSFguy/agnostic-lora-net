#include "router.h"
#include "capabilities.h"   // NODE_CAPS
#include "announce_codec.h" // entry sizes

namespace mesh {

Router::Router(node_id_t my_id) : my_id_(my_id) {
    routes_.set_self(my_id_, 0);
    neighbors_.set_alias_seed(my_id_);   // spread alias ranges across assigners
}

bool Router::block(node_id_t id) {
    if (id.is_zero() || id == my_id_) return false;
    if (is_blocked(id)) return true;
    if (n_blocked_ >= MAX_BLOCKED) return false;
    blocked_[n_blocked_++] = id;
    routes_.drop_via(id);   // tear down any routes that used this link right now
    return true;
}

void Router::unblock(node_id_t id) {
    for (uint8_t i = 0; i < n_blocked_; i++) {
        if (blocked_[i] == id) {
            blocked_[i] = blocked_[n_blocked_ - 1];  // compact
            n_blocked_--;
            return;
        }
    }
}

bool Router::is_blocked(node_id_t id) const {
    for (uint8_t i = 0; i < n_blocked_; i++) {
        if (blocked_[i] == id) return true;
    }
    return false;
}

bool Router::on_beacon(node_id_t from, float instant_q_rx, const Announce& a, uint32_t now_ms,
                       int32_t uptime_s) {
    if (from == my_id_) return false;       // never route off our own echo
    if (is_blocked(from)) return false;     // administratively blocked link — treat as down

    // 1) Learn the link. q_rx from the frame we just received; q_tx from the
    //    sender's report of how well it hears us.
    bool waiting = neighbors_.find(from) == nullptr;
    if (uptime_s >= 0 && neighbors_.restarted(from, (uint16_t)uptime_s, now_ms)) waiting = true;
    if (!neighbors_.heard(from, instant_q_rx, now_ms)) waiting = false;   // table full
    if (uptime_s >= 0) neighbors_.set_uptime(from, (uint16_t)uptime_s);
    neighbors_.set_caps(from, a.caps);   // learn the sender's advertised capabilities (Task 2)
    bool named = false;
    for (uint8_t i = 0; i < a.n_reports; i++) {
        if (a.reports[i].id == my_id_) {
            neighbors_.set_tx_report(from, a.reports[i].q);
            neighbors_.set_their_alias(from, a.reports[i].alias);  // alias to address `from` by
            named = true;
            break;
        }
    }
    neighbors_.note_report(from, named);     // left out for too long = it no longer hears us
    routes_.set_self(my_id_, now_ms);

    // 2) Relax routes. Cost of the first hop (me -> from) is directional: it
    //    depends on how well `from` hears me (1/q_tx). This is what makes the
    //    forward and reverse paths independent.
    const float link_cost = neighbors_.tx_cost(from);

    // The sender itself is one hop away. Its announce says so with a self-route, but a
    // beacon no longer has room for every route every time, so take it from the beacon.
    routes_.offer(from, from, link_cost, 1, now_ms);

    for (uint8_t i = 0; i < a.n_routes; i++) {
        const Announce::RouteAdv& adv = a.routes[i];
        if (adv.dst == my_id_)      continue;  // that's us
        if (adv.next_hop == my_id_) continue;  // split horizon: their path loops through us

        float   cand_cost = link_cost + adv.cost;
        uint8_t cand_hops = (uint8_t)(adv.hops + 1);
        routes_.offer(adv.dst, from, cand_cost, cand_hops, now_ms);
    }
    return waiting;
}

uint8_t Router::reports_for(uint16_t room) const {
    const uint16_t two_routes = 2 * ANNOUNCE_ROUTE_BYTES;
    uint16_t n = room > two_routes ? (uint16_t)((room - two_routes) / ANNOUNCE_REPORT_BYTES) : 0;
    if (n < 1) n = 1;
    const uint16_t most = room / ANNOUNCE_REPORT_BYTES, wait = neighbors_.told_below(TOLD_ENOUGH);
    if (wait > n) n = wait < most ? wait : most;
    return (uint8_t)(n > MAX_NEIGHBORS ? MAX_NEIGHBORS : n);
}

void Router::build_announce(Announce& out, uint16_t rotate, uint8_t max_reports,
                            uint8_t routes_fit) const {
    out.origin    = my_id_;
    out.n_reports = 0;
    out.n_routes  = 0;
    out.caps      = NODE_CAPS;   // advertise what this firmware supports (Task 2)

    // A signed beacon with 16-byte ids has about 110 bytes for reports (18 each) and
    // routes (35 each). Written in table order, the reports of five neighbours filled it
    // and no route was advertised at all; with fewer, the same two routes went out every
    // time and the rest never did. So both lists rotate: at most `max_reports` reports
    // and, after them, the routes starting `rotate * routes_fit` places in, so each beacon
    // carries the next slice and everything gets its turn.

    // Report how well we hear each neighbour, so they learn their TX quality.
    uint8_t n_nb = 0;
    for (uint8_t i = 0; i < MAX_NEIGHBORS; i++) {
        const Neighbor* n = neighbors_.at(i);
        if (n->used && n->q_rx >= 0.0f) n_nb++;
    }
    if (max_reports > MAX_NEIGHBORS) max_reports = MAX_NEIGHBORS;
    uint8_t skip = (n_nb > max_reports) ? (uint8_t)(((uint32_t)rotate * max_reports) % n_nb) : 0;
    auto report = [&out](const Neighbor* n) {
        out.reports[out.n_reports].id    = n->id;
        out.reports[out.n_reports].q     = n->q_rx;
        out.reports[out.n_reports].alias = n->my_alias;       // the alias to use for me
        out.n_reports++;
    };
    for (uint8_t told = 0; told < TOLD_ENOUGH; told++) {
        for (uint8_t i = 0; i < MAX_NEIGHBORS && out.n_reports < max_reports; i++) {
            const Neighbor* n = neighbors_.at(i);
            if (n->used && n->q_rx >= 0.0f && n->told == told) report(n);
        }
    }
    for (uint8_t pass = 0; pass < 2; pass++) {          // from `skip` to the end, then the start
        uint8_t k = 0;
        for (uint8_t i = 0; i < MAX_NEIGHBORS && out.n_reports < max_reports; i++) {
            const Neighbor* n = neighbors_.at(i);
            if (!n->used || n->q_rx < 0.0f) continue;
            bool take = (pass == 0) ? (k >= skip) : (k < skip);
            k++;
            if (take && n->told >= TOLD_ENOUGH) report(n);
        }
    }

    // Advertise our routing table. The self-route (dst==me, cost 0) takes its turn like
    // any other: a receiver on this firmware learns the direct route from the beacon
    // itself (on_beacon), and older firmware still sees it once per rotation.
    uint8_t n_rt = 0;
    for (uint8_t i = 0; i < MAX_ROUTES; i++) if (routes_.at(i)->used) n_rt++;
    skip = (routes_fit && n_rt > routes_fit) ? (uint8_t)(((uint32_t)rotate * routes_fit) % n_rt) : 0;
    for (uint8_t pass = 0; pass < 2; pass++) {
        uint8_t k = 0;
        for (uint8_t i = 0; i < MAX_ROUTES && out.n_routes < MAX_ROUTES; i++) {
            const Route* r = routes_.at(i);
            if (!r->used) continue;
            bool take = (pass == 0) ? (k >= skip) : (k < skip);
            k++;
            if (!take) continue;
            out.routes[out.n_routes].dst      = r->dst;
            out.routes[out.n_routes].next_hop = r->next_hop;
            out.routes[out.n_routes].cost     = r->cost;
            out.routes[out.n_routes].hops     = r->hops;
            out.n_routes++;
        }
    }
}

void Router::tick(uint32_t now_ms, uint32_t neighbor_timeout_ms, uint32_t route_timeout_ms) {
    node_id_t removed[MAX_NEIGHBORS];
    uint8_t n = neighbors_.prune(now_ms, neighbor_timeout_ms, removed, MAX_NEIGHBORS);
    for (uint8_t i = 0; i < n; i++) {
        routes_.drop_via(removed[i]);  // immediate reroute, don't wait for timeout
    }
    routes_.prune(now_ms, route_timeout_ms);
}

} // namespace mesh
