#include "lxmf_node.h"

#include <stdio.h>
#include <string.h>

#include "monocypher.h"
#include "rns_edge.h"

namespace lxmf {

static const uint32_t SPACING_MS = 10000;               // between two of our announces
static const uint32_t ASK_AGAIN_MS = 10000;             // between two path requests for one person
static const uint32_t PATH_WAIT_MS = 10000;             // for the answer to one
static const uint32_t SAVE_LATER_MS = 60UL * 60 * 1000; // their changing keys: at most hourly, to spare the flash
static const uint32_t PATH_AGAIN_MS = 7000;             // the same, for a way that seems to have changed (§7.1)
static const uint32_t RATCHET_DAY = 24UL * 60 * 60;     // seconds
static const int      ASK_TIMES = 3;                    // for a person whose key we do not have
static const size_t   PERSON = HASH + 64 + 1 + 32 + 32 + 1;
static_assert(PERSON == 146, "Node::io_");
// version, private key, name, stamp there?, stamp, time of the last announce, of the newest ratchet, their number, they
static const size_t   ME = 1 + 64 + NAME_MAX_ + 1 + STAMP_NET + 8 + 8 + 1 + Node::RATCHETS * 32;

static bool plausible(uint64_t t) { return t >= 1735689600ULL && t < 4102444800ULL; }   // 2025 .. 2100

// ---- start, saving ----
void Node::begin(Host* host, Events* events, uint32_t now_ms) {
  host_ = host; ev_ = events; now_ = now_ms;
  size_t n = host_->load("me", io_, sizeof io_);
  if (n == ME && io_[0] == 1) {
    const uint8_t* p = io_ + 1;
    me_.from_private(p); p += 64;
    copy_text(name_, sizeof name_, p, strnlen((const char*)p, NAME_MAX_ - 1), false); p += NAME_MAX_;
    has_stamp_ = *p++; memcpy(stamp_, p, STAMP_NET); p += STAMP_NET;
    for (int i = 0; i < 8; i++) last_time_ = last_time_ << 8 | *p++;
    for (int i = 0; i < 8; i++) ratchet_time_ = ratchet_time_ << 8 | *p++;
    ratchet_count_ = *p < RATCHETS ? *p : RATCHETS; memcpy(ratchets_, p + 1, sizeof ratchets_);
  } else {
    if (n) host_->save("me-unreadable", io_, n < sizeof io_ ? n : sizeof io_);   // never lose a key silently
    uint8_t key[64]; host_->random(key, 64); me_.from_private(key); crypto_wipe(key, 64);
  }
  const bool fresh = !ratchet_count_;
  if (fresh) newRatchet(0); else crypto_x25519_public_key(ratchet_pub_, ratchets_[0]);
  dest_hash(DELIVERY_NAME, me_.hash, addr_);
  links_.begin(host_, this, &me_, addr_);
  uint8_t mat[ANNOUNCE_WORK], seed[8]; announce_work(me_, mat);
  if (has_stamp_ && !work_ok(mat, sizeof mat, stamp_, STAMP_NET, WORK_ANNOUNCE)) has_stamp_ = false;
  if (!has_stamp_) { host_->random(seed, 8); slow_.start(mat, sizeof mat, STAMP_NET, WORK_ANNOUNCE, seed); }
  if (n != ME || fresh) saveMe();
  crypto_wipe(io_, ME);
  loadPeople();
  if (name_[0]) want_announce_ = true;
}

void Node::newRatchet(uint64_t time) {
  memmove(ratchets_[1], ratchets_[0], sizeof ratchets_ - 32);
  host_->random(ratchets_[0], 32); crypto_x25519_public_key(ratchet_pub_, ratchets_[0]);
  if (ratchet_count_ < RATCHETS) ratchet_count_++;
  ratchet_time_ = time;
}

void Node::saveMe() {
  uint8_t b[ME] = {1}; uint8_t* p = b + 1;
  memcpy(p, me_.prv, 64); p += 64;
  memcpy(p, name_, strlen(name_)); p += NAME_MAX_;
  *p++ = has_stamp_; if (has_stamp_) memcpy(p, stamp_, STAMP_NET);
  p += STAMP_NET;
  for (int i = 7; i >= 0; i--) *p++ = (uint8_t)(last_time_ >> (8 * i));
  for (int i = 7; i >= 0; i--) *p++ = (uint8_t)(ratchet_time_ >> (8 * i));
  *p++ = ratchet_count_; memcpy(p, ratchets_, sizeof ratchets_);
  host_->save("me", b, sizeof b); crypto_wipe(b, sizeof b);
}

void Node::savePeople() {
  size_t o = 2; io_[0] = 1; io_[1] = 0;
  for (auto& p : peers_) {
    if (!p.used || !p.contact) continue;
    uint8_t* r = io_ + o;
    memcpy(r, p.addr, HASH); memcpy(r + 16, p.pub, 64); r[80] = p.has_key | p.has_ratchet << 1;
    memcpy(r + 81, p.ratchet, 32); memcpy(r + 113, p.name, 32); r[145] = p.cost;
    o += PERSON; io_[1]++;
  }
  dirty_ = !host_->save("people", io_, o); dirty_at_ = now_;
}

void Node::loadPeople() {
  size_t n = host_->load("people", io_, sizeof io_);
  if (n < 2 || io_[0] != 1 || io_[1] > CONTACTS || n != 2 + io_[1] * PERSON) {
    if (n) host_->save("people-unreadable", io_, n < sizeof io_ ? n : sizeof io_);
    return;
  }
  for (int i = 0; i < io_[1]; i++) {
    const uint8_t* r = io_ + 2 + i * PERSON; Peer& p = peers_[i];
    memcpy(p.addr, r, HASH); memcpy(p.pub, r + 16, 64); p.has_key = r[80] & 1; p.has_ratchet = r[80] & 2;
    memcpy(p.ratchet, r + 81, 32); copy_text(p.name, sizeof p.name, r + 113, strnlen((const char*)r + 113, NAME_MAX_ - 1), false);
    p.cost = r[145]; p.used = p.contact = true;
  }
}

void Node::setName(const char* name) {
  copy_text(name_, sizeof name_, (const uint8_t*)name, strlen(name), false);
  saveMe(); want_announce_ = true;
}

// ---- people ----
Peer* Node::get(const uint8_t* addr) {
  for (auto& p : peers_) if (p.used && !memcmp(p.addr, addr, HASH)) return &p;
  return nullptr;
}
// A free place, or that of the stranger not heard for the longest time. CONTACTS < PEERS, so there is one.
Peer* Node::room() {
  Peer* best = nullptr;
  for (auto& p : peers_) {
    if (!p.used) { best = &p; break; }
    if (!p.contact && (!best || now_ - p.heard_ms > now_ - best->heard_ms)) best = &p;
  }
  if (best) { memset(best, 0, sizeof *best); best->used = true; }
  return best;
}
bool Node::addContact(const uint8_t addr[HASH]) {
  Peer* p = get(addr);
  if (p && p->contact) return true;
  if (!memcmp(addr, addr_, HASH)) return false;
  int n = 0; for (auto& q : peers_) n += q.used && q.contact;
  if (n >= CONTACTS) return false;
  if (!p) { p = room(); if (!p) return false; memcpy(p->addr, addr, HASH); }
  p->contact = true; savePeople();
  if (!p->has_key) ask(addr);
  return true;
}
void Node::removeContact(const uint8_t addr[HASH]) {
  Peer* p = get(addr); if (!p || !p->contact) return;
  p->contact = false; if (!p->heard_ms) p->used = false;
  savePeople();
}

// ---- the clock ----
// Announces carry their sender's time. One wrong clock must not set ours: the second-latest of
// all clocks heard counts. Delayed announces only make a clock look slow, never fast.
uint32_t Node::now() const {
  int64_t up = (int64_t)(up_ms_ / 1000);
  if (time_set_) return (uint32_t)(set_ahead_ + up);
  int64_t a = 0, b = 0;
  for (auto& p : peers_) if (p.used && p.ahead) { if (p.ahead > a) { b = a; a = p.ahead; } else if (p.ahead > b) b = p.ahead; }
  if (!a) return 0;
  return (uint32_t)((b ? b : a) + up);
}
void Node::setTime(uint32_t t) { if (plausible(t)) { set_ahead_ = (int64_t)t - (int64_t)(up_ms_ / 1000); time_set_ = true; } }
uint64_t Node::announceTime() {
  uint64_t t = now(); if (!t) t = up_ms_ / 1000;
  return t > last_time_ ? t : last_time_ + 1;
}

// ---- receiving ----
void Node::receive(const uint8_t* pkt, size_t n, uint32_t now_ms, const Rx& rx) {
  mesh::RnsPacket p;
  if (!host_ || n > MTU || mesh::rns_parse(pkt, (uint16_t)n, &p) != mesh::RNS_PARSE_OK) return;
  if (p.hops >= 128) return;                             // malformed (§2.4)
  up_ms_ += now_ms - now_; now_ = now_ms;
  rx_ = rx; rx_.hops = p.hops + 1;
  if (p.packet_type == mesh::RNS_LINKREQUEST || p.dest_type == mesh::RNS_DEST_LINK) links_.receive(p, rx_, now_);
  else if (p.packet_type == mesh::RNS_ANNOUNCE) onAnnounce(pkt, n);
  else if (p.packet_type == mesh::RNS_DATA && p.dest_type == mesh::RNS_DEST_SINGLE && !memcmp(p.dest, addr_, HASH)) onData(pkt, n, p.data, p.data_len);
  else if (p.packet_type == mesh::RNS_DATA && p.dest_type == mesh::RNS_DEST_PLAIN && !memcmp(p.dest, PATH_REQUEST_DEST, HASH)) onPathRequest(p.data, p.data_len);
  else if (p.packet_type == mesh::RNS_PROOF && p.context == CTX_NONE) onProof(p.dest, p.data, p.data_len);
}

void Node::onAnnounce(const uint8_t* pkt, size_t n) {
  mesh::RnsPacket h; mesh::rns_parse(pkt, (uint16_t)n, &h);
  if (!memcmp(h.dest, addr_, HASH)) return;
  Peer* p = get(h.dest);
  if (p && p->heard_ms && h.data_len >= 84 && !memcmp(p->random, h.data + 74, 10)) return;    // the same one again
  static Announce a;
  if (!parse_announce(pkt, n, a)) return;
  // An older announce than the last one is a replay or a detour; after half an hour it counts as a
  // clock that was set back.
  if (p && p->heard_ms && a.time < p->time && now_ - p->heard_ms < 30UL * 60 * 1000) return;
  if (!p) { p = room(); if (!p) return; memcpy(p->addr, a.dest, HASH); }

  bool news = !p->has_key || p->cost != a.cost || (a.name[0] && strcmp(p->name, a.name));
  bool key = p->has_ratchet != a.has_ratchet || memcmp(p->ratchet, a.ratchet, 32);
  memcpy(p->pub, a.pub, 64); p->has_key = true;
  memcpy(p->ratchet, a.ratchet, 32); p->has_ratchet = a.has_ratchet;
  memcpy(p->via, a.via, HASH); p->has_via = a.has_via;
  memcpy(p->random, a.random, 10); p->time = a.time; p->hops = a.hops; p->cost = a.cost;
  p->ahead = plausible(a.time) ? (int64_t)a.time - (int64_t)(up_ms_ / 1000) : 0;
  if (a.name[0]) memcpy(p->name, a.name, sizeof p->name);
  p->heard_ms = now_ ? now_ : 1; p->rx = rx_;
  for (auto& l : out_) if (l.stage == READY && l.attempt && !memcmp(l.to, p->addr, HASH)) l.due = now_;   // the way was asked for: go
  if (p->contact) { if (news) savePeople(); else if (key && !dirty_) { dirty_ = true; dirty_at_ = now_; } }
}

void Node::onData(const uint8_t* pkt, size_t n, const uint8_t* data, size_t len) {
  static uint8_t tok[MTU];
  memcpy(tok, data, len);
  int got = -1;
  for (int i = 0; i < ratchet_count_ && got < 0; i++) got = token_open(ratchets_[i], me_.hash, tok, len);
  if (got < 0) got = token_open(me_, tok, len);          // they have not heard a ratchet of ours
  if (got < 0) return;
  if (take(tok + 48, (size_t)got, rx_, false, false) != TAKEN) return;
  uint8_t h[32], proof[MTU]; packet_hash(pkt, n, h);
  host_->send(proof, build_proof(me_, h, proof));        // again for a repeat: the first proof was lost
}

Node::Got Node::onLinkMessage(const uint8_t* body, size_t n, const Rx& rx, bool last) {
  if (n <= HASH || memcmp(body, addr_, HASH)) return BAD;
  return take(body + HASH, n - HASH, rx, true, last);
}

// A decrypted message, starting with its sender. TAKEN also for one we have seen before.
Node::Got Node::take(const uint8_t* body, size_t n, const Rx& rx, bool link, bool last) {
  static Message m; if (!parse_message(body, n, addr_, m)) return BAD;
  Peer* p = get(m.from); const bool known = p && p->has_key;
  // Without their announce nobody can say who wrote it. Ask for it: a single packet stays without
  // proof meanwhile and is sent again; a large message waits here.
  if (!known) { ask(m.from); if (!last) return WHO; }
  else if (!check_message(body, n, addr_, p->pub)) return BAD;
  for (auto& s : seen_) if (!memcmp(s, m.id, HASH)) return TAKEN;
  memcpy(seen_[seen_at_], m.id, HASH); seen_at_ = (seen_at_ + 1) % 64;
  if (p) p->rx = rx;

  static char text[TEXT_IN + 160]; size_t o = 0;
  copy_text(text, 200, m.title, m.title_len, false); o = strlen(text);
  if (o && m.text_len) text[o++] = '\n';
  copy_text(text + o, TEXT_IN - o, m.text, m.text_len, true);
  if (m.text_len > TEXT_IN && strlen(text) + 8 > TEXT_IN) strcat(text, " [...]");
  auto note = [&](const char* s) { o = strlen(text); if (o) text[o++] = '\n'; strcpy(text + o, s); };
  if (m.files) {
    char b[100]; snprintf(b, sizeof b, "[file %s, %u KB", m.file[0] ? m.file : "without a name", (unsigned)((m.file_len + 1023) / 1024)); note(b);
    if (m.files > 1) { snprintf(b, sizeof b, ", and %d more", m.files - 1); strcat(text, b); }
    strcat(text, ": this device cannot open it]");
  }
  if (m.audio) note("[a voice message: this device cannot play it]");
  const bool react = m.reaction_to && m.reaction[0];
  if (!text[0] && !m.image && !react) { if (!m.other) return TAKEN; note("[something this device cannot show]"); }
  uint8_t from[HASH]; memcpy(from, m.from, HASH);
  Incoming in = {from, m.id, text, m.time, rx, link, known, m.image, m.image_len, m.image_type, m.reply_to, react ? m.reaction_to : nullptr, m.reaction};
  ev_->onMessage(in);
  return TAKEN;
}

void Node::onPathRequest(const uint8_t* d, size_t n) {
  if ((n != 32 && n != 48 && n != 64) || memcmp(d, addr_, HASH)) return;
  const uint8_t* tag = d + (n == 32 ? 16 : 32);
  for (auto& t : tags_) if (!memcmp(t, tag, 16)) return;
  memcpy(tags_[tags_at_], tag, 16); tags_at_ = (tags_at_ + 1) % 16;
  want_response_ = true;
}

void Node::onProof(const uint8_t* to, const uint8_t* d, size_t n) {
  if (n != 64 && n != 96) return;
  for (auto& l : out_) {
    if (l.stage == FREE || l.stage == DELIVERED) continue;
    for (int i = 0; i < l.attempt; i++) {
      if (memcmp(l.hash[i], to, HASH)) continue;
      Peer* p = get(l.to);
      if (!p || !p->has_key || (n == 96 && memcmp(d, l.hash[i], 32)) || !verify(p->pub, l.hash[i], 32, d + n - 64)) return;
      finish(l, DELIVERED, &rx_); return;
    }
  }
}

// ---- sending ----
void Node::ask(const uint8_t* want) {
  Ask* slot = &asks_[0];
  for (auto& a : asks_) {
    if (a.used && !memcmp(a.want, want, HASH)) { if (a.pending || now_ - a.at < ASK_AGAIN_MS) return; slot = &a; break; }
    if (slot->used && (!a.used || (slot->pending && !a.pending) || (slot->pending == a.pending && now_ - a.at > now_ - slot->at))) slot = &a;
  }
  if (quick_ask_ == slot - asks_) { quick_.stop(); quick_ask_ = -1; }
  memcpy(slot->want, want, HASH); host_->random(slot->tag, 16);
  slot->used = slot->pending = true; slot->at = now_;
}

uint32_t Node::send(const uint8_t to[HASH], const char* text) { return post(to, text, nullptr); }
uint32_t Node::react(const uint8_t to[HASH], const uint8_t message[32], const char* emoji) { return post(to, emoji, message); }

uint32_t Node::post(const uint8_t* to, const char* text, const uint8_t* react_to) {
  Peer* p = get(to); size_t len = strlen(text);
  if (!p || !len || len > (react_to ? REACTION_MAX : TEXT_MAX) || p->cost > MAX_COST) return 0;
  Letter* l = nullptr;
  for (auto& o : out_) {
    if (o.stage == FREE) { l = &o; break; }
    if (o.stage >= DELIVERED && (!l || o.ticket < l->ticket)) l = &o;
  }
  if (!l) return 0;
  memset(l, 0, sizeof *l);
  // Without a clock: the time since the start, which others take as "no clock". The odd fraction
  // keeps two equal texts apart.
  uint32_t t = now(); uint8_t r[2]; host_->random(r, 2);
  double when = (t ? (double)t : (double)(up_ms_ / 1000)) + (double)(r[0] << 8 | r[1]) / 65536.0;
  l->len = react_to ? build_reaction(me_, addr_, to, when, react_to, text, l->body, l->id)
                    : build_message(me_, addr_, to, when, text, len, l->body, l->id);
  if (!l->len) return 0;
  memcpy(l->to, to, HASH); l->stage = NEW;
  if (!++next_ticket_) next_ticket_ = 1;
  return l->ticket = next_ticket_;
}

const uint8_t* Node::messageId(uint32_t ticket) const {
  for (auto& l : out_) if (l.stage != FREE && l.ticket == ticket) return l.id;
  return nullptr;
}

void Node::finish(Letter& l, Stage s, const Rx* receipt) {
  if (quick_out_ == &l - out_) { quick_.stop(); quick_out_ = -1; }
  l.stage = s; ev_->onDelivery(l.ticket, s == DELIVERED ? Sent::DELIVERED : Sent::FAILED, l.attempt, receipt);
}

bool Node::transmit(Letter& l, Peer& p) {
  static uint8_t tok[MTU], pkt[MTU]; uint8_t fresh[48];
  host_->random(fresh, sizeof fresh);                    // a new key each time, or relays drop it as a repeat
  uint8_t id[HASH]; identity_hash(p.pub, id);
  size_t n = token_seal(p.has_ratchet ? p.ratchet : p.pub, id, fresh, fresh + 32, l.body, l.len, tok);
  crypto_wipe(fresh, sizeof fresh);
  n = build_data(l.to, p.has_via ? p.via : nullptr, tok, n, pkt);
  if (!host_->send(pkt, n)) return false;
  packet_hash(pkt, n, l.hash[l.attempt]); l.attempt++;
  return true;
}

void Node::step(Letter& l) {
  Peer* p = get(l.to);
  switch (l.stage) {
    case NEW:                                            // a person not heard since the start needs a path first
      if (!p) { finish(l, FAILED); return; }
      if (p->heard_ms) { l.stage = READY; l.due = now_; return; }
      ask(l.to); l.asked++; l.stage = PATH; l.due = now_ + PATH_WAIT_MS; return;
    case PATH:
      if (!p) { finish(l, FAILED); return; }
      if (p->heard_ms || past(l.due)) {
        if (p->has_key) { l.stage = READY; l.due = now_; }
        else if (l.asked >= ASK_TIMES) finish(l, FAILED);
        else l.stage = NEW;                              // ask again
      }
      return;
    case READY:
      if (!p) { finish(l, FAILED); return; }
      if (p->cost && !l.stamped) { if (p->cost > MAX_COST) finish(l, FAILED); else l.stage = STAMPING; return; }
      if (!past(l.due)) return;
      if (!transmit(l, *p)) { l.due = now_ + 1000; return; }
      { uint8_t r[2]; host_->random(r, 2); l.due = now_ + retry_ms + (r[0] << 8 | r[1]) % (retry_ms / 4 + 1); }
      l.stage = SENT; ev_->onDelivery(l.ticket, Sent::TRYING, l.attempt, nullptr); return;
    case SENT:
      if (!past(l.due)) return;
      if (l.attempt >= ATTEMPTS) { finish(l, FAILED); return; }
      l.stage = READY; l.due = now_;
      if (l.attempt == 2) { ask(l.to); l.due += PATH_AGAIN_MS; }     // the way there may have changed
      return;
    default: return;
  }
}

// ---- proof of work, a slice at a time ----
void Node::work() {
  if (!quick_.active()) {
    quick_ask_ = quick_out_ = -1; uint8_t seed[8]; host_->random(seed, 8);
    for (int i = 0; i < 4 && quick_ask_ < 0; i++) if (asks_[i].used && asks_[i].pending) {
      uint8_t mat[32]; memcpy(mat, asks_[i].want, HASH); memcpy(mat + HASH, asks_[i].tag, 16);
      quick_.start(mat, 32, STAMP_NET, WORK_PATH, seed); quick_ask_ = i;
    }
    for (int i = 0; i < OUTBOX && quick_ask_ < 0 && quick_out_ < 0; i++) if (out_[i].stage == STAMPING) {
      Peer* p = get(out_[i].to);
      if (!p) { finish(out_[i], FAILED); continue; }
      if (!p->cost) { out_[i].stage = READY; continue; }
      quick_.start(out_[i].id, 32, STAMP_MSG, work_bits(p->cost < MAX_COST ? p->cost : MAX_COST), seed); quick_out_ = i;
    }
  }
  if (quick_.active()) {
    if (!quick_.run(tries_per_loop)) return;
    if (quick_ask_ >= 0) {
      Ask& a = asks_[quick_ask_]; uint8_t pkt[MTU];
      host_->send(pkt, build_path_request(a.want, me_.hash, a.tag, quick_.stamp(), pkt)); a.pending = false; a.at = now_;
    } else if (quick_out_ >= 0) {
      Letter& l = out_[quick_out_]; l.len = add_stamp(l.body, l.len, quick_.stamp()); l.stamped = true; l.stage = READY; l.due = now_;
    }
    quick_ask_ = quick_out_ = -1;
  } else if (slow_.active() && slow_.run(tries_per_loop)) {
    memcpy(stamp_, slow_.stamp(), STAMP_NET); has_stamp_ = true; saveMe();
  }
}

void Node::sendAnnounce() {
  uint8_t pkt[MTU], rnd[5]; host_->random(rnd, 5);
  uint64_t t = announceTime();
  if (t - ratchet_time_ >= RATCHET_DAY) { newRatchet(t); saveMe(); }     // kept before anyone can use it
  if (!host_->send(pkt, build_announce(me_, name_, ratchet_pub_, rnd, t, stamp_, want_response_ && !want_announce_, pkt))) { announced_at_ = now_ - SPACING_MS + 1000; announced_ = true; return; }
  last_time_ = t; saveMe();
  want_announce_ = want_response_ = false; announced_ = true; announced_at_ = now_;
}

void Node::loop(uint32_t now_ms) {
  if (!host_) return;
  up_ms_ += now_ms - now_; now_ = now_ms;
  if (has_stamp_ && announced_ && name_[0] && announce_every_ms && now_ - announced_at_ >= announce_every_ms) want_announce_ = true;
  if (has_stamp_ && (want_announce_ || want_response_) && (!announced_ || now_ - announced_at_ >= SPACING_MS)) sendAnnounce();
  for (auto& l : out_) {
    if (l.stage == FREE || l.stage >= DELIVERED) continue;
    bool wait = false;                                   // one at a time to each person, in order
    for (auto& o : out_) wait |= o.stage != FREE && o.stage < DELIVERED && o.ticket < l.ticket && !memcmp(o.to, l.to, HASH);
    if (!wait) step(l);
  }
  links_.loop(now_);
  work();
  if (dirty_ && now_ - dirty_at_ >= SAVE_LATER_MS) savePeople();
}

} // namespace lxmf
