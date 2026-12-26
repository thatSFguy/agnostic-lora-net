// Fuzz target: the small LXMF client (lib/lxmf).
//
// The first byte chooses how the rest arrives: as a raw packet off the radio, as the body of a
// message encrypted for us (anyone who heard our announce can do that), or straight into the
// readers of announces and message bodies, or over a link that is open: encrypted, as anyone can
// who called us, or as one of the packets that travel without encryption.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lxmf_node.h"
#include "monocypher.h"

using namespace lxmf;

struct Quiet : Host, Events {
    uint8_t me[1 + 64 + 32 + 1 + 14 + 8 + 8 + 1 + Node::RATCHETS * 32] = {1};
    uint32_t r = 1;
    uint8_t their[32];
    bool send(const uint8_t* p, size_t n) override { if (n > MTU) abort(); if (n >= 115 && p[18] == CTX_LINK_PROOF) memcpy(their, p + 83, 32); return true; }
    void random(uint8_t* o, size_t n) override { while (n--) { r = r * 1664525u + 1013904223u; *o++ = (uint8_t)(r >> 24); } }
    size_t load(const char* f, uint8_t* o, size_t) override { if (strcmp(f, "me")) return 0; memcpy(o, me, sizeof me); return sizeof me; }
    bool save(const char*, const uint8_t*, size_t) override { return true; }
    uint8_t* grab(size_t n) override { if (n > MAX_WHOLE * 2) abort(); return (uint8_t*)malloc(n); }
    void drop(uint8_t* p) override { free(p); }
    void onMessage(const Incoming& m) override { if (strlen(m.text) >= TEXT_IN + 160) abort(); }
    void onDelivery(uint32_t, Sent, uint8_t, const Rx*) override {}
};

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1 || size > 4000) return 0;
    static Quiet host; static Node node; static Identity me; static uint32_t now = 0;
    if (!now) { host.me[70] = 1; node.tries_per_loop = 0; node.begin(&host, &host, now = 1); me.from_private(host.me + 1); }
    now += 100;
    const uint8_t mode = data[0] & 7; data++; size--;
    if (mode == 0) node.receive(data, size, now);
    else if (mode == 1 && size <= BODY_MAX) {
        uint8_t tok[MTU], pkt[MTU], fresh[48]; host.random(fresh, 48);
        size_t n = token_seal(me.pub, me.hash, fresh, fresh + 32, data, size, tok);
        node.receive(pkt, build_data(node.address(), nullptr, tok, n, pkt), now);
    } else if ((mode == 4 || mode == 5) && size >= 1 && size <= 432) {
        static uint8_t id[HASH], keys[64]; static bool open = false; uint8_t pkt[MTU], tok[MTU], prv[32], iv[16]; mesh::RnsPacket p;
        if (!open || !node.links()) {
            memset(prv, 7, 32); pkt[0] = 2; pkt[1] = 0; memcpy(pkt + 2, node.address(), HASH); pkt[18] = 0; crypto_x25519_public_key(pkt + 19, prv); host.random(pkt + 51, 32);
            mesh::rns_parse(pkt, 83, &p); mesh::rns_link_id(p, id); node.receive(pkt, 83, now); open = true;
            link_keys(prv, host.their, id, keys);
        }
        if (mode == 5) node.receive(pkt, build_link_packet(false, id, data[0] & 1 ? CTX_PART : data[0], data + 1, size - 1, pkt), now);
        else { host.random(iv, 16); size_t n = link_seal(keys, iv, data + 1, size - 1, tok); node.receive(pkt, build_link_packet(false, id, data[0] < 0x40 ? data[0] & 7 : data[0], tok, n, pkt), now); }
        now += data[0] >= 0xF0 ? 20000 : 0;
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
