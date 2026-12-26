#include "rns_crypto.h"

#include <string.h>

#include "monocypher-ed25519.h"
#include "monocypher.h"
#include "sha256.h"

namespace lxmf {

// ---- hashes ----
void sha256(const Bytes* parts, int count, uint8_t out[32]) {
  mesh::Sha256 h;
  for (int i = 0; i < count; i++) if (parts[i].n) h.update(parts[i].p, parts[i].n);
  h.final(out);
}

void hmac_sha256(const uint8_t* key, size_t key_len, const Bytes* parts, int count, uint8_t out[32]) {
  uint8_t k[64] = {0};
  if (key_len > 64) mesh::sha256(key, key_len, k); else if (key_len) memcpy(k, key, key_len);
  for (auto& b : k) b ^= 0x36;
  mesh::Sha256 h; h.update(k, 64);
  for (int i = 0; i < count; i++) if (parts[i].n) h.update(parts[i].p, parts[i].n);
  uint8_t inner[32]; h.final(inner);
  for (auto& b : k) b ^= 0x36 ^ 0x5c;
  mesh::Sha256 o; o.update(k, 64); o.update(inner, 32); o.final(out);
  crypto_wipe(k, sizeof k);
}

void hkdf_sha256(const uint8_t* ikm, size_t ikm_len, const uint8_t* salt, size_t salt_len, uint8_t* out, size_t out_len) {
  uint8_t prk[32], t[32]; size_t t_len = 0;
  Bytes in{ikm, ikm_len}; hmac_sha256(salt, salt_len, &in, 1, prk);
  for (uint8_t i = 1; out_len; i++) {
    Bytes p[2] = {{t, t_len}, {&i, 1}}; uint8_t next[32];
    hmac_sha256(prk, 32, p, 2, next); memcpy(t, next, 32); t_len = 32;
    size_t n = out_len < 32 ? out_len : 32;
    memcpy(out, t, n); out += n; out_len -= n;
  }
  crypto_wipe(prk, sizeof prk); crypto_wipe(t, sizeof t);
}

// ---- AES-256 (FIPS 197) ----
static const uint8_t SBOX[256] = {
  0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
  0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
  0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
  0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
  0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
  0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
  0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
  0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16};

static uint8_t x2(uint8_t a) { return (uint8_t)(a << 1) ^ (a & 0x80 ? 0x1b : 0); }

struct Aes256 {
  uint8_t rk[240];
  explicit Aes256(const uint8_t key[32]) {
    memcpy(rk, key, 32);
    uint8_t rcon = 1;
    for (int i = 32; i < 240; i += 4) {
      uint8_t t[4]; memcpy(t, rk + i - 4, 4);
      if (i % 32 == 0) {
        uint8_t f = t[0];
        t[0] = SBOX[t[1]] ^ rcon; t[1] = SBOX[t[2]]; t[2] = SBOX[t[3]]; t[3] = SBOX[f]; rcon = x2(rcon);
      } else if (i % 32 == 16) for (auto& b : t) b = SBOX[b];
      for (int k = 0; k < 4; k++) rk[i + k] = rk[i + k - 32] ^ t[k];
    }
  }
  ~Aes256() { crypto_wipe(rk, sizeof rk); }
  void add(uint8_t s[16], int round) const { for (int i = 0; i < 16; i++) s[i] ^= rk[round * 16 + i]; }

  void encrypt(uint8_t s[16]) const {
    add(s, 0);
    for (int r = 1; r <= 14; r++) {
      uint8_t t[16];
      for (int i = 0; i < 16; i++) t[i] = SBOX[s[(i * 5) & 15]];          // SubBytes, ShiftRows
      if (r < 14) for (int c = 0; c < 16; c += 4) {                       // MixColumns
        uint8_t* a = t + c, all = a[0] ^ a[1] ^ a[2] ^ a[3], f = a[0];
        a[0] ^= all ^ x2(a[0] ^ a[1]); a[1] ^= all ^ x2(a[1] ^ a[2]);
        a[2] ^= all ^ x2(a[2] ^ a[3]); a[3] ^= all ^ x2(a[3] ^ f);
      }
      memcpy(s, t, 16); add(s, r);
    }
  }
  void decrypt(uint8_t s[16], const uint8_t inv[256]) const {
    for (int r = 14; r >= 1; r--) {
      add(s, r);
      if (r < 14) for (int c = 0; c < 16; c += 4) {                       // MixColumns backwards
        uint8_t* a = s + c;
        uint8_t u = x2(x2(a[0] ^ a[2])), v = x2(x2(a[1] ^ a[3]));
        a[0] ^= u; a[1] ^= v; a[2] ^= u; a[3] ^= v;
        uint8_t all = a[0] ^ a[1] ^ a[2] ^ a[3], f = a[0];
        a[0] ^= all ^ x2(a[0] ^ a[1]); a[1] ^= all ^ x2(a[1] ^ a[2]);
        a[2] ^= all ^ x2(a[2] ^ a[3]); a[3] ^= all ^ x2(a[3] ^ f);
      }
      uint8_t t[16];
      for (int i = 0; i < 16; i++) t[(i * 5) & 15] = inv[s[i]];
      memcpy(s, t, 16);
    }
    add(s, 0);
  }
};

void aes256_cbc_encrypt(const uint8_t key[32], const uint8_t iv[16], const uint8_t* in, size_t n, uint8_t* out) {
  Aes256 aes(key);
  const uint8_t* prev = iv;
  size_t total = (n / 16 + 1) * 16; uint8_t pad = (uint8_t)(total - n);
  for (size_t o = 0; o < total; o += 16) {
    uint8_t b[16];
    for (size_t i = 0; i < 16; i++) b[i] = (o + i < n ? in[o + i] : pad) ^ prev[i];
    aes.encrypt(b); memcpy(out + o, b, 16); prev = out + o;
  }
}

void aes256_cbc_blocks(const uint8_t key[32], uint8_t iv[16], uint8_t* buf, size_t n) {
  Aes256 aes(key);
  uint8_t inv[256]; for (int i = 0; i < 256; i++) inv[SBOX[i]] = (uint8_t)i;
  uint8_t cur[16];
  for (size_t o = 0; o + 16 <= n; o += 16) {
    memcpy(cur, buf + o, 16); aes.decrypt(buf + o, inv);
    for (int i = 0; i < 16; i++) buf[o + i] ^= iv[i];
    memcpy(iv, cur, 16);
  }
}
int unpadded(const uint8_t* buf, size_t n) {
  if (!n || n % 16) return -1;
  uint8_t pad = buf[n - 1];
  if (pad < 1 || pad > 16) return -1;
  for (size_t i = n - pad; i < n; i++) if (buf[i] != pad) return -1;
  return (int)(n - pad);
}
int aes256_cbc_decrypt(const uint8_t key[32], const uint8_t iv[16], uint8_t* buf, size_t n) {
  if (!n || n % 16) return -1;
  uint8_t v[16]; memcpy(v, iv, 16);
  aes256_cbc_blocks(key, v, buf, n);
  return unpadded(buf, n);
}

// ---- identities ----
void Identity::from_private(const uint8_t key[64]) {
  memcpy(prv, key, 64);
  crypto_x25519_public_key(pub, prv);
  uint8_t seed[32]; memcpy(seed, prv + 32, 32);      // monocypher wipes the seed it is given
  crypto_ed25519_key_pair(sign_key, pub + 32, seed);
  identity_hash(pub, hash);
}
void Identity::sign(const uint8_t* msg, size_t n, uint8_t sig[64]) const { crypto_ed25519_sign(sig, sign_key, msg, n); }
bool verify(const uint8_t pub[64], const uint8_t* msg, size_t n, const uint8_t sig[64]) {
  return crypto_ed25519_check(sig, pub + 32, msg, n) == 0;
}
// As crypto_ed25519_check, for a message in pieces: a picture need not be copied together.
bool verify(const uint8_t pub[64], const Bytes* parts, int count, const uint8_t sig[64]) {
  crypto_sha512_ctx c; uint8_t h[64], r[32];
  crypto_sha512_init(&c); crypto_sha512_update(&c, sig, 32); crypto_sha512_update(&c, pub + 32, 32);
  for (int i = 0; i < count; i++) if (parts[i].n) crypto_sha512_update(&c, parts[i].p, parts[i].n);
  crypto_sha512_final(&c, h); crypto_eddsa_reduce(r, h);
  return crypto_eddsa_check_equation(sig, pub + 32, r) == 0;
}
void identity_hash(const uint8_t pub[64], uint8_t out[HASH]) {
  uint8_t h[32]; mesh::sha256(pub, 64, h); memcpy(out, h, HASH);
}
void name_hash(const char* full_name, uint8_t out[10]) {
  uint8_t h[32]; mesh::sha256((const uint8_t*)full_name, strlen(full_name), h); memcpy(out, h, 10);
}
void dest_hash(const uint8_t name[10], const uint8_t identity[HASH], uint8_t out[HASH]) {
  Bytes p[2] = {{name, 10}, {identity, HASH}}; uint8_t h[32]; sha256(p, 2, h); memcpy(out, h, HASH);
}

// ---- tokens ----
size_t token_seal(const uint8_t to_x25519[32], const uint8_t to_identity[HASH], const uint8_t eph_prv[32],
                  const uint8_t iv[16], const uint8_t* plain, size_t n, uint8_t* out) {
  uint8_t shared[32], keys[64];
  crypto_x25519_public_key(out, eph_prv);
  crypto_x25519(shared, eph_prv, to_x25519);
  hkdf_sha256(shared, 32, to_identity, HASH, keys, 64);      // the salt is the identity, also with a ratchet
  memcpy(out + 32, iv, 16);
  size_t c = (n / 16 + 1) * 16;
  aes256_cbc_encrypt(keys + 32, iv, plain, n, out + 48);
  Bytes mac{out + 32, 16 + c}; hmac_sha256(keys, 32, &mac, 1, out + 48 + c);
  crypto_wipe(shared, sizeof shared); crypto_wipe(keys, sizeof keys);
  return 48 + c + 32;
}

int token_open(const uint8_t prv[32], const uint8_t identity[HASH], uint8_t* tok, size_t n) {
  if (n < TOKEN_OVERHEAD + 16 || (n - TOKEN_OVERHEAD) % 16) return -1;
  uint8_t shared[32], keys[64], mac[32]; size_t c = n - TOKEN_OVERHEAD;
  crypto_x25519(shared, prv, tok);
  hkdf_sha256(shared, 32, identity, HASH, keys, 64);
  Bytes in{tok + 32, 16 + c}; hmac_sha256(keys, 32, &in, 1, mac);
  int got = -1;
  if (crypto_verify32(mac, tok + 48 + c) == 0) got = aes256_cbc_decrypt(keys + 32, tok + 32, tok + 48, c);
  crypto_wipe(shared, sizeof shared); crypto_wipe(keys, sizeof keys);
  return got;
}

void link_keys(const uint8_t eph_prv[32], const uint8_t their_x25519[32], const uint8_t link_id[HASH], uint8_t keys[64]) {
  uint8_t shared[32]; crypto_x25519(shared, eph_prv, their_x25519);
  hkdf_sha256(shared, 32, link_id, HASH, keys, 64); crypto_wipe(shared, sizeof shared);
}
size_t link_seal(const uint8_t keys[64], const uint8_t iv[16], const uint8_t* plain, size_t n, uint8_t* out) {
  size_t c = (n / 16 + 1) * 16; memcpy(out, iv, 16);
  aes256_cbc_encrypt(keys + 32, iv, plain, n, out + 16);
  Bytes in{out, 16 + c}; hmac_sha256(keys, 32, &in, 1, out + 16 + c);
  return 16 + c + 32;
}
int link_open(const uint8_t keys[64], uint8_t* tok, size_t n) {
  if (n < LINK_OVERHEAD + 16 || (n - LINK_OVERHEAD) % 16) return -1;
  uint8_t mac[32]; size_t c = n - LINK_OVERHEAD;
  Bytes in{tok, 16 + c}; hmac_sha256(keys, 32, &in, 1, mac);
  return crypto_verify32(mac, tok + 16 + c) == 0 ? aes256_cbc_decrypt(keys + 32, tok, tok + 16, c) : -1;
}

// ---- proof of work ----
// SHA-256's block function by itself, unrolled: a stamp takes millions of them.
static const uint32_t K[64] = {
  0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
  0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
  0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
  0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
static const uint32_t IV[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};

static inline uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
#define RND(a, b, c, d, e, f, g, h, i) { \
  uint32_t t = h + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + (g ^ (e & (f ^ g))) + K[r + i] + w[i]; \
  d += t; h = t + (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) | (c & (a | b))); }
#define EXP(i) w[i] += (ror(w[(i + 1) & 15], 7) ^ ror(w[(i + 1) & 15], 18) ^ (w[(i + 1) & 15] >> 3)) + w[(i + 9) & 15] + \
  (ror(w[(i + 14) & 15], 17) ^ ror(w[(i + 14) & 15], 19) ^ (w[(i + 14) & 15] >> 10));

static void compress(uint32_t s[8], const uint8_t* p) {
  uint32_t w[16], a = s[0], b = s[1], c = s[2], d = s[3], e = s[4], f = s[5], g = s[6], h = s[7];
  for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
  for (int r = 0;;) {
    RND(a, b, c, d, e, f, g, h, 0)  RND(h, a, b, c, d, e, f, g, 1)  RND(g, h, a, b, c, d, e, f, 2)  RND(f, g, h, a, b, c, d, e, 3)
    RND(e, f, g, h, a, b, c, d, 4)  RND(d, e, f, g, h, a, b, c, 5)  RND(c, d, e, f, g, h, a, b, 6)  RND(b, c, d, e, f, g, h, a, 7)
    RND(a, b, c, d, e, f, g, h, 8)  RND(h, a, b, c, d, e, f, g, 9)  RND(g, h, a, b, c, d, e, f, 10) RND(f, g, h, a, b, c, d, e, 11)
    RND(e, f, g, h, a, b, c, d, 12) RND(d, e, f, g, h, a, b, c, 13) RND(c, d, e, f, g, h, a, b, 14) RND(b, c, d, e, f, g, h, a, 15)
    if ((r += 16) == 64) break;
    EXP(0) EXP(1) EXP(2) EXP(3) EXP(4) EXP(5) EXP(6) EXP(7) EXP(8) EXP(9) EXP(10) EXP(11) EXP(12) EXP(13) EXP(14) EXP(15)
  }
  s[0] += a; s[1] += b; s[2] += c; s[3] += d; s[4] += e; s[5] += f; s[6] += g; s[7] += h;
}

void Work::start(const uint8_t* material, size_t n, size_t stamp_len, uint64_t limit, const uint8_t seed[8]) {
  memcpy(mid_, IV, sizeof mid_);
  size_t full = n / 64 * 64;
  for (size_t o = 0; o < full; o += 64) compress(mid_, material + o);
  at_ = n - full; len_ = stamp_len; limit_ = limit; n_ = 0;
  memset(tail_, 0, sizeof tail_);
  memcpy(tail_, material + full, at_);
  size_t end = at_ + stamp_len;                      // 63 + 32 bytes at most: two blocks hold it
  memcpy(tail_ + at_, seed, stamp_len < 8 ? stamp_len : 8);
  tail_[end] = 0x80;
  blocks_ = end + 9 <= 64 ? 1 : 2;
  uint64_t bits = (uint64_t)(n + stamp_len) * 8;
  for (int i = 0; i < 8; i++) tail_[blocks_ * 64 - 1 - i] = (uint8_t)(bits >> (8 * i));
  active_ = true;
}

bool Work::run(uint32_t tries) {
  if (!active_) return false;
  uint8_t* count = tail_ + at_ + len_ - 4;           // the last 4 bytes count, the first 8 are random
  while (tries--) {
    n_++;
    count[0] = (uint8_t)(n_ >> 24); count[1] = (uint8_t)(n_ >> 16); count[2] = (uint8_t)(n_ >> 8); count[3] = (uint8_t)n_;
    uint32_t s[8]; memcpy(s, mid_, sizeof s);
    compress(s, tail_); if (blocks_ == 2) compress(s, tail_ + 64);
    if (((uint64_t)s[0] << 32 | s[1]) < limit_) { memcpy(stamp_, tail_ + at_, len_); active_ = false; return true; }
    if (n_ == 0xffffffffu) tail_[at_ + 7]++;         // all counted: go on beside the first try
  }
  return false;
}

bool work_ok(const uint8_t* material, size_t n, const uint8_t* stamp, size_t stamp_len, uint64_t limit) {
  Bytes p[2] = {{material, n}, {stamp, stamp_len}}; uint8_t h[32]; sha256(p, 2, h);
  uint64_t v = 0; for (int i = 0; i < 8; i++) v = v << 8 | h[i];
  return v < limit;
}

} // namespace lxmf
