#pragma once

// A small JPEG decoder for pictures that anyone may have sent: every read is checked, and it works
// a slice at a time so that the radio need not wait. The picture is averaged down to the size
// wanted while it is decoded, so a large one needs no more memory than a small one.
//
// It reads baseline JPEG (what phones and browsers make when they shrink a picture), colour or
// grey. Not progressive JPEG.

#include <stddef.h>
#include <stdint.h>

// Looks at the header only. False if it is not a JPEG this decoder can read.
bool jpegSize(const uint8_t* data, size_t n, int& w, int& h);
// The size a w x h picture gets inside max_w x max_h: never larger than it is.
void jpegFit(int w, int h, int max_w, int max_h, int& out_w, int& out_h);

class DeckJpeg {
public:
  ~DeckJpeg() { stop(); }
  // `data` has to stay until the end. False: not readable, or no memory.
  bool start(const uint8_t* data, size_t n, int max_w, int max_h);
  // Decodes about this many 8x8 blocks. True when there is nothing left to do.
  bool step(int blocks);
  bool ok() const { return _done && !_bad; }
  void stop();
  int  width() const { return _tw; }
  int  height() const { return _th; }
  void pixels(uint16_t* rgb565) const;          // width x height of them, after ok()

private:
  friend bool jpegSize(const uint8_t*, size_t, int&, int&);
  struct Huff { uint8_t len[17], val[256]; int32_t first[18]; uint16_t from[17]; uint8_t fast_len[256], fast_val[256]; bool set; };
  struct Comp { uint8_t id, h, v, q, dc, ac; int pred; };
  bool header(bool to_the_picture);
  bool buildHuff(Huff& t, const uint8_t* counts, const uint8_t* vals, int n);
  void fill();
  int  bits(int n);
  int  symbol(const Huff& t);
  bool block(Comp& c, uint8_t out[64]);
  bool restart();

  const uint8_t* _d = nullptr; size_t _n = 0, _o = 0;
  int  _w = 0, _h = 0, _tw = 0, _th = 0, _comps = 0, _hmax = 1, _vmax = 1;
  int  _mcu = 0, _mcus = 0, _mcu_x = 0, _interval = 0, _until = 0;
  uint32_t _acc = 0; int _have = 0, _made_up = 0;
  bool _done = false, _bad = false;
  Comp _c[3];
  uint16_t _q[4][64]; bool _q_set[4];
  Huff _dc[2], _ac[2];
  uint32_t* _sum = nullptr;                     // Y, Cb, Cr of every pixel wanted
};
