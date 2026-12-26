#include "DeckJpeg.h"

#include <stdlib.h>
#include <string.h>

static const int      SIDE_MAX   = 8192;
static const uint32_t PIXELS_MAX = 5000000;     // what the T-Deck decodes in a few seconds

static const uint8_t ZIGZAG[64] = {
   0, 1, 8,16, 9, 2, 3,10,17,24,32,25,18,11, 4, 5,12,19,26,33,40,48,41,34,27,20,13, 6, 7,14,21,28,
  35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };

void jpegFit(int w, int h, int max_w, int max_h, int& out_w, int& out_h) {
  out_w = w; out_h = h;
  if (out_w > max_w) { out_h = (int)((int64_t)h * max_w / w); out_w = max_w; }
  if (out_h > max_h) { out_w = (int)((int64_t)w * max_h / h); out_h = max_h; }
  if (out_w < 1) out_w = 1;
  if (out_h < 1) out_h = 1;
}

bool jpegSize(const uint8_t* data, size_t n, int& w, int& h) {
  DeckJpeg* j = new DeckJpeg();
  j->_d = data; j->_n = n;
  const bool ok = j->header(false);
  w = j->_w; h = j->_h;
  delete j;
  return ok;
}

void DeckJpeg::stop() { free(_sum); _sum = nullptr; }

bool DeckJpeg::start(const uint8_t* data, size_t n, int max_w, int max_h) {
  stop();
  _d = data; _n = n; _o = 0; _w = _h = _comps = _interval = _mcu = 0; _acc = 0; _have = _made_up = 0;
  _done = _bad = false;
  if (!header(true)) return false;
  jpegFit(_w, _h, max_w, max_h, _tw, _th);
  _sum = (uint32_t*)calloc((size_t)_tw * _th * 3, sizeof(uint32_t));
  if (!_sum) return false;
  _mcu_x = (_w + 8 * _hmax - 1) / (8 * _hmax);
  _mcus = _mcu_x * ((_h + 8 * _vmax - 1) / (8 * _vmax));
  _until = _interval;
  return true;
}

bool DeckJpeg::buildHuff(Huff& t, const uint8_t* counts, const uint8_t* vals, int n) {
  t.set = false;
  memset(t.fast_len, 0, sizeof t.fast_len);
  memcpy(t.val, vals, n);
  int32_t code = 0; int k = 0;
  for (int len = 1; len <= 16; len++) {
    t.len[len] = counts[len - 1]; t.from[len] = (uint16_t)k; t.first[len] = code;
    for (int i = 0; i < counts[len - 1]; i++, k++, code++) {
      if (code >= (1 << len)) return false;
      if (len <= 8) for (int f = 0; f < 1 << (8 - len); f++) {
        t.fast_len[(code << (8 - len)) + f] = (uint8_t)len; t.fast_val[(code << (8 - len)) + f] = vals[k];
      }
    }
    code <<= 1;
  }
  return t.set = true;
}

// Everything before the picture's data. With false only as far as the size.
bool DeckJpeg::header(bool to_the_picture) {
  if (_n < 4 || _d[0] != 0xFF || _d[1] != 0xD8) return false;
  memset(_q_set, 0, sizeof _q_set);
  for (int i = 0; i < 2; i++) _dc[i].set = _ac[i].set = false;
  _o = 2;
  for (;;) {
    while (_o < _n && _d[_o] != 0xFF) _o++;
    while (_o < _n && _d[_o] == 0xFF) _o++;
    if (_o + 3 > _n) return false;
    const uint8_t m = _d[_o++];
    if (m == 0x00 || m == 0x01 || (m >= 0xD0 && m <= 0xD8)) continue;
    if (m == 0xD9) return false;
    const size_t len = (size_t)_d[_o] << 8 | _d[_o + 1];
    if (len < 2 || len > _n - _o) return false;
    const uint8_t* p = _d + _o + 2; int n = (int)len - 2;
    _o += len;
    if (m == 0xDB) {
      while (n > 0) {
        const int wide = p[0] >> 4, id = p[0] & 15, need = 1 + 64 * (wide ? 2 : 1);
        if (wide > 1 || id > 3 || n < need) return false;
        for (int i = 0; i < 64; i++) _q[id][i] = wide ? (uint16_t)(p[1 + 2 * i] << 8 | p[2 + 2 * i]) : p[1 + i];
        _q_set[id] = true; p += need; n -= need;
      }
    } else if (m == 0xC4) {
      while (n > 0) {
        if (n < 17) return false;
        int count = 0; for (int i = 1; i <= 16; i++) count += p[i];
        if ((p[0] & 15) > 1 || p[0] >> 4 > 1 || count > 256 || n < 17 + count) return false;
        if (!buildHuff((p[0] >> 4 ? _ac : _dc)[p[0] & 15], p + 1, p + 17, count)) return false;
        p += 17 + count; n -= 17 + count;
      }
    } else if (m == 0xDD) {
      if (n < 2) return false;
      _interval = p[0] << 8 | p[1];
    } else if (m == 0xC0 || m == 0xC1) {
      if (_comps || n < 6 || p[0] != 8) return false;
      _h = p[1] << 8 | p[2]; _w = p[3] << 8 | p[4]; _comps = p[5];
      if (!_w || !_h || _w > SIDE_MAX || _h > SIDE_MAX || (uint32_t)_w * _h > PIXELS_MAX || (_comps != 1 && _comps != 3) || n < 6 + 3 * _comps) return false;
      _hmax = _vmax = 1;
      for (int i = 0; i < _comps; i++) {
        Comp& c = _c[i]; c.id = p[6 + 3 * i]; c.h = p[7 + 3 * i] >> 4; c.v = p[7 + 3 * i] & 15; c.q = p[8 + 3 * i];
        if (_comps == 1) c.h = c.v = 1;         // then it has no meaning
        if (c.h < 1 || c.h > 2 || c.v < 1 || c.v > 2 || c.q > 3) return false;
        if (c.h > _hmax) _hmax = c.h;
        if (c.v > _vmax) _vmax = c.v;
      }
      if (!to_the_picture) return true;
    } else if (m >= 0xC2 && m <= 0xCF && m != 0xC8 && m != 0xCC) return false;       // progressive and rarer kinds
    else if (m == 0xDA) {
      if (!_comps || n < 1 || p[0] != _comps || n < 1 + 2 * _comps + 3) return false;
      for (int i = 0; i < _comps; i++) {
        Comp& c = _c[i]; c.dc = p[2 + 2 * i] >> 4; c.ac = p[2 + 2 * i] & 15; c.pred = 0;
        if (p[1 + 2 * i] != c.id || c.dc > 1 || c.ac > 1 || !_dc[c.dc].set || !_ac[c.ac].set || !_q_set[c.q]) return false;
      }
      return true;
    }
  }
}

// ---- bits ----
void DeckJpeg::fill() {
  while (_have <= 24) {
    uint32_t b = 0;
    if (_o < _n && !(_d[_o] == 0xFF && (_o + 1 >= _n || _d[_o + 1] != 0))) { b = _d[_o]; _o += b == 0xFF ? 2 : 1; }
    else _made_up++;                            // the data has ended: zeros, for a while
    _acc |= b << (24 - _have); _have += 8;
  }
}
int DeckJpeg::bits(int n) {
  if (!n) return 0;
  if (_have < n) fill();
  const int v = (int)(_acc >> (32 - n));
  _acc <<= n; _have -= n;
  return v;
}
int DeckJpeg::symbol(const Huff& t) {
  if (_have < 16) fill();
  const uint8_t f = _acc >> 24;
  if (t.fast_len[f]) { bits(t.fast_len[f]); return t.fast_val[f]; }
  for (int len = 9; len <= 16; len++) {
    const int32_t at = (int32_t)(_acc >> (32 - len)) - t.first[len];
    if (at >= 0 && at < t.len[len]) { bits(len); return t.val[t.from[len] + at]; }
  }
  return -1;
}
static inline int extend(int v, int n) { return n && v < 1 << (n - 1) ? v - (1 << n) + 1 : v; }
static inline int clamp(int v, int m) { return v < -m ? -m : v > m ? m : v; }

// ---- one 8x8 block ----
#define F(x) ((int)((x) * 4096 + 0.5))
#define IDCT(s0, s1, s2, s3, s4, s5, s6, s7) \
  int t0, t1, t2, t3, p1, p2, p3, p4, p5, x0, x1, x2, x3; \
  p1 = ((s2) + (s6)) * F(0.5411961); t2 = p1 - (s6) * F(1.847759065); t3 = p1 + (s2) * F(0.765366865); \
  t0 = ((s0) + (s4)) * 4096; t1 = ((s0) - (s4)) * 4096; \
  x0 = t0 + t3; x3 = t0 - t3; x1 = t1 + t2; x2 = t1 - t2; \
  t0 = s7; t1 = s5; t2 = s3; t3 = s1; p3 = t0 + t2; p4 = t1 + t3; p1 = t0 + t3; p2 = t1 + t2; \
  p5 = (p3 + p4) * F(1.175875602); t0 *= F(0.298631336); t1 *= F(2.053119869); t2 *= F(3.072711026); t3 *= F(1.501321110); \
  p1 = p5 - p1 * F(0.899976223); p2 = p5 - p2 * F(2.562915447); p3 *= -F(1.961570560); p4 *= -F(0.390180644); \
  t3 += p1 + p4; t2 += p2 + p3; t1 += p2 + p4; t0 += p1 + p3;

static inline uint8_t byte(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

bool DeckJpeg::block(Comp& c, uint8_t out[64]) {
  int co[64] = { 0 }, v[64];
  const uint16_t* q = _q[c.q];
  int s = symbol(_dc[c.dc]);
  if (s < 0 || s > 11) return false;
  c.pred = clamp(c.pred + extend(bits(s), s), 32767);
  co[0] = clamp(c.pred * (int)q[0], 4096);      // real pictures stay far below; more could overflow
  bool flat = true;
  for (int k = 1; k < 64; k++) {
    s = symbol(_ac[c.ac]);
    if (s < 0) return false;
    const int size = s & 15;
    if (!size) { if (s != 0xF0) break; k += 15; continue; }
    if (size > 10) return false;
    k += s >> 4;
    if (k > 63) return false;
    co[ZIGZAG[k]] = clamp(extend(bits(size), size) * (int)q[k], 4096);
    flat = false;
  }
  if (_made_up > 8) return false;               // ran past the end
  if (flat) { memset(out, byte(((co[0] + 4) >> 3) + 128), 64); return true; }
  for (int i = 0; i < 8; i++) {
    const int* d = co + i;
    IDCT(d[0], d[8], d[16], d[24], d[32], d[40], d[48], d[56])
    x0 += 512; x1 += 512; x2 += 512; x3 += 512;
    v[i] = clamp((x0 + t3) >> 10, 8192);      v[i + 56] = clamp((x0 - t3) >> 10, 8192);
    v[i + 8] = clamp((x1 + t2) >> 10, 8192);  v[i + 48] = clamp((x1 - t2) >> 10, 8192);
    v[i + 16] = clamp((x2 + t1) >> 10, 8192); v[i + 40] = clamp((x2 - t1) >> 10, 8192);
    v[i + 24] = clamp((x3 + t0) >> 10, 8192); v[i + 32] = clamp((x3 - t0) >> 10, 8192);
  }
  for (int i = 0; i < 64; i += 8) {
    const int* d = v + i; uint8_t* o = out + i;
    IDCT(d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7])
    const int r = 65536 + (128 << 17);
    x0 += r; x1 += r; x2 += r; x3 += r;
    o[0] = byte((x0 + t3) >> 17); o[7] = byte((x0 - t3) >> 17); o[1] = byte((x1 + t2) >> 17); o[6] = byte((x1 - t2) >> 17);
    o[2] = byte((x2 + t1) >> 17); o[5] = byte((x2 - t1) >> 17); o[3] = byte((x3 + t0) >> 17); o[4] = byte((x3 - t0) >> 17);
  }
  return true;
}

bool DeckJpeg::restart() {
  _acc = 0; _have = 0; _made_up = 0;
  while (_o + 1 < _n && !(_d[_o] == 0xFF && _d[_o + 1] >= 0xD0 && _d[_o + 1] <= 0xD7)) _o++;
  if (_o + 1 >= _n) return false;
  _o += 2;
  for (int i = 0; i < _comps; i++) _c[i].pred = 0;
  _until = _interval;
  return true;
}

bool DeckJpeg::step(int blocks) {
  if (_done || !_sum) return true;
  uint8_t px[3][4][64];
  while (blocks > 0 && _mcu < _mcus) {
    if (_interval && _until-- == 0) { if (!restart()) { _bad = _done = true; return true; } _until--; }
    for (int i = 0; i < _comps; i++) for (int b = 0; b < _c[i].h * _c[i].v; b++, blocks--)
      if (!block(_c[i], px[i][b])) { _bad = _done = true; return true; }
    const int mw = 8 * _hmax, mh = 8 * _vmax, x0 = _mcu % _mcu_x * mw, y0 = _mcu / _mcu_x * mh;
    for (int i = 0; i < _comps; i++) {
      const Comp& c = _c[i]; const int sx = c.h == _hmax ? 0 : 1, sy = c.v == _vmax ? 0 : 1;
      for (int y = 0; y < mh && y0 + y < _h; y++) {
        uint32_t* row = _sum + (size_t)((y0 + y) * _th / _h) * _tw * 3 + i;
        const int cy = y >> sy;
        for (int x = 0; x < mw && x0 + x < _w; x++) {
          const int cx = x >> sx;
          row[(x0 + x) * _tw / _w * 3] += px[i][(cy >> 3) * c.h + (cx >> 3)][(cy & 7) * 8 + (cx & 7)];
        }
      }
    }
    _mcu++;
  }
  return _done = _mcu >= _mcus;
}

// How many of `from` pixels were averaged into pixel i of `to`.
static int share(int i, int from, int to) { return (int)(((int64_t)(i + 1) * from + to - 1) / to - ((int64_t)i * from + to - 1) / to); }

void DeckJpeg::pixels(uint16_t* out) const {
  for (int y = 0; y < _th; y++) {
    const int rows = share(y, _h, _th);
    for (int x = 0; x < _tw; x++) {
      const uint32_t* s = _sum + ((size_t)y * _tw + x) * 3; const uint32_t n = (uint32_t)rows * share(x, _w, _tw);
      const int Y = (int)((s[0] + n / 2) / n);
      int r = Y, g = Y, b = Y;
      if (_comps == 3) {
        const int u = (int)((s[1] + n / 2) / n) - 128, v = (int)((s[2] + n / 2) / n) - 128;
        r = byte(Y + (91881 * v + 32768) / 65536); g = byte(Y - (22554 * u + 46802 * v + 32768) / 65536); b = byte(Y + (116130 * u + 32768) / 65536);
      }
      *out++ = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
    }
  }
}
