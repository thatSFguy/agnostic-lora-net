#include "lxmf_wire.h"

#include <math.h>
#include <string.h>

#include "rns_edge.h"

namespace lxmf {

const uint8_t DELIVERY_NAME[10] = {0x6e,0xc6,0x0b,0xc3,0x18,0xe2,0xc0,0xf0,0xd9,0x08};
const uint8_t PATH_REQUEST_DEST[HASH] = {0x6b,0x9f,0x66,0x01,0x4d,0x98,0x53,0xfa,0xab,0x22,0x0f,0xba,0x47,0xd0,0x27,0x61};

static const uint8_t EXT = 0xC1;                  // starts the 18 bytes RNS 1.6 adds to an announce
static const size_t  EXT_LEN = 2 + STAMP_NET + 2;

struct Out {
  uint8_t* p; size_t n = 0;
  explicit Out(uint8_t* to) : p(to) {}          // the ESP32 builds are C++11
  void put(const void* d, size_t len) { memcpy(p + n, d, len); n += len; }
  void put(uint8_t b) { p[n++] = b; }
};

// ---- msgpack, reading only ----
struct In {
  const uint8_t* p; size_t n; size_t o = 0; bool ok = true;
  In(const uint8_t* from, size_t len) : p(from), n(len) {}
  uint8_t  peek() const { return o < n ? p[o] : 0xC1; }
  uint64_t be(int len) {
    if (!ok || n - o < (size_t)len) { ok = false; return 0; }
    uint64_t v = 0; while (len--) v = v << 8 | p[o++];
    return v;
  }
  void jump(uint64_t len) { if (!ok || n - o < len) ok = false; else o += (size_t)len; }
  bool array(uint32_t& len) {
    uint8_t t = (uint8_t)be(1);
    if ((t & 0xF0) == 0x90) len = t & 15; else if (t == 0xDC) len = (uint32_t)be(2); else if (t == 0xDD) len = (uint32_t)be(4); else ok = false;
    return ok;
  }
  bool map(uint32_t& len) {
    uint8_t t = (uint8_t)be(1);
    if ((t & 0xF0) == 0x80) len = t & 15; else if (t == 0xDE) len = (uint32_t)be(2); else if (t == 0xDF) len = (uint32_t)be(4); else ok = false;
    return ok;
  }
  // bin or str
  bool bytes(const uint8_t*& at, size_t& len) {
    uint8_t t = (uint8_t)be(1); uint64_t l = 0;
    if ((t & 0xE0) == 0xA0) l = t & 31;
    else if (t == 0xC4 || t == 0xD9) l = be(1); else if (t == 0xC5 || t == 0xDA) l = be(2); else if (t == 0xC6 || t == 0xDB) l = be(4);
    else ok = false;
    at = p + o; jump(l); len = ok ? (size_t)l : 0;
    return ok;
  }
  bool number(double& v) {
    uint8_t t = (uint8_t)be(1);
    if (t < 0x80) v = t; else if (t >= 0xE0) v = (int8_t)t;
    else if (t == 0xCA) { uint32_t b = (uint32_t)be(4); float f; memcpy(&f, &b, 4); v = f; }
    else if (t == 0xCB) { uint64_t b = be(8); memcpy(&v, &b, 8); }
    else if (t >= 0xCC && t <= 0xCF) v = (double)be(1 << (t - 0xCC));
    else if (t == 0xD0) v = (int8_t)be(1); else if (t == 0xD1) v = (int16_t)be(2); else if (t == 0xD2) v = (int32_t)be(4); else if (t == 0xD3) v = (double)(int64_t)be(8);
    else ok = false;
    return ok;
  }
  // One value of any kind. Counting instead of recursing: nesting costs no stack.
  bool skip() {
    uint64_t left = 1;
    while (ok && left) {
      left--;
      uint8_t t = (uint8_t)be(1); if (!ok) break;
      if (t < 0x80 || t >= 0xE0 || t == 0xC0 || t == 0xC2 || t == 0xC3) continue;
      if (t < 0x90) left += 2 * (t & 15);
      else if (t < 0xA0) left += t & 15;
      else if (t < 0xC0) jump(t & 31);
      else if (t >= 0xC4 && t <= 0xC6) jump(be(1 << (t - 0xC4)));
      else if (t >= 0xC7 && t <= 0xC9) jump(be(1 << (t - 0xC7)) + 1);
      else if (t == 0xCA) jump(4); else if (t == 0xCB) jump(8);
      else if (t >= 0xCC && t <= 0xCF) jump(1u << (t - 0xCC));
      else if (t >= 0xD0 && t <= 0xD3) jump(1u << (t - 0xD0));
      else if (t >= 0xD4 && t <= 0xD8) jump((1u << (t - 0xD4)) + 1);
      else if (t >= 0xD9 && t <= 0xDB) jump(be(1 << (t - 0xD9)));
      else if (t == 0xDC) left += be(2); else if (t == 0xDD) left += be(4);
      else if (t == 0xDE) left += 2 * be(2); else if (t == 0xDF) left += 2 * be(4);
      else ok = false;
      if (left > n - o) ok = false;                // more values promised than bytes left
    }
    return ok;
  }
};

void copy_text(char* out, size_t cap, const uint8_t* in, size_t n, bool lines) {
  size_t o = 0;
  for (size_t i = 0; i < n;) {
    uint8_t c = in[i]; size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    bool good = len && i + len <= n;
    for (size_t k = 1; good && k < len; k++) good = (in[i + k] & 0xC0) == 0x80;
    if (!good || (len == 1 && (c < 0x20 || c == 0x7F) && !(lines && c == '\n'))) { i++; continue; }
    if (o + len >= cap) break;
    memcpy(out + o, in + i, len); o += len; i += len;
  }
  out[o] = 0;
}

// ---- announces ----
void announce_work(const Identity& me, uint8_t out[ANNOUNCE_WORK]) {
  dest_hash(DELIVERY_NAME, me.hash, out); memcpy(out + HASH, me.pub, 64); memcpy(out + HASH + 64, DELIVERY_NAME, 10);
}

// app_data for a name (§4.3): [name, no stamp wanted, no compression, no stamp wanted].
static size_t app_data(const char* name, uint8_t* out) {
  Out o{out}; size_t n = strlen(name); if (n >= NAME_MAX_) n = NAME_MAX_ - 1;
  o.put(0x94);
  if (n) { o.put(0xC4); o.put((uint8_t)n); o.put(name, n); } else o.put(0xC0);
  o.put(0xC0); o.put(0x90); o.put(0xC0);
  return o.n;
}

size_t build_announce(const Identity& me, const char* name, const uint8_t* ratchet, const uint8_t random[5], uint64_t time,
                      const uint8_t stamp[STAMP_NET], bool path_response, uint8_t out[MTU]) {
  uint8_t work[ANNOUNCE_WORK], app[6 + NAME_MAX_ + EXT_LEN], rnd[10], sig[64], msg[ANNOUNCE_WORK + 10 + 32 + sizeof app];
  announce_work(me, work);
  Out a{app}; a.n = app_data(name, app);
  a.put(EXT); a.put(0x00); a.put(stamp, STAMP_NET); a.put(0x40); a.put(0x03);   // links would cost 3.25 bits, as LXMF asks
  memcpy(rnd, random, 5); for (int i = 0; i < 5; i++) rnd[5 + i] = (uint8_t)(time >> (32 - 8 * i));
  Out s{msg}; s.put(work, sizeof work); s.put(rnd, 10); if (ratchet) s.put(ratchet, 32); s.put(app, a.n);
  me.sign(msg, s.n, sig);
  Out o{out}; o.put(ratchet ? 0x21 : 0x01); o.put(0x00); o.put(work, HASH); o.put(path_response ? CTX_PATH_RESPONSE : CTX_NONE);
  o.put(work + HASH, 74); o.put(rnd, 10); if (ratchet) o.put(ratchet, 32); o.put(sig, 64); o.put(app, a.n);
  return o.n;
}

// Under 1 means no work is wanted (§5.7.4).
static uint8_t whole_bits(double c) { return c >= 1 && c < 100 ? (uint8_t)ceil(c) : 0; }

bool parse_announce(const uint8_t* pkt, size_t n, Announce& a) {
  mesh::RnsPacket p;
  if (n > MTU || mesh::rns_parse(pkt, (uint16_t)n, &p) != mesh::RNS_PARSE_OK) return false;
  if (p.packet_type != mesh::RNS_ANNOUNCE || p.dest_type != mesh::RNS_DEST_SINGLE) return false;
  const size_t r = p.context_flag ? 32 : 0, fixed = 64 + 10 + 10 + r + 64;
  if (p.data_len < fixed || memcmp(p.data + 64, DELIVERY_NAME, 10)) return false;
  uint8_t id[HASH], dest[HASH]; identity_hash(p.data, id); dest_hash(DELIVERY_NAME, id, dest);
  if (memcmp(dest, p.dest, HASH)) return false;

  const uint8_t* app = p.data + fixed; size_t app_len = p.data_len - fixed;
  uint8_t msg[HASH + MTU]; Out s{msg};
  s.put(p.dest, HASH); s.put(p.data, 84 + r); s.put(app, app_len);
  if (!verify(p.data, msg, s.n, p.data + 84 + r)) return false;

  memset(&a, 0, sizeof a);
  memcpy(a.dest, p.dest, HASH); memcpy(a.pub, p.data, 64); memcpy(a.random, p.data + 74, 10);
  for (int i = 5; i < 10; i++) a.time = a.time << 8 | a.random[i];
  if (r) { memcpy(a.ratchet, p.data + 84, 32); a.has_ratchet = true; }
  if (p.transport_id) { memcpy(a.via, p.transport_id, HASH); a.has_via = true; }
  a.hops = p.hops < 255 ? p.hops + 1 : 255;

  if (app_len >= EXT_LEN && app[app_len - EXT_LEN] == EXT) app_len -= EXT_LEN;
  In m{app, app_len};
  uint8_t t = m.peek(); uint32_t count = 0;
  if ((t & 0xF0) == 0x90 || t == 0xDC) {
    m.array(count);
    const uint8_t* at; size_t len;
    if (count > 0) { if (m.peek() == 0xC0) m.skip(); else if (m.bytes(at, len)) copy_text(a.name, sizeof a.name, at, len, false); }
    double c = 0, exact = 0;
    if (count > 1) { if (m.peek() == 0xC0) m.skip(); else if (m.number(c)) a.cost = whole_bits(c); }
    if (count > 2) m.skip();
    if (count > 3 && m.peek() != 0xC0 && m.number(exact)) a.cost = whole_bits(exact);
  } else copy_text(a.name, sizeof a.name, app, app_len, false);     // the first LXMF versions: just the name
  return true;
}

// ---- messages ----
static void message_id(const uint8_t to[HASH], const uint8_t from[HASH], const Bytes* payload, int parts, uint8_t id[32]) {
  Bytes p[4] = {{to, HASH}, {from, HASH}, payload[0], parts > 1 ? payload[1] : Bytes{nullptr, 0}};
  sha256(p, 4, id);
}

static size_t build(const Identity& me, const uint8_t from[HASH], const uint8_t to[HASH], double time,
                    const char* text, size_t len, const uint8_t* fields, size_t fields_len, uint8_t out[BODY_MAX], uint8_t id[32]) {
  if (len + fields_len > TEXT_MAX + 1) return 0;
  Out o{out}; o.put(from, HASH); o.n += 64;
  uint64_t t; memcpy(&t, &time, 8);
  o.put(0x94); o.put(0xCB); for (int i = 7; i >= 0; i--) o.put((uint8_t)(t >> (8 * i)));
  o.put(0xC4); o.put(0x00);                                         // no title
  if (len < 256) o.put(0xC4); else { o.put(0xC5); o.put((uint8_t)(len >> 8)); }
  o.put((uint8_t)len); o.put(text, len);
  o.put(fields, fields_len);
  Bytes payload{out + HASH + 64, o.n - HASH - 64}; message_id(to, from, &payload, 1, id);
  uint8_t msg[2 * HASH + PAYLOAD_MAX + 32]; Out s{msg};
  s.put(to, HASH); s.put(from, HASH); s.put(payload.p, payload.n); s.put(id, 32);
  me.sign(msg, s.n, out + HASH);
  return o.n;
}

size_t build_message(const Identity& me, const uint8_t from[HASH], const uint8_t to[HASH], double time,
                     const char* text, size_t len, uint8_t out[BODY_MAX], uint8_t id[32]) {
  static const uint8_t none[1] = {0x80};
  return build(me, from, to, time, text, len, none, 1, out, id);
}

size_t build_reaction(const Identity& me, const uint8_t from[HASH], const uint8_t to[HASH], double time,
                      const uint8_t target[32], const char* emoji, uint8_t out[BODY_MAX], uint8_t id[32]) {
  const size_t len = strlen(emoji);
  if (!len || len > REACTION_MAX) return 0;
  uint8_t f[41 + REACTION_MAX]; Out o{f};                           // {0x40: {0: id, 1: emoji}}
  o.put(0x81); o.put(0x40); o.put(0x82);
  o.put(0x00); o.put(0xC4); o.put(0x20); o.put(target, 32);
  o.put(0x01); o.put(0xC4); o.put((uint8_t)len); o.put(emoji, len);
  return build(me, from, to, time, "", 0, f, o.n, out, id);
}

size_t add_stamp(uint8_t body[BODY_MAX], size_t n, const uint8_t stamp[STAMP_MSG]) {
  Out o{body}; o.n = n;
  body[HASH + 64] = 0x95; o.put(0xC4); o.put((uint8_t)STAMP_MSG); o.put(stamp, STAMP_MSG);
  return o.n;
}

// What came along besides text (§5.9). Something malformed only loses that field.
static void read_fields(const uint8_t* at, size_t n, Message& m) {
  In in{at, n}; uint32_t count; if (!in.map(count)) return;
  while (count-- && in.ok) {
    double key = -1; uint8_t t = in.peek();
    if (t < 0x80 || (t >= 0xCC && t <= 0xCF)) in.number(key); else in.skip();
    size_t from = in.o; if (!in.skip()) return;
    In v{in.p + from, in.o - from}; uint32_t k; const uint8_t* p; size_t len;
    if (key == 0x06 && v.array(k) && k >= 2 && v.bytes(p, len)) {
      if (len && *p == '.') { p++; len--; }
      copy_text(m.image_type, sizeof m.image_type, p, len, false);
      if (v.bytes(p, len) && len) { m.image = p; m.image_len = len; }
    } else if (key == 0x05 && v.array(k)) {
      m.files = (int)(k < 1000 ? k : 1000);
      uint32_t two; if (k && v.array(two) && two >= 2 && v.bytes(p, len)) {
        copy_text(m.file, sizeof m.file, p, len, false);
        if (v.bytes(p, len)) m.file_len = len;
      }
    } else if (key == 0x07) m.audio = true;
    else if (key == 0x30) { if (v.bytes(p, len) && len == 32) m.reply_to = p; }
    else if (key == 0x31) {}                      // the words replied to: only useful with the message
    else if (key == 0x40 && v.map(k)) {
      while (k-- && v.ok) {
        double what = -1; t = v.peek(); if (t < 0x80 || t == 0xCC) v.number(what); else v.skip();
        size_t o = v.o; v.skip(); In w{v.p + o, v.o - o}; if (!v.ok || !w.bytes(p, len)) continue;
        if (what == 0 && len == 32) m.reaction_to = p;
        if (what == 1) copy_text(m.reaction, sizeof m.reaction, p, len, false);
      }
    } else m.other = true;
  }
}

// The payload as it was signed: all of it, or without the stamp a fifth element carries (§5.6).
static bool signed_payload(const uint8_t* body, size_t n, Message* m, Bytes out[2]) {
  static const uint8_t four = 0x94;
  if (n < HASH + 64 + 1) return false;
  In in{body + HASH + 64, n - HASH - 64};
  uint32_t count; if (!in.array(count) || count < 4) return false;
  size_t first = in.o; double time; const uint8_t *title, *text; size_t title_len, text_len;
  if (!in.number(time) || !in.bytes(title, title_len) || !in.bytes(text, text_len)) return false;
  size_t fields = in.o; if (!in.skip()) return false;
  if (m) {
    memset(m, 0, sizeof *m); m->time = time;
    m->title = title; m->title_len = title_len; m->text = text; m->text_len = text_len;
    read_fields(in.p + fields, in.o - fields, *m);
  }
  if (count == 4) { out[0] = {in.p, in.n}; out[1] = {nullptr, 0}; return true; }
  out[0] = {&four, 1}; out[1] = {in.p + first, in.o - first};
  return in.skip();                               // the stamp has to be there
}

bool parse_message(const uint8_t* body, size_t n, const uint8_t to[HASH], Message& m) {
  Bytes p[2]; if (!signed_payload(body, n, &m, p)) return false;
  m.from = body; message_id(to, body, p, 2, m.id);
  return true;
}

bool check_message(const uint8_t* body, size_t n, const uint8_t to[HASH], const uint8_t pub[64]) {
  Bytes p[2]; if (!signed_payload(body, n, nullptr, p)) return false;
  uint8_t id[32]; message_id(to, body, p, 2, id);
  Bytes all[5] = {{to, HASH}, {body, HASH}, p[0], p[1], {id, 32}};
  return verify(pub, all, 5, body + HASH);
}

// ---- links ----
bool parse_offer(const uint8_t* d, size_t n, Offer& a) {
  In in{d, n}; uint32_t count; if (!in.map(count)) return false;
  memset(&a, 0, sizeof a); unsigned seen = 0;
  while (count-- && in.ok) {
    const uint8_t* k; size_t kl; if (!in.bytes(k, kl)) return false;
    const char c = kl == 1 ? (char)*k : 0; const uint8_t* p; size_t len; double v;
    if (c == 'h' || c == 'r' || c == 'm') {
      if (!in.bytes(p, len) || (c == 'h' && len != 32) || (c == 'r' && len != 4) || (c == 'm' && len % 4)) return false;
      if (c == 'h') { a.hash = p; seen |= 1; } else if (c == 'r') { a.salt = p; seen |= 2; } else { a.map = p; a.map_count = len / 4; seen |= 4; }
    } else if (c == 't' || c == 'n' || c == 'l' || c == 'f') {
      if (!in.number(v) || !(v >= 0 && v <= 4294967040.0)) return false;
      uint32_t u = (uint32_t)v;                    // put that way, the check above also stops NaN
      if (c == 't') { a.size = u; seen |= 8; } else if (c == 'n') { a.parts = u; seen |= 16; } else if (c == 'l') { a.segments = u; seen |= 32; } else { a.flags = u; seen |= 64; }
    } else in.skip();
  }
  return in.ok && seen == 127;
}
bool parse_map_update(const uint8_t* d, size_t n, uint32_t& segment, const uint8_t*& map, size_t& count) {
  In in{d, n}; uint32_t two; double s; size_t len;
  if (!in.array(two) || two < 2 || !in.number(s) || !(s >= 0 && s <= 1e6) || !in.bytes(map, len) || len % 4) return false;
  segment = (uint32_t)s; count = len / 4; return true;
}
size_t build_link_packet(bool proof, const uint8_t link[HASH], uint8_t context, const uint8_t* data, size_t n, uint8_t out[MTU]) {
  Out o{out}; o.put(proof ? 0x0F : 0x0C); o.put(0x00); o.put(link, HASH); o.put(context); o.put(data, n);
  return o.n;
}

// ---- packets ----
size_t build_data(const uint8_t to[HASH], const uint8_t* via, const uint8_t* token, size_t n, uint8_t out[MTU]) {
  Out o{out};
  o.put(via ? 0x50 : 0x00); o.put(0x00); if (via) o.put(via, HASH);
  o.put(to, HASH); o.put(CTX_NONE); o.put(token, n);
  return o.n;
}
size_t build_path_request(const uint8_t want[HASH], const uint8_t me[HASH], const uint8_t tag[16],
                          const uint8_t stamp[STAMP_NET], uint8_t out[MTU]) {
  Out o{out}; o.put(0x08); o.put(0x00); o.put(PATH_REQUEST_DEST, HASH); o.put(CTX_NONE);
  o.put(want, HASH); o.put(me, HASH); o.put(tag, 16); o.put(EXT); o.put(0x00); o.put(stamp, STAMP_NET);
  return o.n;
}
size_t build_proof(const Identity& me, const uint8_t hash[32], uint8_t out[MTU]) {
  Out o{out}; o.put(0x03); o.put(0x00); o.put(hash, HASH); o.put(CTX_NONE);
  me.sign(hash, 32, out + o.n);
  return o.n + 64;
}
bool packet_hash(const uint8_t* pkt, size_t n, uint8_t out[32]) {
  mesh::RnsPacket p;
  if (n > MTU || mesh::rns_parse(pkt, (uint16_t)n, &p) != mesh::RNS_PARSE_OK) return false;
  uint8_t f = p.flags & 0x0F; size_t skip = p.header_type ? 2 + HASH : 2;
  Bytes b[2] = {{&f, 1}, {pkt + skip, n - skip}}; sha256(b, 2, out);
  return true;
}

} // namespace lxmf
