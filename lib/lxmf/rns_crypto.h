// The cryptography a Reticulum end point needs, on top of monocypher (Ed25519, X25519) and
// lib/mesh's SHA-256. No heap, no Arduino: the same code runs in the PC tests.
// Section numbers (§) are those of github.com/thatSFguy/reticulum-specifications, SPEC.md.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace lxmf {

constexpr size_t HASH = 16;               // truncated hash: identities, destinations, packets
constexpr size_t TOKEN_OVERHEAD = 32 + 16 + 32;   // ephemeral key, IV, HMAC
constexpr size_t token_len(size_t plain) { return TOKEN_OVERHEAD + (plain / 16 + 1) * 16; }

struct Bytes { const uint8_t* p; size_t n; };

void sha256(const Bytes* parts, int count, uint8_t out[32]);
void hmac_sha256(const uint8_t* key, size_t key_len, const Bytes* parts, int count, uint8_t out[32]);
void hkdf_sha256(const uint8_t* ikm, size_t ikm_len, const uint8_t* salt, size_t salt_len, uint8_t* out, size_t out_len);

// AES-256-CBC with PKCS#7 padding. cbc_encrypt writes (n / 16 + 1) * 16 bytes; cbc_decrypt works
// in place and returns the length without the padding, -1 if the padding is wrong.
void aes256_cbc_encrypt(const uint8_t key[32], const uint8_t iv[16], const uint8_t* in, size_t n, uint8_t* out);
int  aes256_cbc_decrypt(const uint8_t key[32], const uint8_t iv[16], uint8_t* buf, size_t n);
// Whole blocks in place, padding left alone; iv becomes what the next piece needs.
void aes256_cbc_blocks(const uint8_t key[32], uint8_t iv[16], uint8_t* buf, size_t n);
int  unpadded(const uint8_t* buf, size_t n);       // length without the padding, -1 if it is wrong

// Us: a 64-byte private key (X25519, then the Ed25519 seed), as Reticulum stores it (§1.3).
struct Identity {
  uint8_t prv[64];
  uint8_t pub[64];         // X25519, then Ed25519 (§1.1)
  uint8_t sign_key[64];    // what monocypher signs with
  uint8_t hash[HASH];
  void from_private(const uint8_t key[64]);
  void sign(const uint8_t* msg, size_t n, uint8_t sig[64]) const;
};
bool verify(const uint8_t pub[64], const uint8_t* msg, size_t n, const uint8_t sig[64]);
bool verify(const uint8_t pub[64], const Bytes* parts, int count, const uint8_t sig[64]);
void identity_hash(const uint8_t pub[64], uint8_t out[HASH]);
void name_hash(const char* full_name, uint8_t out[10]);
void dest_hash(const uint8_t name[10], const uint8_t identity[HASH], uint8_t out[HASH]);   // §1.2

// The encrypted token of §3. `to_x25519` is their ratchet if they announced one, else the first
// half of their public key; `eph_prv` and `iv` must be fresh random bytes. Returns the length.
size_t token_seal(const uint8_t to_x25519[32], const uint8_t to_identity[HASH], const uint8_t eph_prv[32],
                  const uint8_t iv[16], const uint8_t* plain, size_t n, uint8_t* out);
// Opens in place: the text starts at tok + 48. Returns its length, -1 if it is not for us.
// The key is the first half of our private key or a ratchet's; a wrong key leaves tok as it was.
int  token_open(const uint8_t x25519_prv[32], const uint8_t identity[HASH], uint8_t* tok, size_t n);
inline int token_open(const Identity& me, uint8_t* tok, size_t n) { return token_open(me.prv, me.hash, tok, n); }

// The same on a link, whose two ends already share the keys (§6.4): no key in front, and the text
// starts at tok + 16.
constexpr size_t LINK_OVERHEAD = 16 + 32;
void   link_keys(const uint8_t eph_prv[32], const uint8_t their_x25519[32], const uint8_t link_id[HASH], uint8_t keys[64]);
size_t link_seal(const uint8_t keys[64], const uint8_t iv[16], const uint8_t* plain, size_t n, uint8_t* out);
int    link_open(const uint8_t keys[64], uint8_t* tok, size_t n);

// Proof of work (§5.7.2): find bytes that make SHA-256(material, bytes) small enough. The search
// is cut into slices so that a screen and a radio can run beside it.
// A cost is kept as the largest allowed value of the digest's first 8 bytes.
constexpr uint64_t WORK_ANNOUNCE = 0x0000016a09e66780ULL;   // 23.5 bits (§4.7)
constexpr uint64_t WORK_PATH     = 0x000125e857118000ULL;   // 15.8 bits (§7.1)
constexpr uint64_t work_bits(int bits) { return 1ULL << (64 - bits); }     // 1..63

class Work {
public:
  void start(const uint8_t* material, size_t n, size_t stamp_len, uint64_t limit, const uint8_t seed[8]);
  bool run(uint32_t tries);                // true once found
  void stop() { active_ = false; }
  bool active() const { return active_; }
  const uint8_t* stamp() const { return stamp_; }
private:
  uint32_t mid_[8];                        // state after the material's full blocks
  uint8_t  tail_[128];                     // the rest, the stamp and SHA-256's padding
  uint8_t  stamp_[32];
  size_t   at_ = 0, len_ = 0, blocks_ = 0;
  uint64_t limit_ = 0;
  uint32_t n_ = 0;
  bool     active_ = false;
};
bool work_ok(const uint8_t* material, size_t n, const uint8_t* stamp, size_t stamp_len, uint64_t limit);

} // namespace lxmf
