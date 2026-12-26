// The receiving end of Reticulum links: others open one to send a message that needs a delivery
// proof of its own (LXMF's "direct" method) or that does not fit in one packet, like a picture.
// We only answer; we never open one.
//
// § = SPEC.md of thatSFguy/reticulum-specifications: 6 links, 10 transfers in parts.
#pragma once

#include "lxmf_wire.h"
#include "rns_edge.h"
#include "sha256.h"

namespace lxmf {

class Host;

class LinkUser {
public:
  enum Got : uint8_t { TAKEN, WHO, BAD };         // WHO: the sender's key is not known (yet)
  // A message as §5.2 packs it, with our address in front. `last`: nobody will ask again.
  virtual Got  onLinkMessage(const uint8_t* body, size_t n, const Rx& rx, bool last) = 0;
  virtual void onPart(size_t done, size_t total) = 0;      // total 0: that transfer has ended
};

class Links {
public:
  static constexpr int LINKS = 4, TRANSFERS = 2;
  void begin(Host* host, LinkUser* user, const Identity* me, const uint8_t* addr) { host_ = host; user_ = user; me_ = me; addr_ = addr; }
  void receive(const mesh::RnsPacket& p, const Rx& rx, uint32_t now);
  void loop(uint32_t now);
  int  open() const { int n = 0; for (auto& l : links_) n += l.stage != FREE; return n; }

private:
  enum Stage : uint8_t { FREE, ASKED, OPEN };
  struct Link {
    Stage    stage;
    uint8_t  id[HASH], keys[64];
    uint8_t  answer[99], answer_len;
    uint16_t mtu;
    uint32_t born, heard, rtt;
    uint8_t  whole[64]; bool has_whole; uint32_t again;     // the proof of the last transfer; when to repeat it
  };
  enum Step : uint8_t { NONE, PARTS, CHECK, DECRYPT, DELIVER };
  struct Transfer {
    Step     step;
    int8_t   link;                                // -1 = it is closed; all parts are here already
    uint8_t  hash[32], salt[4], keys[64];
    uint8_t  *buf, *map, *got;                    // one piece of the host's memory
    uint32_t size, parts, sdu;
    uint32_t known, have, next, reach;            // part hashes known, parts here, first one missing, end of what was asked
    uint32_t window, window_min, window_max, asked, slow;
    bool     want_map;
    uint32_t last, asked_at, bytes; float rate;   // bytes per second
    uint8_t  retries;
    uint32_t at, len, due; uint8_t iv[16];        // checking and decrypting, piece by piece
    mesh::Sha256 h1, h2;
    Rx       rx;
  };

  void   request(const mesh::RnsPacket& p, uint32_t now);
  void   offer(int link, const uint8_t* d, size_t n);
  void   part(int link, const uint8_t* d, size_t n, const Rx& rx);
  void   mapUpdate(int link, const uint8_t* d, size_t n);
  void   ask(Transfer& t);
  void   refuse(int link, const uint8_t hash[32]);
  void   end(Transfer& t);
  void   work(Transfer& t);
  void   close(int link);
  uint32_t patience(const Transfer& t) const;
  Transfer* find(int link, const uint8_t* hash);
  bool   say(const Link& l, uint8_t context, const uint8_t* d, size_t n);
  bool   has(const Transfer& t, uint32_t i) const { return t.got[i / 8] >> (i % 8) & 1; }
  bool   past(uint32_t t) const { return (int32_t)(now_ - t) >= 0; }

  Host* host_ = nullptr; LinkUser* user_ = nullptr; const Identity* me_ = nullptr; const uint8_t* addr_ = nullptr;
  uint32_t now_ = 0;
  Link     links_[LINKS] = {};
  Transfer transfers_[TRANSFERS] = {};
};

} // namespace lxmf
