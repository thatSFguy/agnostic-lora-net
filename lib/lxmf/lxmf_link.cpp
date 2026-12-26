#include "lxmf_link.h"

#include <string.h>

#include "lxmf_node.h"
#include "monocypher.h"

namespace lxmf {

static const uint32_t OPEN_WAIT_MS = 120000;            // for the first packet on a link we answered
static const uint32_t SILENT_MS    = 13UL * 60 * 1000;  // two of the longest keepalives (§6.7.1), and a bit
static const uint32_t WHO_MS       = 60000;             // how long a whole message waits for its sender's key
static const uint32_t PIECE        = 4096;              // checked or decrypted per loop()
static const int      TRIES        = 16;
static const uint32_t SPREAD       = 200;               // the sender looks this far past the first part we miss (§10.6: 224)

bool Links::say(const Link& l, uint8_t context, const uint8_t* d, size_t n) {
  uint8_t iv[16], tok[MTU], pkt[MTU]; host_->random(iv, 16);
  return host_->send(pkt, build_link_packet(false, l.id, context, tok, link_seal(l.keys, iv, d, n, tok), pkt));
}

void Links::close(int i) {
  for (auto& t : transfers_) if (t.step && t.link == i) { if (t.step == PARTS) end(t); else t.link = -1; }
  crypto_wipe(&links_[i], sizeof links_[i]);
}

// ---- opening (§6.1, §6.2) ----
void Links::request(const mesh::RnsPacket& p, uint32_t now) {
  if ((p.data_len != 64 && p.data_len != 67) || memcmp(p.dest, addr_, HASH)) return;
  uint8_t id[HASH], pkt[MTU]; if (!mesh::rns_link_id(p, id)) return;
  for (auto& l : links_) if (l.stage && !memcmp(l.id, id, HASH)) {       // a repeat: the answer was lost
    host_->send(pkt, build_link_packet(true, l.id, CTX_LINK_PROOF, l.answer, l.answer_len, pkt)); return;
  }
  uint32_t mtu = MTU; const bool told = p.data_len == 67;
  if (told) {
    const uint8_t* s = p.data + 64; uint32_t m = ((uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2]) & 0x1FFFFF;
    if (s[0] >> 5 != 1 || m < 128) return;
    if (m < mtu) mtu = m;
  }
  int at = -1;                                            // a free one, or the one silent for longest
  for (int i = 0; i < LINKS; i++) {
    if (!links_[i].stage) { at = i; break; }
    bool busy = false; for (auto& t : transfers_) busy |= t.step == PARTS && t.link == i;
    if (!busy && (at < 0 || now - links_[i].heard > now - links_[at].heard)) at = i;
  }
  if (at < 0) return;
  if (links_[at].stage) close(at);
  Link& l = links_[at];
  uint8_t prv[32], pub[32]; host_->random(prv, 32); crypto_x25519_public_key(pub, prv);
  memcpy(l.id, id, HASH); link_keys(prv, p.data, id, l.keys); crypto_wipe(prv, 32);
  uint8_t sig[3] = {(uint8_t)(0x20 | mtu >> 16), (uint8_t)(mtu >> 8), (uint8_t)mtu}, m[HASH + 32 + 32 + 3];
  memcpy(m, id, HASH); memcpy(m + HASH, pub, 32); memcpy(m + HASH + 32, me_->pub + 32, 32); memcpy(m + HASH + 64, sig, 3);
  me_->sign(m, sizeof m - (told ? 0 : 3), l.answer);
  memcpy(l.answer + 64, pub, 32); memcpy(l.answer + 96, sig, 3); l.answer_len = told ? 99 : 96;
  l.mtu = (uint16_t)mtu; l.stage = ASKED; l.born = l.heard = now;
  host_->send(pkt, build_link_packet(true, id, CTX_LINK_PROOF, l.answer, l.answer_len, pkt));
}

void Links::receive(const mesh::RnsPacket& p, const Rx& rx, uint32_t now) {
  now_ = now;
  if (p.packet_type == mesh::RNS_LINKREQUEST) { request(p, now); return; }
  if (p.dest_type != mesh::RNS_DEST_LINK || p.packet_type != mesh::RNS_DATA) return;
  int i = 0; while (i < LINKS && (!links_[i].stage || memcmp(links_[i].id, p.dest, HASH))) i++;
  if (i == LINKS) return;
  Link& l = links_[i]; uint8_t pkt[MTU];
  // These three come as they are; everything else is encrypted.
  if (p.context == CTX_PART) { if (l.stage == OPEN) { l.heard = now; part(i, p.data, p.data_len, rx); } return; }
  if (p.context == CTX_ALIVE) {
    static const uint8_t yes = 0xFE;
    if (p.data_len == 1 && p.data[0] == 0xFF) { l.heard = now; host_->send(pkt, build_link_packet(false, l.id, CTX_ALIVE, &yes, 1, pkt)); }
    return;
  }
  if (p.context == CTX_PROOF_AGAIN) { if (l.has_whole) host_->send(pkt, build_link_packet(true, l.id, CTX_WHOLE, l.whole, 64, pkt)); return; }

  static uint8_t tok[MTU]; memcpy(tok, p.data, p.data_len);
  const int got = link_open(l.keys, tok, p.data_len); if (got < 0) return;
  const uint8_t* d = tok + 16; const size_t n = (size_t)got;
  l.heard = now;
  if (l.stage == ASKED) { l.stage = OPEN; l.rtt = now - l.born; }
  switch (p.context) {
    case CTX_NONE:
      if (user_->onLinkMessage(d, n, rx, false) == LinkUser::TAKEN) {    // a proof with its own hash in front (§6.5)
        uint8_t proof[96]; packet_hash(p.raw, p.len, proof); me_->sign(proof, 32, proof + 32);
        host_->send(pkt, build_link_packet(true, l.id, CTX_NONE, proof, 96, pkt));
      }
      return;
    case CTX_OFFER: offer(i, d, n); return;
    case CTX_MAP:   mapUpdate(i, d, n); return;
    case CTX_SENDER_STOPS: { Transfer* t = n == 32 ? find(i, d) : nullptr; if (t && t->step == PARTS) { refuse(i, t->hash); end(*t); } return; }
    case CTX_CLOSE: if (n == HASH && !memcmp(d, l.id, HASH)) close(i); return;
    default: return;
  }
}

// ---- transfers in parts (§10) ----
Links::Transfer* Links::find(int link, const uint8_t* hash) {
  for (auto& t : transfers_) if (t.step && t.link == link && (!hash || !memcmp(t.hash, hash, 32))) return &t;
  return nullptr;
}
void Links::refuse(int link, const uint8_t hash[32]) { say(links_[link], CTX_WE_STOP, hash, 32); }
void Links::end(Transfer& t) {
  host_->drop(t.buf); crypto_wipe(t.keys, sizeof t.keys); t.step = NONE; t.buf = nullptr;
  user_->onPart(0, 0);
}

void Links::offer(int link, const uint8_t* d, size_t n) {
  Link& l = links_[link]; Offer o; if (!parse_offer(d, n, o) || find(link, o.hash)) return;
  uint8_t pkt[MTU];
  if (l.has_whole && !memcmp(l.whole, o.hash, 32)) { host_->send(pkt, build_link_packet(true, l.id, CTX_WHOLE, l.whole, 64, pkt)); return; }
  const uint32_t sdu = l.mtu - 36u;
  // Only plain encrypted ones in one segment: our announce says that we do not decompress (§4.3).
  // Bit 6 means nothing to Reticulum.
  if ((o.flags & 0x3F) != 1 || o.segments != 1 || o.size < LINK_OVERHEAD + 16 || (o.size - LINK_OVERHEAD) % 16 || o.size > MAX_WHOLE ||
      o.parts != (o.size + sdu - 1) / sdu) { refuse(link, o.hash); return; }
  if (o.map_count && o.map_count != (o.parts < MAP_MAX ? o.parts : MAP_MAX)) return;
  Transfer* t = nullptr; for (auto& x : transfers_) if (!x.step) t = &x;
  if (!t) return;                                         // it is offered again
  const size_t bits = (o.parts + 7) / 8; uint8_t* buf = host_->grab(o.size + o.parts * 4 + bits);
  if (!buf) { refuse(link, o.hash); return; }
  *t = Transfer();
  t->link = (int8_t)link; memcpy(t->hash, o.hash, 32); memcpy(t->salt, o.salt, 4); memcpy(t->keys, l.keys, 64);
  t->buf = buf; t->map = buf + o.size; t->got = t->map + o.parts * 4; memset(t->got, 0, bits);
  t->size = o.size; t->parts = o.parts; t->sdu = sdu;
  t->known = (uint32_t)o.map_count; memcpy(t->map, o.map, o.map_count * 4);
  t->window = 4; t->window_min = 2; t->window_max = 10;
  t->step = PARTS; ask(*t); user_->onPart(0, t->size);
}

// Asks for the next missing parts, and for more part hashes where those we know end (§10.5).
void Links::ask(Transfer& t) {
  uint8_t b[1 + 4 + 32 + 10 * 4]; uint32_t list[10], n = 0; size_t o = 1;
  b[0] = 0x00; t.want_map = false;
  if (!t.known) { b[0] = 0xFE; t.want_map = true; }
  else for (uint32_t i = t.next; i < t.parts && i < t.next + SPREAD && n < t.window; i++) {
    if (has(t, i)) continue;
    if (i >= t.known) { b[0] = 0xFF; memcpy(b + 1, t.map + (t.known - 1) * 4, 4); o = 5; t.want_map = true; break; }
    list[n++] = i;
  }
  memcpy(b + o, t.hash, 32); o += 32;
  for (uint32_t i = 0; i < n; i++) { memcpy(b + o, t.map + list[i] * 4, 4); o += 4; }
  if (n && list[n - 1] >= t.reach) t.reach = list[n - 1] + 1;
  t.asked = n; t.bytes = 0; t.asked_at = t.last = now_;
  say(links_[t.link], CTX_WANT, b, o);
}

void Links::part(int link, const uint8_t* d, size_t n, const Rx& rx) {
  uint8_t h[32]; Transfer* t = nullptr; uint32_t i = 0;
  for (auto& x : transfers_) {
    if (x.step != PARTS || x.link != link) continue;
    Bytes b[2] = {{d, n}, {x.salt, 4}}; sha256(b, 2, h);
    for (i = x.next; i < x.reach; i++) if (!has(x, i) && !memcmp(x.map + i * 4, h, 4)) break;
    if (i < x.reach && n == (i + 1 < x.parts ? x.sdu : x.size - i * x.sdu)) { t = &x; break; }
  }
  if (!t) return;                                         // here already
  memcpy(t->buf + i * t->sdu, d, n); t->got[i / 8] |= (uint8_t)(1 << (i % 8));
  t->have++; t->retries = 0; t->last = now_; t->bytes += (uint32_t)n; t->rx = rx;
  while (t->next < t->parts && has(*t, t->next)) t->next++;
  if (t->asked) t->asked--;
  user_->onPart(t->have < t->parts ? t->have * t->sdu : t->size, t->size);
  const float rate = t->bytes * 1000.0f / (now_ - t->asked_at + 1);
  if (t->have == t->parts) {
    t->step = CHECK; t->at = 0; t->h1.reset(); uint8_t k[64]; memset(k, 0x36, 64);
    for (int j = 0; j < 32; j++) k[j] ^= t->keys[j];
    t->h1.update(k, 64); crypto_wipe(k, 64); return;
  }
  if (t->asked || t->want_map) { if (!t->rate) t->rate = rate; return; }
  // All that was asked for has come: a little more next time (§10.10), but not on a slow way.
  t->rate = t->rate ? (t->rate + rate) / 2 : rate;
  t->slow = rate < 250 ? t->slow + 1 : 0; if (t->slow >= 2) t->window_max = 4;
  if (t->window < t->window_max) t->window++; else t->window = t->window_max;
  if (t->window_min < t->window_max && t->window - t->window_min > 3) t->window_min++;
  ask(*t);
}

void Links::mapUpdate(int link, const uint8_t* d, size_t n) {
  Transfer* t = n > 32 ? find(link, d) : nullptr;
  uint32_t segment; const uint8_t* map; size_t count;
  if (!t || t->step != PARTS || !t->want_map || !parse_map_update(d + 32, n - 32, segment, map, count)) return;
  const uint32_t from = segment * MAP_MAX;
  if (from != t->known || from >= t->parts || count != (t->parts - from < MAP_MAX ? t->parts - from : MAP_MAX)) return;
  memcpy(t->map + from * 4, map, count * 4); t->known += (uint32_t)count;
  t->want_map = false; t->last = now_; t->retries = 0;
  if (!t->asked) ask(*t);                                 // else when the parts still under way are here
}

// How long to wait for what was asked, from the speed measured (§10.10.1). Asking too early sends
// everything twice, which makes a slow way slower.
uint32_t Links::patience(const Transfer& t) const {
  float rate = t.rate; if (!rate) rate = 200000.0f / (links_[t.link].rtt + 1);     // from opening the link: about 200 bytes
  float s = 2.0f * t.asked * t.sdu / rate + (t.want_map || !t.asked ? 3.5f * t.sdu / rate : 0) + 1.0f + 0.5f * t.retries;
  return s > 180 ? 180000 : (uint32_t)(s * 1000);
}

// All parts are here: check, decrypt, prove, hand over (§10.8). In pieces, or a large picture would
// keep the radio waiting.
void Links::work(Transfer& t) {
  if (t.step == CHECK) {
    const uint32_t all = t.size - 32, n = all - t.at < PIECE ? all - t.at : PIECE;
    t.h1.update(t.buf + t.at, n); t.at += n; if (t.at < all) return;
    uint8_t in[32], mac[32], k[64]; t.h1.final(in); memset(k, 0x5C, 64); for (int j = 0; j < 32; j++) k[j] ^= t.keys[j];
    mesh::Sha256 o; o.update(k, 64); o.update(in, 32); o.final(mac); crypto_wipe(k, 64);
    if (crypto_verify32(mac, t.buf + all)) { if (t.link >= 0) refuse(t.link, t.hash); end(t); return; }
    memcpy(t.iv, t.buf, 16); t.at = 16; t.h1.reset(); t.h2.reset(); t.step = DECRYPT; return;
  }
  if (t.step == DECRYPT) {
    const uint32_t all = t.size - 32, n = all - t.at < PIECE ? all - t.at : PIECE;
    aes256_cbc_blocks(t.keys + 32, t.iv, t.buf + t.at, n);
    uint32_t from = t.at == 16 ? 20 : t.at, to = t.at + n;                 // four random bytes come first
    t.at = to;
    if (to == all) {
      const uint32_t piece = n < 16 ? n : 16; const int left = unpadded(t.buf + to - piece, piece);
      to = left < 0 ? 0 : to - piece + (uint32_t)left;
    }
    if (to > from) { t.h1.update(t.buf + from, to - from); t.h2.update(t.buf + from, to - from); }
    if (t.at < all) return;
    uint8_t h[32]; t.h1.update(t.salt, 4); t.h1.final(h);
    if (to < 20 || memcmp(h, t.hash, 32)) { if (t.link >= 0) refuse(t.link, t.hash); end(t); return; }
    t.len = to - 20;
    if (t.link >= 0) {
      Link& l = links_[t.link]; uint8_t pkt[MTU];
      memcpy(l.whole, t.hash, 32); t.h2.update(t.hash, 32); t.h2.final(l.whole + 32); l.has_whole = true;
      host_->send(pkt, build_link_packet(true, l.id, CTX_WHOLE, l.whole, 64, pkt));
      // Once more a little later: should this one packet get lost, all the others were for nothing.
      l.again = (now_ + (l.rtt > 2000 ? 2 * l.rtt : 4000)) | 1;
    }
    t.step = DELIVER; t.due = now_ + WHO_MS; t.last = now_;   // the proof goes out first: storing a picture takes a while
  }
  if (t.step == DELIVER && now_ - t.last >= 1000) {
    t.last = now_;
    if (user_->onLinkMessage(t.buf + 20, t.len, t.rx, past(t.due)) != LinkUser::WHO) end(t);
  }
}

void Links::loop(uint32_t now) {
  now_ = now;
  for (int i = 0; i < LINKS; i++) {
    Link& l = links_[i]; if (!l.stage) continue;
    if (l.again && past(l.again)) { uint8_t pkt[MTU]; l.again = 0; host_->send(pkt, build_link_packet(true, l.id, CTX_WHOLE, l.whole, 64, pkt)); }
    if (now - l.heard > (l.stage == ASKED ? OPEN_WAIT_MS : SILENT_MS)) close(i);
  }
  for (auto& t : transfers_) {
    if (!t.step) continue;
    if (t.step != PARTS) { work(t); continue; }
    if (now - t.last < patience(t)) continue;
    if (t.retries >= TRIES) { refuse(t.link, t.hash); end(t); continue; }
    t.retries++;
    if (t.window > t.window_min) t.window--;
    if (t.window_max > t.window_min) t.window_max--;
    ask(t);
  }
}

} // namespace lxmf
