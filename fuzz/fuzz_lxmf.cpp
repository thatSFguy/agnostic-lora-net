// Fuzz target: the small LXMF client (lib/lxmf).
//
// The first byte chooses how the rest arrives: as a raw packet off the radio, as the body of a
// message encrypted for us (anyone who heard our announce can do that), or straight into the
// readers of announces and message bodies.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lxmf_node.h"

using namespace lxmf;

struct Quiet : Host, Events {
    uint8_t me[1 + 64 + 32 + 1 + 14 + 8 + 8 + 1 + Node::RATCHETS * 32] = {1};
    uint32_t r = 1;
    bool send(const uint8_t*, size_t n) override { if (n > MTU) abort(); return true; }
    void random(uint8_t* o, size_t n) override { while (n--) { r = r * 1664525u + 1013904223u; *o++ = (uint8_t)(r >> 24); } }
    size_t load(const char* f, uint8_t* o, size_t) override { if (strcmp(f, "me")) return 0; memcpy(o, me, sizeof me); return sizeof me; }
    bool save(const char*, const uint8_t*, size_t) override { return true; }
    void onMessage(const uint8_t*, const char* t) override { if (strlen(t) >= MTU) abort(); }
    void onDelivery(uint32_t, Sent, uint8_t) override {}
};

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1 || size > 1200) return 0;
    static Quiet host; static Node node; static Identity me; static uint32_t now = 0;
    if (!now) { host.me[70] = 1; node.tries_per_loop = 0; node.begin(&host, &host, now = 1); me.from_private(host.me + 1); }
    now += 100;
    const uint8_t mode = data[0] & 3; data++; size--;
    if (mode == 0) node.receive(data, size, now);
    else if (mode == 1 && size <= BODY_MAX) {
        uint8_t tok[MTU], pkt[MTU], fresh[48]; host.random(fresh, 48);
        size_t n = token_seal(me.pub, me.hash, fresh, fresh + 32, data, size, tok);
        node.receive(pkt, build_data(node.address(), nullptr, tok, n, pkt), now);
    } else if (mode == 2) {
        Announce a; if (parse_announce(data, size, a) && strlen(a.name) >= sizeof a.name) abort();
    } else {
        Message m; uint8_t to[HASH] = {0};
        if (parse_message(data, size, to, m)) {
            if (m.title + m.title_len > data + size || m.text + m.text_len > data + size) abort();
            check_message(data, size, to, me.pub);
        }
    }
    node.loop(now);
    return 0;
}
