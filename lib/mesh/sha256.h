// sha256.h — small portable SHA-256 (FIPS 180-4). No dependencies, no heap.
// Used by rns_edge to compute Reticulum packet hashes / link ids (RNS hashes with plain
// SHA-256; the firmware's only other hash is monocypher's blake2b).
#pragma once

#include <stdint.h>
#include <stddef.h>

namespace mesh {

class Sha256 {
public:
    Sha256() { reset(); }
    void reset();
    void update(const uint8_t* data, size_t len);
    void final(uint8_t out[32]);      // finalises; call reset() before reuse

private:
    uint32_t h_[8];
    uint8_t  buf_[64];
    uint32_t buflen_;
    uint64_t total_;                  // bytes hashed so far
    void block(const uint8_t* p);
};

// One-shot convenience.
void sha256(const uint8_t* data, size_t len, uint8_t out[32]);

} // namespace mesh
