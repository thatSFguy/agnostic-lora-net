// cell.h: a node's location as one map cell of about 1 km, in 4 bytes.
//
// The cell is an S2 cell of level 13, as made by https://github.com/thatSFguy/SixCell: the top
// 32 bits of the 64-bit cell id (the rest is zero). The set-up page and the controller turn a
// position into a cell; a node only stores and repeats it, so no geometry is needed here.
//   bits 31..29 face 0..5 | 28..3 quadrants, 2 bits per level | 2 marker, always 1 | 1..0 zero
// On the wire: 4 bytes, big-endian (SixCell's byte form). As text: 6 characters of Crockford
// base32 (SixCell's text form). 0 = no location.
#pragma once

#include <stdint.h>

namespace mesh {

constexpr uint8_t CELL_BYTES = 4;
constexpr uint8_t CELL_TEXT  = 6;

inline bool cell_ok(uint32_t c) { return (c & 7u) == 4u && (c >> 29) <= 5u; }

inline void cell_write(uint8_t* p, uint32_t c) {
    p[0] = (uint8_t)(c >> 24); p[1] = (uint8_t)(c >> 16); p[2] = (uint8_t)(c >> 8); p[3] = (uint8_t)c;
}
// Returns 0 for anything that is not a cell of the one level in use.
inline uint32_t cell_read(const uint8_t* p) {
    uint32_t c = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    return cell_ok(c) ? c : 0;
}

// "G22RD5", or "none" when there is no location.
inline const char* cell_text(uint32_t c, char out[CELL_TEXT + 1]) {
    static const char D[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    if (!cell_ok(c)) { out[0] = 'n'; out[1] = 'o'; out[2] = 'n'; out[3] = 'e'; out[4] = 0; return out; }
    for (uint8_t i = 0; i < CELL_TEXT; i++) out[i] = D[(c >> (27 - 5 * i)) & 31u];
    out[CELL_TEXT] = 0;
    return out;
}
// Returns 0 if `s` is not the text of a cell.
inline uint32_t cell_parse(const char* s) {
    static const char D[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    uint32_t c = 0;
    for (uint8_t i = 0; i < CELL_TEXT; i++) {
        char ch = s[i];
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        uint8_t v = 0;
        while (v < 32 && D[v] != ch) v++;
        if (v == 32) return 0;                    // also the end of a short string
        c |= (uint32_t)v << (27 - 5 * i);
    }
    return (s[CELL_TEXT] == 0 && cell_ok(c)) ? c : 0;
}

} // namespace mesh
