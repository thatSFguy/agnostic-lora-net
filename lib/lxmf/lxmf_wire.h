// The packets of a small LXMF client: announces and single-packet ("opportunistic") messages.
// Pure functions over fixed buffers. § = SPEC.md of thatSFguy/reticulum-specifications.
#pragma once

#include "rns_crypto.h"

namespace lxmf {

constexpr size_t MTU       = 500;
constexpr size_t NAME_MAX_ = 32;                  // with the NUL
constexpr size_t STAMP_MSG = 32;                  // a message's proof of work
constexpr size_t STAMP_NET = 14;                  // an announce's or a path request's
constexpr size_t HEADER    = 2 + HASH + 1;        // a packet without a relay's address
constexpr size_t BODY_MAX  = 383;                 // what fits encrypted in one packet, a relay's address included
constexpr size_t PAYLOAD_MAX = BODY_MAX - HASH - 64;
// array, time, empty title, text with its header, no fields; and room for a proof of work.
constexpr size_t TEXT_MAX  = PAYLOAD_MAX - (1 + 9 + 2 + 3 + 1) - (2 + STAMP_MSG);

enum : uint8_t { CTX_NONE = 0x00, CTX_PATH_RESPONSE = 0x0B };

extern const uint8_t DELIVERY_NAME[10];           // name hash of "lxmf.delivery"
extern const uint8_t PATH_REQUEST_DEST[HASH];     // where path requests go (§7.1)

// ---- announces (§4) ----
struct Announce {
  uint8_t  dest[HASH];
  uint8_t  pub[64];
  uint8_t  ratchet[32];  bool has_ratchet;
  uint8_t  via[HASH];    bool has_via;            // the relay it came through
  uint8_t  random[10];
  uint64_t time;                                  // the sender's clock, Unix seconds; may be nonsense
  uint8_t  hops;                                  // 1 = heard directly
  uint8_t  cost;                                  // bits of work wanted per message, 0 = none
  char     name[NAME_MAX_];
};
// The proof of work of an announce covers this: address, public key, name hash.
constexpr size_t ANNOUNCE_WORK = HASH + 64 + 10;
void   announce_work(const Identity& me, uint8_t out[ANNOUNCE_WORK]);
// `ratchet`: the public key to encrypt to for now (§7.3), or nullptr. Without one Sideband and
// NomadNet send even the shortest message over a link.
size_t build_announce(const Identity& me, const char* name, const uint8_t* ratchet, const uint8_t random[5], uint64_t time,
                      const uint8_t stamp[STAMP_NET], bool path_response, uint8_t out[MTU]);
// False unless it is a correctly signed lxmf.delivery announce. Announces without proof of work are
// accepted: older Reticulum versions send none.
bool   parse_announce(const uint8_t* pkt, size_t n, Announce& out);

// ---- messages (§5) ----
// The signed body, without a proof of work: sender, signature, payload. Returns its length, 0 if
// the text is too long. `id` is the message's 32-byte id, which the proof of work covers.
size_t build_message(const Identity& me, const uint8_t from[HASH], const uint8_t to[HASH], double time,
                     const char* text, size_t text_len, uint8_t out[BODY_MAX], uint8_t id[32]);
size_t add_stamp(uint8_t body[BODY_MAX], size_t n, const uint8_t stamp[STAMP_MSG]);

struct Message {
  const uint8_t* from;                            // these point into the body
  const uint8_t* title; size_t title_len;
  const uint8_t* text;  size_t text_len;
  double         time;
  bool           fields;                          // something besides text came along
  uint8_t        id[32];
};
// Reads a body; check_message then tells whether `pub` signed it.
bool parse_message(const uint8_t* body, size_t n, const uint8_t to[HASH], Message& out);
bool check_message(const uint8_t* body, size_t n, const uint8_t to[HASH], const uint8_t pub[64]);

// ---- packets (§2) ----
// Data for one address, through the relay `via` if there is one.
size_t build_data(const uint8_t to[HASH], const uint8_t* via, const uint8_t* token, size_t n, uint8_t out[MTU]);
size_t build_path_request(const uint8_t want[HASH], const uint8_t me[HASH], const uint8_t tag[16],
                          const uint8_t stamp[STAMP_NET], uint8_t out[MTU]);
size_t build_proof(const Identity& me, const uint8_t packet_hash[32], uint8_t out[MTU]);
bool   packet_hash(const uint8_t* pkt, size_t n, uint8_t out[32]);

// Copies UTF-8 text without control characters, cut at a whole character.
void copy_text(char* out, size_t cap, const uint8_t* in, size_t n, bool lines);

} // namespace lxmf
