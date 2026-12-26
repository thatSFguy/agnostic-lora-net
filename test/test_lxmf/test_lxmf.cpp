// The small LXMF client (lib/lxmf): against test vectors made by stock Reticulum, and two or
// three clients talking to each other over a link that loses packets.
//
//   pio test -e native -f test_lxmf
//
// test_lxmf/run.sh runs the same code against stock Reticulum itself.

#include <unity.h>

#include <string.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "lxmf_node.h"
#include "monocypher.h"
#include "sha256.h"
#include "vectors.h"

using namespace lxmf;
typedef std::vector<uint8_t> Buf;

static Buf hex(const char* h) {
  Buf b; for (; h[0] && h[1]; h += 2) b.push_back((uint8_t)strtoul(std::string(h, 2).c_str(), nullptr, 16)); return b;
}
#define SAME(want, got, n) TEST_ASSERT_EQUAL_HEX8_ARRAY(want, got, n)

void setUp() {}
void tearDown() {}

// ---- cryptography ----
static void test_aes() {   // FIPS 197 C.3, and every length against itself
  Buf key = hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"), in = hex("00112233445566778899aabbccddeeff"), want = hex("8ea2b7ca516745bfeafc49904b496089");
  uint8_t iv[16] = {0}, out[128];
  aes256_cbc_encrypt(key.data(), iv, in.data(), 16, out); SAME(want.data(), out, 16);
  uint8_t text[100]; for (int i = 0; i < 100; i++) { text[i] = (uint8_t)(i * 7); iv[i % 16] ^= (uint8_t)i; }
  for (int n = 0; n <= 100; n++) {
    aes256_cbc_encrypt(key.data(), iv, text, n, out);
    TEST_ASSERT_EQUAL(n, aes256_cbc_decrypt(key.data(), iv, out, (n / 16 + 1) * 16));
    if (n) SAME(text, out, n);
  }
}
static void test_hkdf() {   // RFC 5869, A.1 without its info, computed with Python's hmac
  Buf ikm = hex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b"), salt = hex("000102030405060708090a0b0c"), prk = hex("077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5");
  uint8_t got[32]; Bytes in{ikm.data(), ikm.size()}; hmac_sha256(salt.data(), salt.size(), &in, 1, got); SAME(prk.data(), got, 32);
}
static void test_identities() {
  for (auto& v : IDS) {
    Identity me; me.from_private(hex(v.prv).data());
    SAME(hex(v.pub).data(), me.pub, 64); SAME(hex(v.hash).data(), me.hash, HASH);
    uint8_t d[HASH], nh[10]; name_hash("lxmf.delivery", nh); SAME(DELIVERY_NAME, nh, 10); dest_hash(nh, me.hash, d); SAME(hex(v.dest).data(), d, HASH);
  }
  uint8_t nh[10], h[32]; name_hash("rnstransport.path.request", nh); mesh::sha256(nh, 10, h); SAME(PATH_REQUEST_DEST, h, HASH);
}
static void test_messages_of_stock_lxmf() {
  Identity alice, bob; alice.from_private(hex(IDS[0].prv).data()); bob.from_private(hex(IDS[1].prv).data());
  Buf to = hex(IDS[1].dest);
  for (auto& v : MSGS) {
    Buf body = hex(v.packed), tok = hex(v.token), eph = hex(v.eph), iv = hex(v.iv); body.erase(body.begin(), body.begin() + 16);
    uint8_t out[MTU]; TEST_ASSERT_EQUAL(tok.size(), token_len(body.size()));
    TEST_ASSERT_EQUAL(tok.size(), token_seal(bob.pub, bob.hash, eph.data(), iv.data(), body.data(), body.size(), out)); SAME(tok.data(), out, tok.size());
    TEST_ASSERT_EQUAL(body.size(), token_open(bob, tok.data(), tok.size())); SAME(body.data(), tok.data() + 48, body.size());
    Message m; TEST_ASSERT_TRUE(parse_message(body.data(), body.size(), to.data(), m));
    TEST_ASSERT_EQUAL_STRING(v.title, std::string((const char*)m.title, m.title_len).c_str());
    TEST_ASSERT_EQUAL_STRING(v.text, std::string((const char*)m.text, m.text_len).c_str());
    TEST_ASSERT_TRUE(m.time == 1700000000.0);
    TEST_ASSERT_TRUE(check_message(body.data(), body.size(), to.data(), alice.pub));
    TEST_ASSERT_FALSE(check_message(body.data(), body.size(), to.data(), bob.pub));
    for (size_t i = 0; i < body.size(); i++) { body[i] ^= 1; TEST_ASSERT_FALSE(check_message(body.data(), body.size(), to.data(), alice.pub)); body[i] ^= 1; }
  }
}
static void test_a_stamped_message_of_stock_lxmf() {
  Buf p = hex("c00e1ea7b9d681242a617b779afe09f48611f25a9485767b5f59e2c6897c4a01596a86384b476b6e8c882634b1536814e2922a191633a92554df392b5e59ca253c372c11c21258cc1137f6cab8a4dc2f1ab8eef5b5597c54f8c30c8f4e179d0d95cb41dac476d53eb1a2c40174c4137374616d70656420627920757073747265616d80c420d777415a710327fa647f1daf5b94cadd9138f89459b0c935237bca95cceded18");
  Buf pub = hex("5c501e4c5a507a5cfd663fb045ee3c78c38efe39c15649b5820b7950cbd6d32dc13c22a3aa644ddea6b18cdfa5ce80bae2cf2c0ac4129002d61bdab654c38034"), id = hex("08838dd2ae45fb99beca8f9da012acf4c6ac5c0d7f76a1f1dbeb0e293d230a6c");
  Message m; TEST_ASSERT_TRUE(parse_message(&p[16], p.size() - 16, &p[0], m)); SAME(id.data(), m.id, 32);
  TEST_ASSERT_TRUE(check_message(&p[16], p.size() - 16, &p[0], pub.data()));
  TEST_ASSERT_TRUE(work_ok(m.id, 32, &p[p.size() - 32], 32, work_bits(8)));
}
static void test_announces_of_stock_rns() {   // for other names than lxmf.delivery, so checked by hand
  for (auto& v : ANNS) {
    Buf w = hex(v.wire), st = hex(v.stamp); const uint8_t* b = &w[19]; size_t r = w[0] & 0x20 ? 32 : 0;
    Buf s(w.begin() + 2, w.begin() + 18); s.insert(s.end(), b, b + 84 + r); s.insert(s.end(), b + 84 + r + 64, (const uint8_t*)w.data() + w.size());
    TEST_ASSERT_TRUE(verify(b, s.data(), s.size(), b + 84 + r));
    TEST_ASSERT_TRUE(work_ok(s.data(), ANNOUNCE_WORK, st.data(), st.size(), WORK_ANNOUNCE)); st[3] ^= 1;
    TEST_ASSERT_FALSE(work_ok(s.data(), ANNOUNCE_WORK, st.data(), st.size(), WORK_ANNOUNCE));
    Announce a; TEST_ASSERT_FALSE(parse_announce(w.data(), w.size(), a));
  }
}
static void test_work_is_found_for_every_size() {
  uint8_t m[96], seed[8] = {1, 2, 3};  for (int i = 0; i < 96; i++) m[i] = (uint8_t)(i * 3);
  for (size_t n = 1; n <= 96; n++) for (size_t len : {14, 32}) {
    Work w; w.start(m, n, len, work_bits(6), seed); int slices = 0; while (!w.run(10)) TEST_ASSERT_LESS_THAN(500, ++slices);
    TEST_ASSERT_TRUE(work_ok(m, n, w.stamp(), len, work_bits(6)));
  }
}
static void test_announce_there_and_back() {
  Identity me; me.from_private(hex(IDS[0].prv).data()); uint8_t rnd[5] = {1, 2, 3, 4, 5}, st[14] = {9}, pkt[MTU]; Announce a;
  size_t n = build_announce(me, "Zo\xC3\xAB", nullptr, rnd, 1766000000, st, false, pkt);
  TEST_ASSERT_TRUE(parse_announce(pkt, n, a)); TEST_ASSERT_EQUAL_STRING("Zo\xC3\xAB", a.name); TEST_ASSERT_EQUAL(1766000000, a.time); TEST_ASSERT_EQUAL(1, a.hops); TEST_ASSERT_EQUAL(0, a.cost); TEST_ASSERT_FALSE(a.has_via);
  for (size_t i = 2; i < n; i++) if (i != 18) { pkt[i] ^= 4; TEST_ASSERT_FALSE(parse_announce(pkt, n, a)); pkt[i] ^= 4; }
  for (size_t i = 0; i < n; i++) TEST_ASSERT_FALSE(parse_announce(pkt, i, a));
  TEST_ASSERT_FALSE(a.has_ratchet); uint8_t key[32]; memset(key, 0x5A, 32); n = build_announce(me, "Zo", key, rnd, 1766000000, st, false, pkt);
  TEST_ASSERT_TRUE(parse_announce(pkt, n, a)); TEST_ASSERT_TRUE(a.has_ratchet); SAME(key, a.ratchet, 32); TEST_ASSERT_EQUAL_STRING("Zo", a.name);
  pkt[0] ^= 0x20; TEST_ASSERT_FALSE(parse_announce(pkt, n, a));
  n = build_announce(me, "a name far too long for the thirty-two bytes there are", nullptr, rnd, 5, st, true, pkt);
  TEST_ASSERT_TRUE(parse_announce(pkt, n, a)); TEST_ASSERT_EQUAL(31, strlen(a.name)); TEST_ASSERT_EQUAL(CTX_PATH_RESPONSE, pkt[18]);
}
static void test_text_is_cleaned() {
  char o[8];
  auto c = [&](const char* s, bool lines) { copy_text(o, sizeof o, (const uint8_t*)s, strlen(s), lines); return std::string(o); };
  TEST_ASSERT_EQUAL_STRING("abc", c("a\x01" "b\x7F" "c", false).c_str()); TEST_ASSERT_EQUAL_STRING("a\nb", c("a\r\nb", true).c_str()); TEST_ASSERT_EQUAL_STRING("ab", c("a\nb", false).c_str());
  TEST_ASSERT_EQUAL_STRING("123456", c("123456\xC3\xAB", false).c_str()); TEST_ASSERT_EQUAL_STRING("xy", c("x\xC3y\xE2\x82", false).c_str());
}

// ---- several clients ----
struct Net;
struct Client : Host, Events {
  Net* net; Node* node; int who; std::map<std::string, Buf> files; uint32_t rng; bool busy = false;
  std::vector<std::string> got; std::map<uint32_t, std::vector<Sent>> sent; uint8_t attempts = 0; int packets = 0, announces = 0, saves = 0;
  Client(Net* n, int w, bool worked = true);
  ~Client() { delete node; }
  void restart();
  bool send(const uint8_t* p, size_t n) override;
  void random(uint8_t* o, size_t n) override { while (n--) { rng = rng * 1664525u + 1013904223u; *o++ = (uint8_t)(rng >> 24); } }
  size_t load(const char* f, uint8_t* o, size_t cap) override { auto& b = files[f]; if (!b.empty()) memcpy(o, b.data(), b.size() < cap ? b.size() : cap); return b.size(); }
  bool save(const char* f, const uint8_t* d, size_t n) override { files[f] = Buf(d, d + n); saves++; return true; }
  void onMessage(const Incoming& m) override {
    got.push_back(m.text); last_rx = m.rx; verified = m.verified; over_link = m.link; image = m.image ? Buf(m.image, m.image + m.image_len) : Buf(); image_type = m.image_type;
    reaction = m.reaction_to ? m.reaction : ""; if (m.reaction_to) reaction_to = Buf(m.reaction_to, m.reaction_to + 32); if (!m.reaction_to) last_id = Buf(m.id, m.id + 32); if (m.verified) node->addContact(m.from);
  }
  uint8_t* grab(size_t n) override { if (n > room) return nullptr; lent++; return (uint8_t*)malloc(n); }
  void drop(uint8_t* p) override { lent--; free(p); }
  void onTransfer(size_t d, size_t t) override { done = d; total = t; }
  Rx last_rx = {}; bool verified = false, over_link = false; Buf image; std::string image_type, reaction; Buf reaction_to, last_id; size_t room = 1 << 20, done = 0, total = 0; int lent = 0;
  void onDelivery(uint32_t t, Sent s, uint8_t a, const Rx* r) override { sent[t].push_back(s); attempts = a; if (r) last_rx = *r; }
  Sent last(uint32_t t) { return sent[t].empty() ? Sent::TRYING : sent[t].back(); }
};
struct Net {
  uint32_t now = 1000; std::vector<Client*> all; std::vector<std::pair<Client*, Buf>> air;
  std::vector<Buf> log; std::function<bool(const Buf&, Client* to)> lose = [](const Buf&, Client*) { return false; };
  void run(uint32_t ms) {
    for (uint32_t end = now + ms; now != end; now += 50) {
      auto a = std::move(air); air.clear();
      for (auto& p : a) for (auto* c : all) if (c != p.first && !lose(p.second, c)) c->node->receive(p.second.data(), p.second.size(), now);
      for (auto* c : all) c->node->loop(now);
    }
  }
};
static const char* STAMPS[] = {"01000000000000000000006457ef", "02000000000000000000002e4435", "03000000000000000000001ceee4"};
Client::Client(Net* n, int w, bool worked) : net(n), who(w), rng(w * 7919u) {
  Buf me = {1}; for (int i = 0; i < 64; i++) me.push_back((uint8_t)(w * 37 + i * 11));
  me.resize(1 + 64 + 32); me.push_back(worked); Buf s = hex(STAMPS[w - 1]); me.insert(me.end(), s.begin(), s.end()); me.resize(me.size() + 8 + 8 + 1 + Node::RATCHETS * 32);
  files["me"] = me; node = nullptr; restart(); net->all.push_back(this);
}
void Client::restart() { delete node; node = new Node(); node->tries_per_loop = 3000; node->begin(this, this, net->now); }
bool Client::send(const uint8_t* p, size_t n) {
  TEST_ASSERT_LESS_OR_EQUAL(MTU, n); if (busy) return false;
  net->log.push_back(Buf(p, p + n)); net->air.push_back({this, net->log.back()}); packets++; announces += (p[0] & 3) == 1; return true;
}
static bool is(const Buf& p, int type) { return (p[0] & 3) == type; }

static void test_two_people_talk() {
  Net net; Client a(&net, 1), b(&net, 2); a.node->setName("Alice"); b.node->setName("Bob"); net.run(1000);
  const Peer* p = a.node->find(b.node->address()); TEST_ASSERT_NOT_NULL(p); TEST_ASSERT_EQUAL_STRING("Bob", p->name);
  TEST_ASSERT_TRUE(a.node->addContact(p->addr));
  uint32_t t = a.node->send(p->addr, "hello\nthere \xF0\x9F\x98\x80"); TEST_ASSERT_NOT_EQUAL(0, t); TEST_ASSERT_TRUE(a.sent.empty());
  net.run(1000); TEST_ASSERT_EQUAL(1, b.got.size()); TEST_ASSERT_EQUAL_STRING("hello\nthere \xF0\x9F\x98\x80", b.got[0].c_str());
  TEST_ASSERT_TRUE(a.last(t) == Sent::DELIVERED); TEST_ASSERT_EQUAL(1, a.attempts);
  std::string full(TEXT_MAX, 'x'); t = b.node->send(a.node->address(), full.c_str()); net.run(1000);
  TEST_ASSERT_EQUAL_STRING(full.c_str(), a.got.at(0).c_str()); TEST_ASSERT_TRUE(b.last(t) == Sent::DELIVERED);
  TEST_ASSERT_EQUAL(0, b.node->send(a.node->address(), (full + "x").c_str())); TEST_ASSERT_EQUAL(0, b.node->send(a.node->address(), ""));
  uint8_t nobody[HASH] = {1}; TEST_ASSERT_EQUAL(0, a.node->send(nobody, "x")); TEST_ASSERT_FALSE(a.node->addContact(a.node->address()));
}
static void test_reactions() {
  Net net; Client a(&net, 1), b(&net, 2); a.node->setName("Alice"); b.node->setName("Bob"); net.run(1000);
  a.node->addContact(b.node->address()); a.node->send(b.node->address(), "which way?"); net.run(1000);
  TEST_ASSERT_EQUAL(32, b.last_id.size());
  uint32_t t = b.node->react(a.node->address(), b.last_id.data(), "\xF0\x9F\x91\x8D"); TEST_ASSERT_NOT_EQUAL(0, t); net.run(1000);
  TEST_ASSERT_TRUE(b.last(t) == Sent::DELIVERED); TEST_ASSERT_EQUAL_STRING("\xF0\x9F\x91\x8D", a.reaction.c_str()); TEST_ASSERT_EQUAL_STRING("", a.got.back().c_str());
  TEST_ASSERT_EQUAL(32, a.reaction_to.size()); SAME(b.last_id.data(), a.reaction_to.data(), 32);
  std::string full(REACTION_MAX, 'x'); TEST_ASSERT_NOT_EQUAL(0, b.node->react(a.node->address(), b.last_id.data(), full.c_str())); net.run(1000);
  TEST_ASSERT_EQUAL_STRING(full.c_str(), a.reaction.c_str());
  TEST_ASSERT_EQUAL(0, b.node->react(a.node->address(), b.last_id.data(), (full + "x").c_str())); TEST_ASSERT_EQUAL(0, b.node->react(a.node->address(), b.last_id.data(), ""));
}
static void test_lost_packets_are_sent_again() {
  Net net; Client a(&net, 1), b(&net, 2); a.node->setName("Alice"); b.node->setName("Bob"); net.run(1000);
  int data = 0; net.lose = [&](const Buf& p, Client*) { return is(p, 0) && p[2] != 0x6b && ++data <= 2; };
  uint32_t t = a.node->send(b.node->address(), "third time lucky"); net.run(60000);
  TEST_ASSERT_EQUAL(1, b.got.size()); TEST_ASSERT_TRUE(a.last(t) == Sent::DELIVERED); TEST_ASSERT_EQUAL(3, a.attempts);
  int proofs = 0; net.lose = [&](const Buf& p, Client*) { return is(p, 3) && ++proofs <= 2; };      // the proofs are lost: shown once only
  t = a.node->send(b.node->address(), "once"); net.run(60000);
  TEST_ASSERT_EQUAL(2, b.got.size()); TEST_ASSERT_TRUE(a.last(t) == Sent::DELIVERED);
  t = a.node->send(b.node->address(), "once"); net.run(5000); TEST_ASSERT_EQUAL(3, b.got.size());   // the same words again are a new message
}
static void test_nobody_answers_then_a_late_proof() {
  Net net; Client a(&net, 1), b(&net, 2); a.node->setName("Alice"); b.node->setName("Bob"); net.run(1000);
  std::vector<Buf> held; net.lose = [&](const Buf& p, Client* to) { if (is(p, 3) && to == &a) { held.push_back(p); return true; } return false; };
  uint32_t t = a.node->send(b.node->address(), "anyone?"), u = a.node->send(b.node->address(), "second"); net.run(5000); TEST_ASSERT_EQUAL(1, a.sent.size());   // in order, one at a time
  net.run(130000); TEST_ASSERT_TRUE(a.last(t) == Sent::FAILED); TEST_ASSERT_EQUAL(5 + 1, a.sent[t].size()); TEST_ASSERT_EQUAL(1, b.got.size() - 1);
  Buf bad = held[0]; bad[40] ^= 1; a.node->receive(bad.data(), bad.size(), net.now); TEST_ASSERT_TRUE(a.last(t) == Sent::FAILED);
  a.node->receive(held[0].data(), held[0].size(), net.now); TEST_ASSERT_TRUE(a.last(t) == Sent::DELIVERED); (void)u;
}
static void test_a_restart_keeps_everything() {
  Net net; Client a(&net, 1), b(&net, 2); a.node->setName("Alice"); b.node->setName("Bob"); net.run(1000);
  a.node->addContact(b.node->address()); Buf addr(a.node->address(), a.node->address() + HASH);
  a.restart(); SAME(addr.data(), a.node->address(), HASH); TEST_ASSERT_EQUAL_STRING("Alice", a.node->name()); TEST_ASSERT_TRUE(a.node->ready());
  const Peer* p = a.node->find(b.node->address()); TEST_ASSERT_TRUE(p && p->contact && p->has_key && !p->heard_ms); TEST_ASSERT_EQUAL_STRING("Bob", p->name);
  size_t before = net.log.size(); uint32_t t = a.node->send(p->addr, "back again"); net.run(30000);    // asks for the way, then sends
  TEST_ASSERT_TRUE(a.last(t) == Sent::DELIVERED); TEST_ASSERT_EQUAL(1, b.got.size());
  bool asked = false; for (size_t i = before; i < net.log.size(); i++) if (net.log[i][2] == 0x6b) { asked = true; TEST_ASSERT_EQUAL(19 + 64, net.log[i].size()); Buf m(&net.log[i][19], &net.log[i][19] + 16); m.insert(m.end(), &net.log[i][19 + 32], &net.log[i][19 + 48]); TEST_ASSERT_TRUE(work_ok(m.data(), 32, &net.log[i][19 + 50], 14, WORK_PATH)); }
  TEST_ASSERT_TRUE(asked);
  a.node->removeContact(p->addr); a.restart(); TEST_ASSERT_NULL(a.node->find(b.node->address()));
  a.files["me"].resize(50); a.restart(); TEST_ASSERT_EQUAL(50, a.files["me-unreadable"].size()); TEST_ASSERT_FALSE(a.node->ready());
}
static void test_a_message_from_someone_unknown() {
  Net net; Client a(&net, 1), b(&net, 2); b.node->setName("Bob"); net.run(1000);                     // Alice has not announced herself
  TEST_ASSERT_NULL(b.node->find(a.node->address()));
  uint32_t t = a.node->send(b.node->address(), "it's me"); net.run(5000); TEST_ASSERT_EQUAL(0, b.got.size()); TEST_ASSERT_TRUE(a.last(t) == Sent::TRYING);
  net.run(30000); TEST_ASSERT_EQUAL(1, b.got.size()); TEST_ASSERT_TRUE(a.last(t) == Sent::DELIVERED); TEST_ASSERT_EQUAL(2, a.attempts);
}
static void test_an_address_typed_in() {
  Net net; Client a(&net, 1), b(&net, 2); net.run(1000);
  TEST_ASSERT_TRUE(a.node->addContact(b.node->address())); uint32_t t = a.node->send(b.node->address(), "found you"); net.run(60000);
  TEST_ASSERT_EQUAL(1, b.got.size()); TEST_ASSERT_TRUE(a.last(t) == Sent::DELIVERED);
  uint8_t nobody[HASH] = {7}; TEST_ASSERT_TRUE(a.node->addContact(nobody)); t = a.node->send(nobody, "x"); net.run(60000); TEST_ASSERT_TRUE(a.last(t) == Sent::FAILED);
}
static Buf stranger(int seed, const char* name, uint64_t time, uint8_t cost = 0, uint8_t* key = nullptr) {
  uint8_t k[64]; for (int i = 0; i < 64; i++) k[i] = (uint8_t)(seed * 13 + i * 5 + (seed >> 4)); if (key) memcpy(key, k, 64);
  Identity me; me.from_private(k); uint8_t w[ANNOUNCE_WORK]; announce_work(me, w); Buf app = {0x94, 0xC4, (uint8_t)strlen(name)}; app.insert(app.end(), name, name + strlen(name));
  if (cost) app.push_back(cost); else app.push_back(0xC0);
  app.push_back(0x90); app.push_back(0xC0);
  uint8_t rnd[10] = {(uint8_t)seed, (uint8_t)time}; for (int i = 0; i < 5; i++) rnd[5 + i] = (uint8_t)(time >> (32 - 8 * i));
  Buf s(w, w + sizeof w); s.insert(s.end(), rnd, rnd + 10); s.insert(s.end(), app.begin(), app.end()); uint8_t sig[64]; me.sign(s.data(), s.size(), sig);
  Buf p = {0x51 | 0x00, 0x02}; for (int i = 0; i < 16; i++) p.push_back(0xEE);                       // came through a relay, two hops behind it
  p.insert(p.end(), w, w + 16); p.push_back(0); p.insert(p.end(), w + 16, w + sizeof w); p.insert(p.end(), rnd, rnd + 10); p.insert(p.end(), sig, sig + 64); p.insert(p.end(), app.begin(), app.end());
  return p;
}
static void hear(Client& c, const Buf& p) { c.node->receive(p.data(), p.size(), c.net->now); }

static void test_work_for_those_who_ask_and_relays() {
  Net net; Client a(&net, 1); uint8_t key[64]; Buf ann = stranger(5, "Strict", 1766000000, 10, key); hear(a, ann); Identity him; him.from_private(key); const uint8_t* addr = &ann[18];
  const Peer* p = a.node->find(addr); TEST_ASSERT_NOT_NULL(p); TEST_ASSERT_EQUAL(10, p->cost); TEST_ASSERT_EQUAL(3, p->hops); TEST_ASSERT_TRUE(p->has_via);
  std::string full(TEXT_MAX, 'y'); TEST_ASSERT_NOT_EQUAL(0, a.node->send(addr, full.c_str())); net.run(2000);
  Buf pkt = net.log.back(); TEST_ASSERT_LESS_OR_EQUAL(MTU, pkt.size()); TEST_ASSERT_EQUAL(0x50, pkt[0]); TEST_ASSERT_EQUAL(0xEE, pkt[2]); SAME(addr, &pkt[18], 16);
  int n = token_open(him, &pkt[35], pkt.size() - 35); TEST_ASSERT_GREATER_THAN(0, n); Message m; TEST_ASSERT_TRUE(parse_message(&pkt[35 + 48], n, addr, m));
  TEST_ASSERT_TRUE(work_ok(m.id, 32, &pkt[35 + 48 + n - 32], 32, work_bits(10)));
  Identity alice; alice.from_private(&a.files["me"][1]); TEST_ASSERT_TRUE(check_message(&pkt[35 + 48], n, addr, alice.pub));
  Buf greedy = stranger(6, "Greedy", 1766000000, 40); hear(a, greedy); TEST_ASSERT_EQUAL(0, a.node->send(&greedy[18], "x"));
}
static Announce last_announce(Net& net) { Announce x; TEST_ASSERT_TRUE(parse_announce(net.log.back().data(), net.log.back().size(), x)); return x; }
static void test_our_ratchets() {
  Net net; Client a(&net, 1), b(&net, 2); b.node->setName("Bob"); a.node->setTime(1766000000); a.node->setName("Alice"); net.run(1000);
  hear(b, net.log.front()); Announce first; for (auto& p : net.log) { Announce x; if (parse_announce(p.data(), p.size(), x) && !memcmp(x.dest, a.node->address(), HASH)) first = x; }
  TEST_ASSERT_TRUE(first.has_ratchet); SAME(first.ratchet, b.node->find(a.node->address())->ratchet, 32);
  // A message to the ratchet cannot be read with the long-lived key: that is what it is for.
  size_t before = net.log.size(); b.node->send(a.node->address(), "one"); net.run(1000); TEST_ASSERT_EQUAL(1, a.got.size());
  Identity me; me.from_private(&a.files["me"][1]); Buf pkt; for (size_t i = before; i < net.log.size() && pkt.empty(); i++) if (is(net.log[i], 0) && !memcmp(&net.log[i][2], a.node->address(), HASH)) pkt = net.log[i];
  Buf t(pkt.begin() + 19, pkt.end()), u = t; TEST_ASSERT_EQUAL(-1, token_open(me, t.data(), t.size())); TEST_ASSERT_TRUE(t == u);
  // Kept over a restart, changed after a day, and the old ones still work: every one there is room for, and the long-lived key.
  a.restart(); a.node->setTime(1766003000); net.run(1000); SAME(first.ratchet, last_announce(net).ratchet, 32);
  auto from_bob = [&](const uint8_t* key, const char* text) {
    Identity bob; bob.from_private(&b.files["me"][1]); uint8_t body[BODY_MAX], id[32], eph[48], tok[MTU], out[MTU]; b.random(eph, 48);
    size_t n = build_message(bob, b.node->address(), a.node->address(), 1766000000, text, strlen(text), body, id);
    n = token_seal(key, me.hash, eph, eph + 32, body, n, tok); n = build_data(a.node->address(), nullptr, tok, n, out); size_t had = a.got.size();
    a.node->receive(out, n, net.now); return a.got.size() - had;
  };
  Announce now = first;
  for (int day = 1; day <= Node::RATCHETS; day++) {
    char text[8]; snprintf(text, sizeof text, "d%d", day); TEST_ASSERT_EQUAL(1, from_bob(first.ratchet, text));
    a.node->setTime(1766003000 + day * 90000); a.node->announce(); net.run(11000); Announce x = last_announce(net); TEST_ASSERT_TRUE(memcmp(x.ratchet, now.ratchet, 32)); now = x;
  }
  TEST_ASSERT_EQUAL(0, from_bob(first.ratchet, "too old")); TEST_ASSERT_EQUAL(1, from_bob(now.ratchet, "newest")); TEST_ASSERT_EQUAL(1, from_bob(me.pub, "long-lived"));
}
static void test_less_than_one_bit_is_no_work() {   // SPEC 5.7.4
  Net net; Client a(&net, 1); uint8_t key[64]; stranger(9, "Half", 1766000000, 0, key); Identity him; him.from_private(key);
  for (double cost : {0.0, 0.5, 1.0, 8.5, -3.0}) {
    uint8_t w[ANNOUNCE_WORK]; announce_work(him, w); uint64_t v; memcpy(&v, &cost, 8); Buf app = {0x94, 0xC0, 0xC0, 0x90, 0xCB}; for (int i = 7; i >= 0; i--) app.push_back((uint8_t)(v >> (8 * i)));
    uint8_t rnd[10] = {1}, sig[64]; Buf s(w, w + sizeof w); s.insert(s.end(), rnd, rnd + 10); s.insert(s.end(), app.begin(), app.end()); him.sign(s.data(), s.size(), sig);
    Buf p = {0x01, 0x00}; p.insert(p.end(), w, w + 16); p.push_back(0); p.insert(p.end(), w + 16, w + sizeof w); p.insert(p.end(), rnd, rnd + 10); p.insert(p.end(), sig, sig + 64); p.insert(p.end(), app.begin(), app.end());
    Announce x; TEST_ASSERT_TRUE(parse_announce(p.data(), p.size(), x)); TEST_ASSERT_EQUAL(cost == 8.5 ? 9 : cost == 1.0 ? 1 : 0, x.cost);
    p[1] = 128; hear(a, p); TEST_ASSERT_NULL(a.node->find(w)); p[1] = 127; Client c(&net, 3); hear(c, p); TEST_ASSERT_NOT_NULL(c.node->find(w)); net.all.pop_back();   // 128 hops: malformed
  }
}
static void test_a_new_way_is_waited_for() {   // the third attempt goes the new way, once that is known
  Net net; Client a(&net, 1); Buf ann = stranger(5, "Far", 1766000000); hear(a, ann); a.node->send(&ann[18], "x");
  auto sent = [&] { int n = 0; for (auto& p : net.log) n += is(p, 0) && p[2] != 0x6b; return n; };
  while (sent() < 2) net.run(50);
  bool asked = false; for (int i = 0; i < 500 && !asked; i++) { net.run(50); for (auto& p : net.log) asked |= p[2] == 0x6b; }
  TEST_ASSERT_TRUE(asked); TEST_ASSERT_EQUAL(2, sent()); net.run(1000); TEST_ASSERT_EQUAL(2, sent());
  Buf again = stranger(5, "Far", 1766000050); for (int i = 0; i < 16; i++) again[2 + i] = 0xDD;       // now through another relay
  hear(a, again); net.run(100); TEST_ASSERT_EQUAL(3, sent()); TEST_ASSERT_EQUAL(0xDD, net.log.back()[2]);
}
static void test_the_clock() {
  Net net; Client a(&net, 1); TEST_ASSERT_EQUAL(0, a.node->now());
  hear(a, stranger(1, "boot time", 4000)); TEST_ASSERT_EQUAL(0, a.node->now());
  hear(a, stranger(2, "right", 1766000000)); TEST_ASSERT_EQUAL(1766000000, a.node->now());
  hear(a, stranger(3, "wrong", 2766000000u)); TEST_ASSERT_EQUAL(1766000000, a.node->now());           // one wrong clock does nothing
  net.run(10000); TEST_ASSERT_UINT32_WITHIN(1, 1766000010, a.node->now());
  a.node->setTime(1766000500); TEST_ASSERT_EQUAL(1766000500, a.node->now());
  a.node->setName("A"); net.run(100); Announce x; TEST_ASSERT_TRUE(parse_announce(net.log.back().data(), net.log.back().size(), x)); TEST_ASSERT_UINT32_WITHIN(1, 1766000500, x.time);
  a.restart(); net.run(100); uint64_t t = x.time; TEST_ASSERT_TRUE(parse_announce(net.log.back().data(), net.log.back().size(), x)); TEST_ASSERT_TRUE(x.time > t);   // never earlier, also without a clock
}
static void test_a_crowd() {
  Net net; Client a(&net, 1); int added = 0;
  for (int i = 0; i < 100; i++) { net.now += 50; Buf s = stranger(i, "x", 1766000000); hear(a, s); if (i < 40) added += a.node->addContact(&s[18]); }
  TEST_ASSERT_EQUAL(32, added); int n = 0, c = 0; for (int i = 0; i < a.node->peerCount(); i++) if (auto* p = a.node->peer(i)) { n++; c += p->contact; }
  TEST_ASSERT_EQUAL(64, n); TEST_ASSERT_EQUAL(32, c); TEST_ASSERT_NOT_NULL(a.node->find(&stranger(99, "x", 1766000000)[18]));
  a.restart(); c = 0; for (int i = 0; i < a.node->peerCount(); i++) if (auto* p = a.node->peer(i)) c += p->contact; TEST_ASSERT_EQUAL(32, c);
}
static void test_old_announces_change_nothing() {
  Net net; Client a(&net, 1); Buf p = stranger(5, "New", 1766000100), q = stranger(5, "Old", 1766000000); hear(a, p); hear(a, q); TEST_ASSERT_EQUAL_STRING("New", a.node->find(&p[18])->name);
}
static void test_we_do_not_talk_too_much() {
  Net net; Client a(&net, 1); a.node->setName("Alice"); for (int i = 0; i < 100; i++) { a.node->announce(); net.run(100); }
  TEST_ASSERT_EQUAL(1, a.announces); net.run(1000); TEST_ASSERT_EQUAL(2, a.announces);
  Buf ask = {0x08, 0}; ask.insert(ask.end(), PATH_REQUEST_DEST, PATH_REQUEST_DEST + 16); ask.push_back(0); ask.insert(ask.end(), a.node->address(), a.node->address() + 16); ask.resize(19 + 48, 0x33);
  net.run(20000); hear(a, ask); net.run(20000); TEST_ASSERT_EQUAL(3, a.announces); TEST_ASSERT_EQUAL(CTX_PATH_RESPONSE, net.log.back()[18]); hear(a, ask); net.run(20000); TEST_ASSERT_EQUAL(3, a.announces);
  net.run(30 * 60000); TEST_ASSERT_EQUAL(4, a.announces);
}
static void test_a_busy_radio() {
  Net net; Client a(&net, 1), b(&net, 2); a.node->setName("Alice"); b.node->setName("Bob"); net.run(1000);
  a.busy = true; uint32_t t = a.node->send(b.node->address(), "wait"); net.run(30000); TEST_ASSERT_TRUE(a.sent[t].empty());
  a.busy = false; net.run(3000); TEST_ASSERT_TRUE(a.last(t) == Sent::DELIVERED); TEST_ASSERT_EQUAL(1, a.attempts);
}
static void test_many_at_once() {
  Net net; Client a(&net, 1), b(&net, 2), c(&net, 3); a.node->setName("A"); b.node->setName("B"); c.node->setName("C"); net.run(1000); std::vector<uint32_t> t;
  for (int i = 0; i < 4; i++) { t.push_back(a.node->send(b.node->address(), ("b" + std::to_string(i)).c_str())); t.push_back(a.node->send(c.node->address(), ("c" + std::to_string(i)).c_str())); }
  TEST_ASSERT_EQUAL(0, a.node->send(b.node->address(), "one too many")); net.run(5000); for (auto x : t) TEST_ASSERT_TRUE(a.last(x) == Sent::DELIVERED);
  for (int i = 0; i < 4; i++) { TEST_ASSERT_EQUAL_STRING(("b" + std::to_string(i)).c_str(), b.got[i].c_str()); TEST_ASSERT_EQUAL_STRING(("c" + std::to_string(i)).c_str(), c.got[i].c_str()); }
  TEST_ASSERT_NOT_EQUAL(0, a.node->send(b.node->address(), "room again"));
}
static void test_garbage() {   // damaged versions of real packets; fuzz/fuzz_lxmf.cpp goes further
  Net net; Client a(&net, 1), b(&net, 2); a.node->setName("A"); b.node->setName("B"); net.run(1000); a.node->send(b.node->address(), "x"); net.run(1000);
  auto log = net.log; uint32_t r = 1; size_t got = b.got.size();
  for (int i = 0; i < 3000; i++) { Buf p = log[i % log.size()]; for (int k = 0; k < 3; k++) { r = r * 1103515245u + 12345; p[(r >> 8) % p.size()] ^= (uint8_t)(r >> 16) | 1; } if (i % 3 == 0) p.resize((r >> 4) % p.size() + 1); hear(b, p); hear(a, p); }
  TEST_ASSERT_EQUAL(got, b.got.size());
}

// ---- links ----
// Someone who opens a link and sends one message over it, over a radio that needs `airtime` ms per
// packet and does nothing else meanwhile.
struct Caller {
  Client& c; Net& net; Identity me; uint8_t addr[HASH], id[HASH], keys[64]; bool open = false;
  std::vector<Buf> parts; uint8_t salt[4] = {9, 8, 7, 6}, hash[32], proof[32]; uint32_t airtime = 0, free_at = 0; size_t seen = 0;
  std::vector<std::pair<uint32_t, Buf>> way; int sent = 0, wants = 0, stopped = 0, proofs = 0; std::function<bool(int)> lose = [](int) { return false; };
  Caller(Client& to, int seed) : c(to), net(*to.net) { uint8_t k[64]; for (int i = 0; i < 64; i++) k[i] = (uint8_t)(seed * 31 + i * 5); me.from_private(k); dest_hash(DELIVERY_NAME, me.hash, addr); }
  void put(const Buf& p) { free_at = (free_at > net.now ? free_at : net.now) + airtime; way.push_back({free_at, p}); }
  void say(uint8_t ctx, const Buf& d) { uint8_t iv[16] = {1}, tok[MTU], pkt[MTU]; size_t n = link_seal(keys, iv, d.data(), d.size(), tok); put(Buf(pkt, pkt + build_link_packet(false, id, ctx, tok, n, pkt))); }
  void call(uint32_t mtu = 500) {
    Buf p = {0x02, 0x00}; p.insert(p.end(), c.node->address(), c.node->address() + HASH); p.push_back(0);
    uint8_t prv[32] = {5, 6, (uint8_t)net.now}, pub[32]; crypto_x25519_public_key(pub, prv); p.insert(p.end(), pub, pub + 32); p.insert(p.end(), me.pub + 32, me.pub + 64);
    if (mtu) { p.push_back(0x20 | mtu >> 16); p.push_back((uint8_t)(mtu >> 8)); p.push_back((uint8_t)mtu); }
    mesh::RnsPacket h; mesh::rns_parse(p.data(), (uint16_t)p.size(), &h); mesh::rns_link_id(h, id);
    seen = net.log.size(); c.node->receive(p.data(), p.size(), net.now);
    TEST_ASSERT_EQUAL(seen + 1, net.log.size()); const Buf a = net.log.back(); seen++;
    TEST_ASSERT_EQUAL(19 + (mtu ? 99 : 96), a.size()); TEST_ASSERT_EQUAL_HEX8(0x0F, a[0]); SAME(id, &a[2], HASH); TEST_ASSERT_EQUAL_HEX8(0xFF, a[18]);
    Buf m(id, id + HASH); m.insert(m.end(), a.begin() + 83, a.begin() + 115); Identity them; them.from_private(&c.files["me"][1]);
    m.insert(m.end(), them.pub + 32, them.pub + 64); m.insert(m.end(), a.begin() + 115, a.end()); TEST_ASSERT_TRUE(verify(them.pub, m.data(), m.size(), &a[19]));
    link_keys(prv, &a[83], id, keys); open = true; say(CTX_RTT, {0xCB, 0, 0, 0, 0, 0, 0, 0, 0});
  }
  Buf message(const char* text, size_t image) {
    Buf p = {0x94, 0xCB, 0x41, 0xDA, 0, 0, 0, 0, 0, (uint8_t)image, 0xC4, 0, 0xC4, (uint8_t)strlen(text)}; p.insert(p.end(), text, text + strlen(text));
    if (image) { for (int b : {0x81, 0x06, 0x92, 0xA3, (int)'j', (int)'p', (int)'g', 0xC6, 0, (int)(image >> 16), (int)(image >> 8 & 255), (int)(image & 255)}) p.push_back((uint8_t)b); for (size_t i = 0; i < image; i++) p.push_back((uint8_t)(i * 7 + i / 251)); } else p.push_back(0x80);
    Buf m(c.node->address(), c.node->address() + HASH); m.insert(m.end(), addr, addr + HASH); Buf s = m; s.insert(s.end(), p.begin(), p.end()); uint8_t mid[32], sig[64]; mesh::sha256(s.data(), s.size(), mid);
    s.insert(s.end(), mid, mid + 32); me.sign(s.data(), s.size(), sig); m.insert(m.end(), sig, sig + 64); m.insert(m.end(), p.begin(), p.end()); return m;
  }
  static void be(Buf& b, char k, uint32_t v) { b.push_back(0xA1); b.push_back(k); b.push_back(0xCE); for (int i = 24; i >= 0; i -= 8) b.push_back((uint8_t)(v >> i)); }
  static void bin(Buf& b, char k, const uint8_t* d, size_t n) { b.push_back(0xA1); b.push_back(k); b.push_back(0xC5); b.push_back((uint8_t)(n >> 8)); b.push_back((uint8_t)n); b.insert(b.end(), d, d + n); }
  Buf map(size_t from) { Buf m; for (size_t i = from; i < parts.size() && i < from + MAP_MAX; i++) { Bytes b[2] = {{parts[i].data(), parts[i].size()}, {salt, 4}}; uint8_t h[32]; sha256(b, 2, h); m.insert(m.end(), h, h + 4); } return m; }
  void offer(const Buf& body, size_t sdu = 464, uint32_t flags = 1, bool no_map = false, bool wrong = false) {
    Bytes a[2] = {{body.data(), body.size()}, {salt, 4}}; sha256(a, 2, hash); a[1] = {hash, 32}; sha256(a, 2, proof);
    Buf plain(4, 0x55); plain.insert(plain.end(), body.begin(), body.end()); if (wrong) plain.back() ^= 1;
    Buf t((plain.size() / 16 + 1) * 16 + 48); uint8_t iv[16] = {3}; link_seal(keys, iv, plain.data(), plain.size(), t.data());
    parts.clear(); for (size_t o = 0; o < t.size(); o += sdu) parts.push_back(Buf(t.begin() + o, t.begin() + (o + sdu < t.size() ? o + sdu : t.size())));
    Buf d = {0x8B}; be(d, 't', (uint32_t)t.size()); be(d, 'd', (uint32_t)body.size()); be(d, 'n', (uint32_t)parts.size()); bin(d, 'h', hash, 32); bin(d, 'r', salt, 4); bin(d, 'o', hash, 32);
    be(d, 'i', 1); be(d, 'l', 1); d.push_back(0xA1); d.push_back('q'); d.push_back(0xC0); be(d, 'f', flags); Buf m = no_map ? Buf() : map(0); bin(d, 'm', m.data(), m.size()); say(CTX_OFFER, d);
  }
  void answer(const Buf& p) {
    if (p.size() < 19 || memcmp(&p[2], id, HASH)) return;
    if (p[18] == CTX_WHOLE) { TEST_ASSERT_EQUAL(83, p.size()); SAME(hash, &p[19], 32); SAME(proof, &p[51], 32); proofs++; return; }
    if (p[18] == CTX_WE_STOP) { stopped++; return; }
    if (p[18] != CTX_WANT) return;
    Buf t(p.begin() + 19, p.end()); int n = link_open(keys, t.data(), t.size()); TEST_ASSERT_GREATER_THAN(0, n); const uint8_t* d = &t[16]; wants++;
    size_t o = d[0] == 0xFF ? 5 : 1; SAME(hash, d + o, 32); o += 32; Buf all; for (size_t i = 0; i < parts.size(); i += MAP_MAX) { Buf m = map(i); all.insert(all.end(), m.begin(), m.end()); }
    for (; o < (size_t)n; o += 4) for (size_t i = 0; i < parts.size(); i++) if (!memcmp(&all[i * 4], d + o, 4)) {
      sent++; if (lose(sent)) { free_at = (free_at > net.now ? free_at : net.now) + airtime; break; }
      uint8_t pkt[MTU]; put(Buf(pkt, pkt + build_link_packet(false, id, CTX_PART, parts[i].data(), parts[i].size(), pkt))); break;
    }
    if (d[0] >= 0xFE) {
      size_t seg = 0; if (d[0] == 0xFF) { for (size_t i = 0; i < parts.size(); i++) if (!memcmp(&all[i * 4], d + 1, 4)) seg = i + 1; TEST_ASSERT_EQUAL(0, seg % MAP_MAX); }
      Buf b(hash, hash + 32), m = map(seg); b.push_back(0x92); b.push_back((uint8_t)(seg / MAP_MAX)); b.push_back(0xC5); b.push_back((uint8_t)(m.size() >> 8)); b.push_back((uint8_t)m.size()); b.insert(b.end(), m.begin(), m.end()); say(CTX_MAP, b);
    }
  }
  void run(uint32_t ms) {
    for (uint32_t end = net.now + ms; (int32_t)(end - net.now) > 0;) {
      net.run(50); while (seen < net.log.size()) { const Buf p = net.log[seen++]; answer(p); }
      while (!way.empty() && way[0].first <= net.now) { Buf p = way[0].second; way.erase(way.begin()); Rx rx = {-63, 7.5f, true, 2, 0}; c.node->receive(p.data(), p.size(), net.now, rx); }
    }
  }
};
static Buf caller_announce(Caller& k, const char* name) { uint8_t p[MTU], r[5] = {1, 2, 3, 4, (uint8_t)k.net.now}, st[STAMP_NET] = {0}; return Buf(p, p + build_announce(k.me, name, nullptr, r, 1798000000 + k.net.now, st, false, p)); }

static void test_a_message_over_a_link() {
  for (uint32_t mtu : {500u, 8192u, 300u, 0u}) {
    Net net; Client a(&net, 1); a.node->setName("A"); net.run(1000); Caller k(a, 9); hear(a, caller_announce(k, "Kay"));
    k.call(mtu); k.run(100); Buf m = k.message("hello", 0); size_t before = net.log.size(); k.say(CTX_NONE, m); k.run(100);
    TEST_ASSERT_EQUAL(1, a.got.size()); TEST_ASSERT_EQUAL_STRING("hello", a.got[0].c_str()); TEST_ASSERT_TRUE(a.over_link && a.verified);
    TEST_ASSERT_EQUAL(-63, (int)a.last_rx.rssi); TEST_ASSERT_EQUAL(2, a.last_rx.mesh_hops); TEST_ASSERT_EQUAL(1, a.last_rx.hops);
    TEST_ASSERT_EQUAL(before + 1, net.log.size()); const Buf& p = net.log.back(); TEST_ASSERT_EQUAL(19 + 96, p.size()); TEST_ASSERT_EQUAL(0, p[18]);
    k.say(CTX_NONE, m); k.run(100); TEST_ASSERT_EQUAL(1, a.got.size()); TEST_ASSERT_EQUAL(before + 2, net.log.size());     // a repeat is proven, not shown
    Buf bad = m; bad[40] ^= 1; k.say(CTX_NONE, bad); k.run(100); TEST_ASSERT_EQUAL(before + 2, net.log.size());
    uint8_t ping = 0xFF, pkt[MTU]; k.put(Buf(pkt, pkt + build_link_packet(false, k.id, CTX_ALIVE, &ping, 1, pkt))); k.run(100); TEST_ASSERT_EQUAL_HEX8(0xFE, net.log.back()[19]); TEST_ASSERT_EQUAL(20, net.log.back().size());
    TEST_ASSERT_EQUAL(1, a.node->links()); k.say(CTX_CLOSE, Buf(k.id, k.id + HASH)); k.run(100); TEST_ASSERT_EQUAL(0, a.node->links());
  }
}
static void test_a_picture_over_a_slow_radio() {   // 4 s per packet, 90 KB: no part may be asked for twice
  Net net; Client a(&net, 1); a.node->announce_every_ms = 0; Caller k(a, 9); hear(a, caller_announce(k, "Kay")); k.airtime = 4000;
  k.call(); k.run(5000); k.offer(k.message("look", 90000)); k.run(15 * 60 * 1000);
  TEST_ASSERT_EQUAL(1, a.got.size()); TEST_ASSERT_EQUAL(90000, a.image.size()); TEST_ASSERT_EQUAL_STRING("jpg", a.image_type.c_str()); TEST_ASSERT_EQUAL_HEX8((uint8_t)(89999 * 7 + 89999 / 251), a.image.back());
  TEST_ASSERT_EQUAL(k.parts.size(), k.sent); TEST_ASSERT_EQUAL(2, k.proofs); TEST_ASSERT_EQUAL(0, a.lent); TEST_ASSERT_EQUAL(0, a.total);
  k.offer(k.message("look", 90000)); k.run(9000); TEST_ASSERT_EQUAL(3, k.proofs); TEST_ASSERT_EQUAL(1, a.got.size());    // offered again: the proof was lost
}
static void test_a_picture_with_losses() {
  for (int size : {100, 460, 5000, 34800, 40000}) {
    Net net; Client a(&net, 1); Caller k(a, 9); hear(a, caller_announce(k, "Kay")); k.airtime = 1000; k.lose = [](int n) { return n % 5 == 0; };
    k.call(); k.run(3000); k.offer(k.message("", (size_t)size), 464, 1, size == 40000); k.run(20 * 60 * 1000);
    TEST_ASSERT_EQUAL(size, a.image.size()); TEST_ASSERT_LESS_THAN((int)k.parts.size() * 3 / 2 + 4, k.sent); TEST_ASSERT_EQUAL(0, a.lent);
  }
}
static void test_transfers_that_do_not_work_out() {
  Net net; Client a(&net, 1); Caller k(a, 9); hear(a, caller_announce(k, "Kay")); k.call(); k.run(100); Buf m = k.message("", 9000);
  for (uint32_t flags : {3u, 5u, 33u, 0u}) { int n = k.stopped; k.offer(m, 464, flags); k.run(200); TEST_ASSERT_EQUAL(n + 1, k.stopped); }   // compressed, split, with metadata, plain
  a.room = 1000; k.offer(m); k.run(200); TEST_ASSERT_EQUAL(5, k.stopped); a.room = 1 << 20;
  k.offer(m, 464, 1, false, true); k.run(3000); TEST_ASSERT_EQUAL(6, k.stopped);             // not what was announced
  k.lose = [](int) { return true; }; k.offer(m); k.run(500); TEST_ASSERT_EQUAL(1, a.lent); TEST_ASSERT_TRUE(a.total > 9000);
  k.say(CTX_SENDER_STOPS, Buf(k.hash, k.hash + 32)); k.run(200); TEST_ASSERT_EQUAL(0, a.lent); TEST_ASSERT_EQUAL(7, k.stopped); TEST_ASSERT_EQUAL(0, a.total);
  k.offer(m); k.run(40 * 60 * 1000); TEST_ASSERT_EQUAL(0, a.lent); TEST_ASSERT_EQUAL(8, k.stopped); TEST_ASSERT_LESS_THAN(25, k.wants);   // it gives up
  TEST_ASSERT_EQUAL(0, a.got.size()); TEST_ASSERT_EQUAL(0, a.node->links());
  k.call(); k.run(100); k.offer(m); k.run(300); TEST_ASSERT_EQUAL(1, a.lent); k.say(CTX_CLOSE, Buf(k.id, k.id + HASH)); k.run(200); TEST_ASSERT_EQUAL(0, a.lent);
}
static void test_a_picture_from_someone_unknown() {   // waits for the sender's key; without one it is shown as such
  for (bool known : {true, false}) {
    Net net; Client a(&net, 1); Caller k(a, 9); k.call(); k.run(100); k.offer(k.message("who?", 5000)); k.run(20000); TEST_ASSERT_EQUAL(0, a.got.size()); TEST_ASSERT_EQUAL(2, k.proofs);
    if (known) hear(a, caller_announce(k, "Kay"));
    k.run(known ? 2000 : 60000); TEST_ASSERT_EQUAL(1, a.got.size()); TEST_ASSERT_EQUAL(known, a.verified); TEST_ASSERT_EQUAL(0, a.lent);
  }
}
static void test_sizes_that_are_no_numbers() {   // found by the fuzzer: NaN is neither too small nor too large
  Buf nan = hex("81a174caffffffff"); Offer o; TEST_ASSERT_FALSE(parse_offer(nan.data(), nan.size(), o));
  Buf seg = hex("92caffffffffc40401020304"); uint32_t s; const uint8_t* m; size_t n; TEST_ASSERT_FALSE(parse_map_update(seg.data(), seg.size(), s, m, n));
}
static void test_many_links() {
  Net net; Client a(&net, 1); std::vector<Caller> k; for (int i = 0; i < 6; i++) k.emplace_back(a, 20 + i);
  for (auto& c : k) { hear(a, caller_announce(c, "x")); c.call(); c.run(100); } TEST_ASSERT_EQUAL(Links::LINKS, a.node->links());
  k[5].say(CTX_NONE, k[5].message("last", 0)); k[5].run(100); TEST_ASSERT_EQUAL(1, a.got.size());
  k[0].say(CTX_NONE, k[0].message("gone", 0)); k[0].run(100); TEST_ASSERT_EQUAL(1, a.got.size());
  net.run(14 * 60 * 1000); TEST_ASSERT_EQUAL(0, a.node->links());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_aes); RUN_TEST(test_hkdf); RUN_TEST(test_identities); RUN_TEST(test_messages_of_stock_lxmf); RUN_TEST(test_a_stamped_message_of_stock_lxmf);
  RUN_TEST(test_announces_of_stock_rns); RUN_TEST(test_work_is_found_for_every_size); RUN_TEST(test_announce_there_and_back); RUN_TEST(test_text_is_cleaned);
  RUN_TEST(test_two_people_talk); RUN_TEST(test_reactions); RUN_TEST(test_lost_packets_are_sent_again); RUN_TEST(test_nobody_answers_then_a_late_proof); RUN_TEST(test_a_restart_keeps_everything);
  RUN_TEST(test_a_message_from_someone_unknown); RUN_TEST(test_an_address_typed_in); RUN_TEST(test_work_for_those_who_ask_and_relays); RUN_TEST(test_the_clock);
  RUN_TEST(test_our_ratchets); RUN_TEST(test_less_than_one_bit_is_no_work); RUN_TEST(test_a_new_way_is_waited_for);
  RUN_TEST(test_a_crowd); RUN_TEST(test_old_announces_change_nothing); RUN_TEST(test_we_do_not_talk_too_much); RUN_TEST(test_a_message_over_a_link); RUN_TEST(test_a_picture_over_a_slow_radio); RUN_TEST(test_a_picture_with_losses); RUN_TEST(test_transfers_that_do_not_work_out); RUN_TEST(test_a_picture_from_someone_unknown); RUN_TEST(test_many_links); RUN_TEST(test_sizes_that_are_no_numbers);
  RUN_TEST(test_a_busy_radio); RUN_TEST(test_many_at_once); RUN_TEST(test_garbage);
  return UNITY_END();
}
