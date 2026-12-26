// The T-Deck's messenger as a program: Reticulum's PipeInterface starts it and exchanges packets
// with it over stdin and stdout (HDLC frames). Commands come over a second pipe, answers go out
// over a third, one per line, texts in hex.  client <folder> <commands> <answers>
//   client work <hex>   finds the proof of work of an announce
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#include <string>

#include "../deck/net/LxmfMessenger.h"

static uint32_t ms() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000); }
static int answers;
static void say(const char* f, ...) { static char b[8192]; va_list a; va_start(a, f); int n = vsnprintf(b, sizeof b - 1, f, a); va_end(a); b[n++] = '\n'; if (write(answers, b, n) != n) exit(1); }
static std::string hex(const void* d, size_t n) { std::string s; char b[3]; for (size_t i = 0; i < n; i++) { snprintf(b, 3, "%02x", ((const uint8_t*)d)[i]); s += b; } return s; }
static std::string unhex(const std::string& h) { std::string s; for (size_t i = 0; i + 1 < h.size(); i += 2) s += (char)strtoul(h.substr(i, 2).c_str(), nullptr, 16); return s; }

struct Pc : lxmf::Host {
  std::string dir; int lose = 0;                                   // percent of the packets, both ways
  uint8_t* grab(size_t n) override { return (uint8_t*)malloc(n); }
  void drop(uint8_t* p) override { free(p); }
  bool send(const uint8_t* p, size_t n) override {
    if (lose && rand() % 100 < lose) return true;
    std::string f = "~"; for (size_t i = 0; i < n; i++) if (p[i] == 0x7E || p[i] == 0x7D) { f += '}'; f += (char)(p[i] ^ 0x20); } else f += (char)p[i];
    f += '~'; return write(1, f.data(), f.size()) == (ssize_t)f.size();
  }
  void random(uint8_t* o, size_t n) override { if (getrandom(o, n, 0) != (ssize_t)n) exit(1); }
  size_t load(const char* f, uint8_t* o, size_t cap) override { FILE* h = fopen((dir + "/" + f).c_str(), "rb"); if (!h) return 0; size_t n = fread(o, 1, cap, h); fclose(h); return n; }
  bool save(const char* f, const uint8_t* d, size_t n) override {
    std::string at = dir + "/" + f; FILE* h = fopen((at + ".new").c_str(), "wb"); if (!h) return false;
    bool ok = fwrite(d, 1, n, h) == n; return fclose(h) == 0 && ok && rename((at + ".new").c_str(), at.c_str()) == 0;
  }
};
struct Print : MessengerEvents {
  void onMessage(const MsgIn& m) override {
    std::string kind = m.reaction_to ? "reaction" : m.image ? "picture" : "message", more = "-";
    if (m.reaction_to) more = hex(m.reaction_to, 32) + " " + hex(m.reaction, strlen(m.reaction));
    if (m.image) { uint8_t h[32]; lxmf::Bytes b{m.image, m.image_len}; lxmf::sha256(&b, 1, h); more = std::string(m.image_type) + " " + hex(h, 32); }
    say("%s %s %s %s %u %s %s", kind.c_str(), hex(m.addr, 16).c_str(), hex(m.text, strlen(m.text)).c_str(), m.link ? "link" : "packet", m.signal.hops, m.verified ? "verified" : "unknown", more.c_str());
  }
  void onDelivery(uint32_t t, Delivery d, uint8_t n, const Signal* r) override { say("delivery %u %s %u %u", t, d == Delivery::DELIVERED ? "delivered" : d == Delivery::FAILED ? "failed" : "trying", n, r ? r->hops : 0); }
  void onTransfer(size_t done, size_t total) override { say("transfer %zu %zu", done, total); }
};

int main(int n_args, char** v) {
  if (n_args == 3) {
    std::string m = unhex(v[2]); uint8_t seed[8]; if (getrandom(seed, 8, 0) != 8) return 1;
    lxmf::Work w; w.start((const uint8_t*)m.data(), m.size(), lxmf::STAMP_NET, lxmf::WORK_ANNOUNCE, seed); while (!w.run(100000)) {}
    puts(hex(w.stamp(), lxmf::STAMP_NET).c_str()); return 0;
  }
  static Pc pc; pc.dir = v[1]; static Print print; static LxmfMessenger m(pc, ms, "test"); Messenger& net = m;
  int cmds = open(v[2], O_RDWR | O_NONBLOCK); answers = open(v[3], O_RDWR); if (cmds < 0 || answers < 0) return 1;
  m.node.tries_per_loop = 20000; m.node.retry_ms = 3000; net.begin(&print); say("address %s", hex(net.address(), 16).c_str());
  std::string line; uint8_t pkt[600]; size_t n = 0; bool esc = false, was_ready = false;
  for (;;) {
    pollfd p[2] = {{0, POLLIN, 0}, {cmds, POLLIN, 0}}; poll(p, 2, m.node.ready() ? 5 : 0);
    char b[4096];
    if (p[0].revents) {
      ssize_t got = read(0, b, sizeof b); if (got <= 0) return 0;
      for (ssize_t i = 0; i < got; i++) {
        uint8_t c = (uint8_t)b[i];
        if (c == 0x7E) { if (n && !(pc.lose && rand() % 100 < pc.lose)) m.receive(pkt, n); n = 0; esc = false; }
        else if (c == 0x7D) esc = true;
        else { if (n < sizeof pkt) pkt[n++] = esc ? c ^ 0x20 : c; esc = false; }
      }
    }
    if (p[1].revents & POLLIN) {
      ssize_t got = read(cmds, b, sizeof b);
      for (ssize_t i = 0; i < got; i++) {
        if (b[i] != '\n') { line += b[i]; continue; }
        std::string c = line.substr(0, line.find(' ')), arg = line.size() > c.size() ? line.substr(c.size() + 1) : "", to = unhex(arg.substr(0, 32)); line.clear();
        if (c == "name") net.setName(unhex(arg).c_str());
        else if (c == "lose") pc.lose = atoi(arg.c_str());
        else if (c == "announce") net.announce();
        else if (c == "add") say("added %d", net.addContact((const uint8_t*)to.data()));
        else if (c == "send") say("ticket %u", net.send((const uint8_t*)to.data(), unhex(arg.substr(33)).c_str()));
        else if (c == "react") { std::string id = unhex(arg.substr(33, 64)); say("ticket %u", net.react((const uint8_t*)to.data(), (const uint8_t*)id.data(), unhex(arg.substr(98)).c_str())); }
        else if (c == "people") {
          Person q; say("time %u", net.now());
          for (int k = 0; k < net.heardCount(); k++) if (net.heard(k, q)) say("heard %s %s %u", hex(q.addr, 16).c_str(), hex(q.name, strlen(q.name)).c_str(), q.hops);
          for (int k = 0; k < net.contactCount(); k++) if (net.contact(k, q)) say("contact %s", hex(q.addr, 16).c_str());
          say("end");
        }
      }
    }
    net.loop(); if (m.node.ready() != was_ready) { was_ready = true; say("ready"); }
  }
}
