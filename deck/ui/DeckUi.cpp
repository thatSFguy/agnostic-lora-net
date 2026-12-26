#include "DeckUi.h"
#include "KissText.h"
#include "DeckEmoji.h"
#include <ctype.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSansBold9pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>

#define G (_hal.gfx())

// strncpy that always ends the string, and never inside a UTF-8 character
static void copyText(char* dest, const char* src, size_t size) {
  size_t n = strlen(src);
  if (n >= size) { n = size - 1; while (n > 0 && ((uint8_t)src[n] & 0xC0) == 0x80) n--; }
  memmove(dest, src, n);
  dest[n] = 0;
}

// ---------------------------------------------------------------- look
//
// The phone app's dark theme (Material 3, OLED black), as RGB565.

#define C_PRIMARY       0x5D9F   // #5EB0FF
#define C_ON_PRIMARY    0x0882   // #0F1115
#define C_OUT_BUBBLE    0x19CB   // primaryContainer #1A3A5C
#define C_BG            0x0000   // #000000
#define C_SURFACE       0x0841   // #0A0A0C
#define C_IN_BUBBLE     0x10A3   // surfaceVariant #15161B
#define C_SEC_CONT      0x2187   // secondaryContainer #26313F
#define C_TEXT          0xE75D   // #E6E8EE
#define C_MUTED         0xA577   // #A6ADBC
#define C_OUTLINE       0x6B90   // #6B7283
#define C_OUTLINE_VAR   0x29A7   // #2E343F
#define C_ERROR         0xFB8E   // #F87171

#define BAR_H       30           // app bar
#define NAV_H       30           // bottom navigation (Chats | People | Settings)
#define COMPOSE_H   32
#define ROW_H       36           // chat list / settings rows
#define HDR_H       16           // settings group header
#define LINE_H      17           // FreeSans 9pt line pitch
#define PAD_X       8
#define PAD_Y       5
#define REPLY_H     20           // "Replying to ..." above the composer
#define META_H      11           // time + status line
#define MSG_GAP     4
#define SEP_H       20           // day separator pill
#define BUBBLE_MAX  224          // widest bubble text
#define PIC_W       208          // a picture in a chat
#define PIC_H       130
#define REACT_H     18
#define EMO_COLS    10           // the emoji grid
#define EMO_W       32
#define EMO_H       28
#define EMO_TOP     70           // the grid; the quick row is above it
#define EMO_ROWS    6
#define RX_H        13           // "Receiving ..." below the app bar

#define FONT        (&FreeSans9pt7b)
#define FONT_BOLD   (&FreeSansBold9pt7b)
#define FONT_TITLE  (&FreeSansBold12pt7b)
#define FONT_SMALL  ((const GFXfont*)NULL)   // built-in 6x8

static const unsigned long TIMEOUTS[] = { 30000UL, 60000UL, 120000UL, 300000UL, 600000UL, 0 };
static const char* TIMEOUT_NAMES[] = { "30 seconds", "1 minute", "2 minutes", "5 minutes", "10 minutes", "Never" };
#define NUM_TIMEOUTS 6

static uint16_t rgb565(uint32_t rgb) {
  return ((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x001F);
}

// The app's avatar colour (shared/.../util/AvatarColors.kt): the first six hex
// digits found in the seed are the RGB value (zero padded); with none, Java's
// String.hashCode(). Text is black on light colours.
static uint32_t avatarRgb(const char* seed) {
  uint32_t v = 0;
  int n = 0;
  for (const char* p = seed; *p && n < 6; p++) {
    char c = tolower(*p);
    if (c >= '0' && c <= '9') { v = (v << 4) | (c - '0'); n++; }
    else if (c >= 'a' && c <= 'f') { v = (v << 4) | (c - 'a' + 10); n++; }
  }
  if (n == 0) {
    int32_t h = 0;
    for (const char* p = seed; *p; p++) h = 31 * h + (uint8_t)*p;
    return (uint32_t)h & 0xFFFFFF;
  }
  return v << (4 * (6 - n));
}

static bool isLight(uint32_t rgb) {
  float l = (0.299f * ((rgb >> 16) & 0xFF) + 0.587f * ((rgb >> 8) & 0xFF) + 0.114f * (rgb & 0xFF)) / 255.0f;
  return l > 0.5f;
}

// ---------------------------------------------------------------- text helpers

// ---------------------------------------------------------------- emoji
//
// Text is drawn from ASCII strings made by toAscii(). Emoji the T-Deck has
// pictures for (the app's reaction list, DeckEmoji.h) become a 3-byte marker
// there: EMOJI_MARK, then the KISS_EMOJI index as two bytes of 6 bits, each
// with the top bit set (so never a space, newline or NUL). textWidth(),
// wrapText() and drawText() treat a marker as one picture.

#define EMOJI_MARK  0x01
#define EMOJI_ADV   (DECK_EMOJI_PX + 2)   // its width in a line of text

static inline bool isEmojiMark(const char* s) {
  return (uint8_t)s[0] == EMOJI_MARK && ((uint8_t)s[1] & 0xC0) == 0x80 && ((uint8_t)s[2] & 0xC0) == 0x80;
}
static inline int emojiAt(const char* s) { return (((uint8_t)s[1] & 0x3F) << 6) | ((uint8_t)s[2] & 0x3F); }

// The longest emoji from the list at src (UTF-8), ignoring U+FE0F; a skin
// tone after it is swallowed (drawn in the default tone). Returns the bytes
// it covers, 0 if none.
static int matchEmoji(const char* src, int* idx) {
  static const uint8_t VS16[] = { 0xEF, 0xB8, 0x8F };
  int best = -1, best_len = 0;
  for (int i = 0; i < KISS_EMOJI_COUNT; i++) {
    const uint8_t* e = (const uint8_t*)KISS_EMOJI[i].utf8;
    const uint8_t* p = (const uint8_t*)src;
    bool ok = true;
    while (*e) {
      if (e[0] == VS16[0] && e[1] == VS16[1] && e[2] == VS16[2]) { e += 3; continue; }
      if (p[0] == VS16[0] && p[1] == VS16[1] && p[2] == VS16[2]) { p += 3; continue; }
      if (*p != *e) { ok = false; break; }
      p++; e++;
    }
    if (ok && p - (const uint8_t*)src > best_len) { best = i; best_len = p - (const uint8_t*)src; }
  }
  if (best < 0) return 0;
  const uint8_t* p = (const uint8_t*)src + best_len;
  for (;;) {
    if (p[0] == 0xEF && p[1] == 0xB8 && p[2] == 0x8F) p += 3;
    else if (p[0] == 0xF0 && p[1] == 0x9F && p[2] == 0x8F && p[3] >= 0xBB && p[3] <= 0xBF) p += 4;   // U+1F3FB..1F3FF
    else break;
  }
  *idx = best;
  return p - (const uint8_t*)src;
}

static_assert(sizeof(DECK_EMOJI_IMAGE) == sizeof(KISS_EMOJI) / sizeof(KISS_EMOJI[0]), "a picture for each");

// The emoji to choose from: every picture once.
static int gridEmoji(int k) {
  static uint8_t at[DECK_EMOJI_IMAGES];
  static bool made = false;
  if (!made) {
    for (int i = KISS_EMOJI_COUNT - 1; i >= 0; i--) at[DECK_EMOJI_IMAGE[i]] = i;   // images are numbered as they first appear
    made = true;
  }
  return at[k];
}

static void drawEmoji(GFXcanvas16* g, int x, int y, int idx) {
  if (idx < 0 || idx >= KISS_EMOJI_COUNT) return;
  const uint16_t* rgb = DECK_EMOJI_RGB[DECK_EMOJI_IMAGE[idx]];
  const uint8_t* alpha = DECK_EMOJI_ALPHA[DECK_EMOJI_IMAGE[idx]];
  uint16_t* buf = g->getBuffer();
  int W = g->width(), H = g->height();
  for (int yy = 0; yy < DECK_EMOJI_PX; yy++) {
    int py = y + yy;
    if (py < 0 || py >= H) continue;
    for (int xx = 0; xx < DECK_EMOJI_PX; xx++) {
      int px = x + xx;
      uint8_t a = alpha[yy * DECK_EMOJI_PX + xx];
      if (a == 0 || px < 0 || px >= W) continue;
      uint16_t sc = rgb[yy * DECK_EMOJI_PX + xx];
      uint16_t& d = buf[py * W + px];
      if (a >= 250) { d = sc; continue; }
      // blend each 565 channel
      uint32_t r = (((sc >> 11) & 31) * a + ((d >> 11) & 31) * (255 - a)) / 255;
      uint32_t gg = (((sc >> 5) & 63) * a + ((d >> 5) & 63) * (255 - a)) / 255;
      uint32_t b = ((sc & 31) * a + (d & 31) * (255 - a)) / 255;
      d = (r << 11) | (gg << 5) | b;
    }
  }
}

static int textWidth(const GFXfont* f, const char* s) {
  int w = 0;
  for (; *s; s++) {
    if (isEmojiMark(s)) { w += EMOJI_ADV; s += 2; continue; }
    if (f == NULL) { w += 6; continue; }
    uint8_t c = *s;
    if (c < f->first || c > f->last) continue;
    w += f->glyph[c - f->first].xAdvance;
  }
  return w;
}

static int charWidth(const GFXfont* f, char ch) {
  if (ch == EMOJI_MARK) return EMOJI_ADV;   // the marker's other two bytes: width 0
  if ((uint8_t)ch >= 0x80) return 0;
  char s[2] = { ch, 0 };
  return textWidth(f, s);
}

// UTF-8 to the fonts' printable ASCII; a few common characters get a stand-in.
static void toAscii(char* dest, const char* src, size_t size) {
  size_t j = 0;
  for (size_t i = 0; src[i] && j + 4 < size; i++) {
    uint8_t c = src[i];
    if ((c >= 0x20 && c < 0x7F) || c == '\n') { dest[j++] = c; continue; }
    if (c < 0x80) continue;
    int eidx, elen = matchEmoji(src + i, &eidx);
    if (elen > 0) {   // a picture
      if (j + 3 < size) {
        dest[j++] = EMOJI_MARK;
        dest[j++] = 0x80 | (eidx >> 6);
        dest[j++] = 0x80 | (eidx & 0x3F);
      }
      i += elen - 1;
      continue;
    }
    uint32_t cp = 0;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    cp = c & (0x3F >> extra);
    for (int k = 0; k < extra && (src[i + 1] & 0xC0) == 0x80; k++) cp = (cp << 6) | (src[++i] & 0x3F);
    const char* sub = "?";
    char plain[2] = { 0, 0 };
    if (cp >= 0xC0 && cp <= 0xFF) {   // accented letters: the letter without its accent
      plain[0] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty"[cp - 0xC0];
      sub = plain;
    }
    if (cp == 0x2018 || cp == 0x2019) sub = "'";
    else if (cp == 0x201C || cp == 0x201D) sub = "\"";
    else if (cp == 0x2013 || cp == 0x2014) sub = "-";
    else if (cp == 0x2026) sub = "...";
    else if (cp == 0xA0) sub = " ";
    else if (cp >= 0xFE00 && cp <= 0xFE0F) sub = "";   // emoji variation selectors
    else if (cp == 0x200D) sub = "";
    for (const char* s = sub; *s && j + 1 < size; s++) dest[j++] = *s;
  }
  dest[j] = 0;
}

// Word wrap to max_w pixels; returns the number of lines.
static int wrapText(const GFXfont* f, const char* text, int max_w, char lines[][64], int max_lines) {
  int n = 0;
  int i = 0;
  while (text[i] && n < max_lines) {
    int start = i, w = 0, last_space = -1, j = i;
    while (text[j] && text[j] != '\n') {
      int cw = charWidth(f, text[j]);
      if (w + cw > max_w || j - start >= 63) break;
      if (text[j] == ' ') last_space = j;
      w += cw;
      j++;
    }
    while (j > start + 1 && ((uint8_t)text[j] & 0xC0) == 0x80 && text[j - 1] != ' ') j--;   // not inside an emoji
    if (j > start && text[j - 1] == EMOJI_MARK && text[j]) j--;
    int end, next;
    if (text[j] == 0) { end = j; next = j; }
    else if (text[j] == '\n') { end = j; next = j + 1; }
    else if (last_space > start) { end = last_space; next = last_space + 1; }
    else { end = j > start ? j : start + 1; next = end; }
    int len = end - start;
    if (len > 63) len = 63;
    memcpy(lines[n], text + start, len);
    lines[n][len] = 0;
    n++;
    i = next;
    while (text[i] == ' ') i++;
    if (text[i] && n == max_lines && len > 3) strcpy(lines[n - 1] + len - 3, "...");
  }
  return n;
}

// Copies s cut to max_w pixels with "..." if it doesn't fit.
static void ellipsize(const GFXfont* f, const char* s, int max_w, char* out, size_t size) {
  copyText(out, s, size);
  if (textWidth(f, out) <= max_w) return;
  int len = strlen(out);
  while (len > 0) {
    out[--len] = 0;
    if (len >= 1 && out[len - 1] == EMOJI_MARK) out[--len] = 0;   // don't leave half an emoji
    else if (len >= 2 && out[len - 2] == EMOJI_MARK) { len -= 2; out[len] = 0; }
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%s...", out);
    if (textWidth(f, tmp) <= max_w) {
      copyText(out, tmp, size);
      return;
    }
  }
}

static void drawText(GFXcanvas16* g, const GFXfont* f, int x, int y, uint16_t color, const char* s) {
  // y is the top of the line for every font (custom fonts draw at the baseline)
  g->setFont(f);
  g->setTextSize(1);
  g->setTextColor(color);
  int cx = x;
  char run[128];
  while (*s) {
    if (isEmojiMark(s)) {   // centred on the line: 16 px on FreeSans' 17, around the 6x8 font
      drawEmoji(g, cx + 1, f ? y : y - 4, emojiAt(s));
      cx += EMOJI_ADV;
      s += 3;
      continue;
    }
    int n = 0;
    while (s[n] && !isEmojiMark(s + n) && n < (int)sizeof(run) - 1) n++;
    memcpy(run, s, n);
    run[n] = 0;
    g->setCursor(cx, f ? y + 13 : y);
    g->print(run);
    cx = g->getCursorX();
    s += n;
  }
}

static void drawTextRight(GFXcanvas16* g, const GFXfont* f, int right_x, int y, uint16_t color, const char* s) {
  drawText(g, f, right_x - textWidth(f, s), y, color, s);
}

// A message as drawn, and its lines; too large for the stack.
#define MAX_LINES 120
static char g_body[MSGR_TEXT + 64], g_lines[MAX_LINES][64];
static int linesOf(const char* body) { return *body ? wrapText(FONT, body, BUBBLE_MAX, g_lines, MAX_LINES) : 0; }

// The letter in an avatar circle, as the app's AvatarGlyph: the first letter
// or digit, upper-cased, skipping emoji and symbols in front of it; "?" when
// there is none (the app would show an emoji, which this font can't draw).
static void avatarGlyph(const char* name, char* out) {
  for (const char* p = name; *p; p++) {
    if (isalnum((uint8_t)*p)) { out[0] = toupper((uint8_t)*p); out[1] = 0; return; }
  }
  strcpy(out, "?");
}

// Darken everything drawn so far to 40%, behind a popup or dialog.
static void dimScreen(GFXcanvas16* g) {
  uint16_t* buf = g->getBuffer();
  for (int i = 0, n = g->width() * g->height(); i < n; i++) {
    uint16_t c = buf[i];
    uint16_t r = ((c >> 11) & 31) * 2 / 5, g = ((c >> 5) & 63) * 2 / 5, b = (c & 31) * 2 / 5;
    buf[i] = (r << 11) | (g << 5) | b;
  }
}

static void drawTick(GFXcanvas16* g, int x, int y, uint16_t c) {   // 7x6 check mark
  g->drawLine(x, y + 3, x + 2, y + 5, c);
  g->drawLine(x + 2, y + 5, x + 6, y + 0, c);
}

static void shortAddr(const uint8_t* addr, char* out, int bytes) {   // out: 2 * bytes + 1
  for (int i = 0; i < bytes; i++) sprintf(out + i * 2, "%02x", addr[i]);
}

// A name as the fonts can draw it; the start of the address if there is none.
static void shownName(const Person& p, char* out, size_t size) {
  toAscii(out, p.name, size);
  for (char* c = out; *c; c++) if (*c == '\n') *c = ' ';
  if (out[0] == 0) shortAddr(p.addr, out, 4);
}

// "-63 dBm  2 mesh hops  1 hop", as the phone app has it; as much of it as is known.
static void signalText(const Signal& s, char* out, size_t size) {
  char a[16] = "", b[20] = "", c[16] = "";
  if (s.ok) snprintf(a, sizeof(a), "%d dBm", (int)lroundf(s.rssi));
  if (s.mesh_hops) snprintf(b, sizeof(b), "%u mesh hop%s", s.mesh_hops, s.mesh_hops == 1 ? "" : "s");
  if (s.hops) snprintf(c, sizeof(c), "%u hop%s", s.hops, s.hops == 1 ? "" : "s");
  snprintf(out, size, "%s%s%s%s%s", a, *a && (*b || *c) ? "  " : "", b, *b && *c ? "  " : "", c);
}

static void agoText(uint32_t heard_ms, char* out, size_t size) {
  const uint32_t s = (millis() - heard_ms) / 1000;
  if (s < 60) snprintf(out, size, "just now");
  else if (s < 3600) snprintf(out, size, "%u min ago", (unsigned)(s / 60));
  else snprintf(out, size, "%u h ago", (unsigned)(s / 3600));
}

// ---------------------------------------------------------------- setup

DeckUi::~DeckUi() {
  picStop();
  for (DPic& p : _pics) free(p.px);
  if (_msgs) for (int i = 0; i < DECK_MAX_MSGS; i++) free(_msgs[i].pic_ram);
  free(_msgs); free(_people);
}

void DeckUi::begin() {
  _msgs = (DMsg*)calloc(DECK_MAX_MSGS, sizeof(DMsg));
  _people = (Person*)calloc(DECK_MAX_PEOPLE, sizeof(Person));
  memset(_ppl_addr, 0, sizeof(_ppl_addr));
  _compose[0] = _alert[0] = _reply_prefix[0] = _reply_label[0] = 0;
  loadUiPrefs();
  _net.begin(this);
  rebuildChats();
  if (_ui.keep_msgs) loadMessages();
  for (int i = 0; i < DECK_PICS; i++) {        // pictures whose message was not saved any more
    bool used = false;
    for (int k = 0; k < DECK_MAX_MSGS; k++) used |= _msgs[k].id && _msgs[k].pic == i + 1;
    char name[8]; snprintf(name, sizeof(name), "pic%d", i);
    if (!used) _hal.remove(name);
  }
  wake();
  if (_net.name()[0] == 0) {   // first start
    _setup = true;
    _screen = DScreen::NAME;
  }
  static const DeckNote hello[] = { { 1047, 70 }, { 1568, 110 } };
  if (!_ui.quiet) _hal.play(hello, 2);
}

void DeckUi::loadUiPrefs() {
  DeckPrefs p;   // defaults for fields an older, shorter file doesn't have
  if (_hal.load("ui", (uint8_t*)&p, sizeof(p)) == 0) return;
  if (p.tz_halfhours >= -24 && p.tz_halfhours <= 28) _ui.tz_halfhours = p.tz_halfhours;
  if (p.timeout_idx < NUM_TIMEOUTS) _ui.timeout_idx = p.timeout_idx;
  _ui.keep_msgs = p.keep_msgs ? 1 : 0;
  _ui.quiet = p.quiet ? 1 : 0;
  memcpy(_ui.recent, p.recent, sizeof(_ui.recent));
}

void DeckUi::saveUiPrefs() { _hal.save("ui", (const uint8_t*)&_ui, sizeof(_ui)); }

unsigned long DeckUi::timeoutMillis() const { return TIMEOUTS[_ui.timeout_idx]; }

// ---------------------------------------------------------------- saved messages
//
// With "Keep messages" on, the messages are written to the file "msgs" at most every 15 s after a
// change (a power cut loses at most that much) and read back at the start. Each is stored with the
// address of its chat, not a list position. Stored as plain text in flash.

#define STORE_MAGIC_1   0x314D4C41UL   // "ALM1": without what is in StoredMore
#define STORE_MAGIC_2   0x324D4C41UL   // "ALM2": StoredMore up to `id_rest`
#define STORE_MAGIC     0x334D4C41UL   // "ALM3"
#define STORE_DELAY_MS  15000

struct __attribute__((packed)) StoredMsg {   // then StoredMore, then the text
  uint8_t  addr[MSGR_ADDR];
  uint8_t  status;
  uint32_t ts;
  uint16_t text_len;
};
struct __attribute__((packed)) StoredMore {
  uint32_t written;
  uint8_t  mid[8];
  int16_t  rssi, snr10;
  uint8_t  flags;                              // 1 signal known, 2 over a link, 4 sender not verified
  uint8_t  mesh_hops, hops, attempt;
  uint8_t  pic;
  uint32_t pic_len;
  uint16_t pic_w, pic_h;
  char     reaction[24];
  uint8_t  id_rest[MSGR_ID - 8];               // of which mid is the start
  char     mine[24];
  uint8_t  mine_status;
};
#define STORE_MAX  (4 + DECK_MAX_MSGS * (sizeof(StoredMsg) + sizeof(StoredMore) + MSGR_TEXT))

void DeckUi::messagesChanged() {
  if (!_ui.keep_msgs) return;
  if (!_store_dirty) _store_due = millis() + STORE_DELAY_MS;
  _store_dirty = true;
}

void DeckUi::saveMessages() {
  _store_dirty = false;
  if (!_ui.keep_msgs) return;
  uint8_t* buf = (uint8_t*)malloc(STORE_MAX);
  if (!buf) return;
  const uint32_t magic = STORE_MAGIC;
  memcpy(buf, &magic, 4);
  size_t n = 4;
  for (int k = DECK_MAX_MSGS; k >= 1; k--) {   // oldest first
    DMsg& m = _msgs[(_msg_head - k + DECK_MAX_MSGS) % DECK_MAX_MSGS];
    if (!m.id || m.chat < 0) continue;
    if (m.pic_ram && !storePicture(m)) dropPicture(m);        // keeping messages was just turned on
    StoredMsg h;
    memcpy(h.addr, _chats[m.chat].addr, MSGR_ADDR);
    h.status = m.status;
    h.ts = m.ts;
    h.text_len = strlen(m.text);
    memcpy(buf + n, &h, sizeof(h)); n += sizeof(h);
    StoredMore e;
    memset(&e, 0, sizeof(e));
    e.written = m.written; memcpy(e.mid, m.mid, sizeof(e.mid));
    if (m.sig.ok) { e.rssi = (int16_t)lroundf(m.sig.rssi); e.snr10 = (int16_t)lroundf(m.sig.snr * 10); }
    e.flags = (m.sig.ok ? 1 : 0) | (m.link ? 2 : 0) | (m.unverified ? 4 : 0);
    e.mesh_hops = m.sig.mesh_hops; e.hops = m.sig.hops; e.attempt = m.attempt;
    e.pic = m.pic; e.pic_len = m.pic_len; e.pic_w = m.pic_w; e.pic_h = m.pic_h;
    memcpy(e.reaction, m.reaction, sizeof(e.reaction));
    memcpy(e.id_rest, m.mid + 8, sizeof(e.id_rest));
    memcpy(e.mine, m.mine, sizeof(e.mine)); e.mine_status = m.mine_status;
    memcpy(buf + n, &e, sizeof(e)); n += sizeof(e);
    memcpy(buf + n, m.text, h.text_len); n += h.text_len;
  }
  if (!_hal.save("msgs", buf, n)) showAlert("Couldn't save the messages", 3000);
  free(buf);
}

void DeckUi::loadMessages() {
  uint8_t* buf = (uint8_t*)malloc(STORE_MAX);
  if (!buf) return;
  size_t len = _hal.load("msgs", buf, STORE_MAX), n = 4;
  uint32_t magic = 0;
  if (len >= 4) memcpy(&magic, buf, 4);
  const size_t more = magic == STORE_MAGIC ? sizeof(StoredMore) : magic == STORE_MAGIC_2 ? offsetof(StoredMore, id_rest) : 0;
  while ((magic == STORE_MAGIC || magic == STORE_MAGIC_2 || magic == STORE_MAGIC_1) && n + sizeof(StoredMsg) + more <= len) {
    StoredMsg h;
    memcpy(&h, buf + n, sizeof(h)); n += sizeof(h);
    StoredMore e;
    memset(&e, 0, sizeof(e));
    memcpy(&e, buf + n, more); n += more;
    if (h.text_len > MSGR_TEXT || n + h.text_len > len) break;
    static char text[MSGR_TEXT + 1];
    memcpy(text, buf + n, h.text_len); n += h.text_len;
    text[h.text_len] = 0;
    const int chat = findChat(h.addr);
    if (chat < 0 || h.status > MSG_OUT_FAILED) continue;
    // one that was still being sent when we stopped did not get through, as far as we know
    DMsg* m = addMsg(chat, h.status == MSG_OUT_PENDING ? (uint8_t)MSG_OUT_FAILED : h.status, text);
    m->ts = h.ts;
    m->written = e.written; memcpy(m->mid, e.mid, sizeof(e.mid)); memcpy(m->mid + 8, e.id_rest, sizeof(e.id_rest));
    m->sig = { (float)e.rssi, e.snr10 / 10.0f, (e.flags & 1) != 0, e.mesh_hops, e.hops };
    m->link = e.flags & 2; m->unverified = e.flags & 4; m->attempt = e.attempt;
    copyText(m->reaction, e.reaction, strnlen(e.reaction, sizeof(e.reaction) - 1) + 1);
    copyText(m->mine, e.mine, strnlen(e.mine, sizeof(e.mine) - 1) + 1);
    m->mine_status = e.mine_status == MSG_OUT_DELIVERED ? MSG_OUT_DELIVERED : MSG_OUT_FAILED;
    if (e.pic && e.pic <= DECK_PICS && e.pic_w && e.pic_h && e.pic_len < DECK_PIC_BYTES) { m->pic = e.pic; m->pic_len = e.pic_len; m->pic_w = e.pic_w; m->pic_h = e.pic_h; }
    _chats[chat].last = ++_seq;
  }
  free(buf);
  _store_dirty = false;
}

void DeckUi::clearMessages() {
  for (int i = 0; i < DECK_MAX_MSGS; i++) dropPicture(_msgs[i]);
  memset(_msgs, 0, DECK_MAX_MSGS * sizeof(DMsg));
  _msg_head = 0;
  _sel_msg = -1;
  for (int i = 0; i < _num_chats; i++) { _chats[i].unread = 0; _chats[i].last = 0; }
  _hal.save("msgs", NULL, 0);
  _store_dirty = false;
  showAlert("All messages cleared", 2000);
}

// ---------------------------------------------------------------- chats + messages

// Chats are the messenger's contacts; unread counts and messages move along.
void DeckUi::rebuildChats() {
  static DChat old[DECK_MAX_CHATS];
  const int old_n = _num_chats;
  memcpy(old, _chats, sizeof(old));
  _num_chats = 0;
  Person p;
  for (int i = 0; i < _net.contactCount() && _num_chats < DECK_MAX_CHATS; i++) {
    if (!_net.contact(i, p)) continue;
    DChat& c = _chats[_num_chats++];
    memset(&c, 0, sizeof(c));
    memcpy(c.addr, p.addr, MSGR_ADDR);
    shownName(p, c.name, sizeof(c.name));
  }
  int remap[DECK_MAX_CHATS];
  for (int i = 0; i < old_n; i++) {
    remap[i] = findChat(old[i].addr);
    if (remap[i] >= 0) { _chats[remap[i]].unread = old[i].unread; _chats[remap[i]].last = old[i].last; }
  }
  for (int i = 0; i < DECK_MAX_MSGS; i++) {
    DMsg& m = _msgs[i];
    if (!m.id || m.chat < 0) continue;
    m.chat = m.chat < old_n ? remap[m.chat] : -1;
    if (m.chat < 0) { dropPicture(m); m.id = 0; }
  }
  if (_chat >= 0) _chat = _chat < old_n ? remap[_chat] : -1;
  _dirty = true;
}

// The people heard, latest first. The highlight stays on the person, not on the row.
void DeckUi::rebuildPeople() {
  _num_people = 0;
  const unsigned long now = millis();
  Person p;
  for (int i = 0; i < _net.heardCount(); i++) {
    if (!_net.heard(i, p) || memcmp(p.addr, _net.address(), MSGR_ADDR) == 0) continue;
    int at = _num_people;
    while (at > 0 && (uint32_t)(now - _people[at - 1].heard_ms) > (uint32_t)(now - p.heard_ms)) at--;
    if (at >= DECK_MAX_PEOPLE) continue;
    const int end = _num_people < DECK_MAX_PEOPLE ? _num_people++ : DECK_MAX_PEOPLE - 1;
    memmove(&_people[at + 1], &_people[at], (end - at) * sizeof(Person));
    _people[at] = p;
  }
  for (int i = 0; i < _num_people; i++) if (memcmp(_people[i].addr, _ppl_addr, MSGR_ADDR) == 0) _ppl_sel = i;
}

int DeckUi::findChat(const uint8_t* addr) const {
  for (int i = 0; i < _num_chats; i++) if (memcmp(_chats[i].addr, addr, MSGR_ADDR) == 0) return i;
  return -1;
}

DMsg* DeckUi::addMsg(int chat, uint8_t status, const char* text) {
  DMsg* m = &_msgs[_msg_head];
  _msg_head = (_msg_head + 1) % DECK_MAX_MSGS;
  if (_sel_msg == m - _msgs) _sel_msg = -1;   // overwriting the highlighted one
  dropPicture(*m);
  memset(m, 0, offsetof(DMsg, text));
  m->id = _next_msg_id++;
  if (_next_msg_id == 0) _next_msg_id = 1;
  m->chat = chat;
  m->status = status;
  m->attempt = 0;
  m->ticket = 0;
  m->ts = _net.now();
  copyText(m->text, text, sizeof(m->text));
  _dirty = true;
  messagesChanged();
  return m;
}

DMsg* DeckUi::msgById(uint16_t id) {
  for (int i = 0; i < DECK_MAX_MSGS; i++) if (id && _msgs[i].id == id) return &_msgs[i];
  return NULL;
}
DMsg* DeckUi::msgByMid(const uint8_t* mid, int chat) {
  static const uint8_t none[8] = { 0 };
  for (int i = 0; i < DECK_MAX_MSGS; i++) {
    DMsg& m = _msgs[i];
    if (m.id && m.chat == chat && memcmp(m.mid, none, 8) && !memcmp(m.mid, mid, 8)) return &m;
  }
  return NULL;
}

void DeckUi::addNote(DMsg& m, const char* note) {
  const size_t n = strlen(m.text);
  if (n + strlen(note) + 2 > sizeof(m.text)) return;
  snprintf(m.text + n, sizeof(m.text) - n, "%s%s", n ? "\n" : "", note);
}

// ---------------------------------------------------------------- pictures
//
// Kept as they came, in one file each, or in memory while "Keep messages" is off. They are drawn a
// slice per loop(), and the last few drawn stay in memory.

bool DeckUi::storePicture(DMsg& m) {
  char name[8]; snprintf(name, sizeof(name), "pic%d", m.pic - 1);
  if (!_hal.save(name, m.pic_ram, m.pic_len)) return false;
  free(m.pic_ram); m.pic_ram = NULL;
  return true;
}

void DeckUi::dropPicture(DMsg& m) {
  if (!m.pic) return;
  if (m.pic_ram) { free(m.pic_ram); m.pic_ram = NULL; }
  else { char name[8]; snprintf(name, sizeof(name), "pic%d", m.pic - 1); _hal.remove(name); }
  if (_jpeg && _job.msg == m.id) picStop();
  for (DPic& p : _pics) if (p.used && p.msg == m.id) { free(p.px); p = DPic(); }
  m.pic = 0;
}

bool DeckUi::keepPicture(DMsg& m, const uint8_t* data, size_t len) {
  int w, h;
  if (!jpegSize(data, len, w, h) || len >= DECK_PIC_BYTES) return false;
  for (;;) {
    bool taken[DECK_PICS] = { false };
    size_t sum = len;
    DMsg* oldest = NULL;
    for (int k = DECK_MAX_MSGS; k >= 1; k--) {
      DMsg& o = _msgs[(_msg_head - k + DECK_MAX_MSGS) % DECK_MAX_MSGS];
      if (!o.id || !o.pic) continue;
      if (!oldest) oldest = &o;
      taken[o.pic - 1] = true; sum += o.pic_len;
    }
    int free_one = 0;
    while (free_one < DECK_PICS && taken[free_one]) free_one++;
    if (free_one < DECK_PICS && sum <= DECK_PIC_BYTES) { m.pic = free_one + 1; break; }
    if (!oldest) return false;
    dropPicture(*oldest);
    addNote(*oldest, "[this picture made room for newer ones]");
  }
  m.pic_len = len; m.pic_w = w; m.pic_h = h;
  m.pic_ram = (uint8_t*)malloc(len);
  if (m.pic_ram) memcpy(m.pic_ram, data, len);
  if (m.pic_ram && (!_ui.keep_msgs || storePicture(m))) return true;
  if (m.pic_ram) dropPicture(m);
  m.pic = 0;
  return false;
}

// The drawn picture, or NULL while it is being made.
const DPic* DeckUi::picture(const DMsg& m, bool full) {
  for (DPic& p : _pics) if (p.used && p.msg == m.id && p.full == full) { p.used = ++_pic_use; return &p; }
  if (_jpeg) {
    if (!full || (_job.msg == m.id && _job.full)) return NULL;
    picStop();                                 // the one looked at goes first
  }
  _job = DPic(); _job.msg = m.id; _job.full = full;
  _job_data = (uint8_t*)malloc(m.pic_len);
  _jpeg = new DeckJpeg();
  bool ok = _job_data != NULL;
  if (ok && m.pic_ram) memcpy(_job_data, m.pic_ram, m.pic_len);
  else if (ok) { char name[8]; snprintf(name, sizeof(name), "pic%d", m.pic - 1); ok = _hal.load(name, _job_data, m.pic_len) == m.pic_len; }
  if (ok) _jpeg->start(_job_data, m.pic_len, full ? DECK_W : PIC_W, full ? DECK_H : PIC_H);
  return NULL;
}

void DeckUi::picStop() {
  delete _jpeg; _jpeg = NULL;
  free(_job_data); _job_data = NULL;
}

void DeckUi::picStep() {
  if (!_jpeg || !_jpeg->step(80)) return;
  DPic* at = &_pics[0];
  for (DPic& p : _pics) if (p.used < at->used) at = &p;       // a free one, or the one not drawn for longest
  free(at->px);
  *at = _job; at->used = ++_pic_use;
  if (_jpeg->ok() && (at->px = (uint16_t*)malloc((size_t)_jpeg->width() * _jpeg->height() * 2))) {
    at->w = _jpeg->width(); at->h = _jpeg->height();
    _jpeg->pixels(at->px);
  }
  picStop();
  _dirty = true;
}

DMsg* DeckUi::lastMsg(int chat) {
  for (int n = 1; n <= DECK_MAX_MSGS; n++) {
    DMsg& m = _msgs[(_msg_head - n + DECK_MAX_MSGS) % DECK_MAX_MSGS];
    if (m.id && m.chat == chat) return &m;
  }
  return NULL;
}

// message slots of a chat, oldest first
int DeckUi::chatMessages(int chat, int* slots, int max) {
  int count = 0;
  for (int n = DECK_MAX_MSGS; n >= 1 && count < max; n--) {
    int i = (_msg_head - n + DECK_MAX_MSGS) % DECK_MAX_MSGS;
    if (_msgs[i].id && _msgs[i].chat == chat) slots[count++] = i;
  }
  return count;
}

// chats newest activity first; quiet ones keep their order
int DeckUi::sortedChats(int* order) {
  for (int i = 0; i < _num_chats; i++) order[i] = i;
  for (int i = 1; i < _num_chats; i++) {   // stable insertion sort
    int v = order[i], j = i - 1;
    while (j >= 0 && _chats[order[j]].last < _chats[v].last) { order[j + 1] = order[j]; j--; }
    order[j + 1] = v;
  }
  return _num_chats;
}

int DeckUi::totalUnread() const {
  int t = 0;
  for (int i = 0; i < _num_chats; i++) t += _chats[i].unread;
  return t;
}

void DeckUi::markActivity(int chat, bool incoming) {
  _chats[chat].last = ++_seq;
  bool visible = _screen == DScreen::CHAT && _chat == chat && _hal.screenOn();
  if (incoming && !visible && _chats[chat].unread < 99) _chats[chat].unread++;
}

void DeckUi::openPerson(int row) {
  if (row < 0 || row >= _num_people) return;
  if (!_net.addContact(_people[row].addr)) { showAlert("No room for another chat", 2500); return; }
  rebuildChats();
  openChat(findChat(_people[row].addr));
}

void DeckUi::removeChat() {
  _net.removeContact(_prompt_addr);
  rebuildChats();
  messagesChanged();
  _screen = DScreen::CHATS;
  showAlert("Chat removed", 2000);
}

// ---------------------------------------------------------------- sending

int DeckUi::composeLimit() const {
  if (_screen == DScreen::NAME) return MSGR_NAME - 1;
  int lim = (int)_net.maxText() < DECK_COMPOSE_MAX ? (int)_net.maxText() : DECK_COMPOSE_MAX;
  return lim - (int)strlen(_reply_prefix);
}

bool DeckUi::sendText(const char* text) {
  const uint32_t ticket = _net.send(_chats[_chat].addr, text);
  if (!ticket) { showAlert("Couldn't send", 2000); return false; }
  DMsg* m = addMsg(_chat, MSG_OUT_PENDING, text);
  m->ticket = ticket;
  const uint8_t* id = _net.messageId(ticket);
  if (id) memcpy(m->mid, id, sizeof(m->mid));
  markActivity(_chat, false);
  return true;
}

void DeckUi::sendCompose() {
  if (_compose_len == 0 || _chat < 0) return;
  char full[sizeof(_reply_prefix) + sizeof(_compose)];
  snprintf(full, sizeof(full), "%s%s", _reply_prefix, _compose);
  if (!sendText(full)) return;
  clearCompose();
  _sel_msg = -1;
  _scroll_px = 0;
}

// Reply to m: "> quote" (one line, at most 40 characters), a newline, then the answer. Any client
// shows that as it is.
void DeckUi::startReply(const DMsg& m) {
  char q[64], one[48], shown[48];
  const char* words = kissSplitQuote(m.text, q, sizeof(q));
  if (*words == 0) words = q;
  kissSnippet(words, one, sizeof(one), 40);
  snprintf(_reply_prefix, sizeof(_reply_prefix), "> %s\n", one);
  kissSnippet(words, one, sizeof(one), 24);
  toAscii(shown, one, sizeof(shown));
  snprintf(_reply_label, sizeof(_reply_label), "%.12s: %s", m.status == MSG_IN ? _chats[m.chat].name : "yourself", shown);
  if (_compose_len > composeLimit()) { _compose_len = composeLimit(); _compose[_compose_len] = 0; }
  _sel_msg = -1;
}

// Only to what the other side has too, and whose whole id is known: messages saved by older versions lack it.
bool DeckUi::canReact(const DMsg& m) const {
  if (m.status != MSG_IN && m.status != MSG_OUT_DELIVERED) return false;
  for (size_t i = 8; i < sizeof(m.mid); i++) if (m.mid[i]) return true;
  return false;
}

// The quick row: the emoji used last, filled up with what the phone app offers first.
void DeckUi::startReaction(const DMsg& m) {
  static const char* USUAL[DECK_QUICK] = { "\xF0\x9F\x91\x8D", "\xE2\x9D\xA4", "\xF0\x9F\x98\x82", "\xF0\x9F\x98\xAE", "\xF0\x9F\x98\xA2", "\xF0\x9F\x99\x8F" };
  int n = 0;
  auto add = [&](int e) {
    if (e < 0 || e >= KISS_EMOJI_COUNT || n == DECK_QUICK) return;
    for (int i = 0; i < n; i++) if (_emo_quick[i] == e) return;
    _emo_quick[n++] = e;
  };
  for (uint8_t e : _ui.recent) add(e);
  for (const char* u : USUAL) { int e = -1; matchEmoji(u, &e); add(e); }
  _look = m.id;
  _emo_sel = _emo_top = 0;
  _drag_acc = 0;
  _screen = DScreen::REACT;
}

// `at` counts through the quick row, then the grid.
void DeckUi::sendReaction(int at) {
  if (at < 0 || at >= DECK_QUICK + DECK_EMOJI_IMAGES) return;
  const int e = at < DECK_QUICK ? _emo_quick[at] : gridEmoji(at - DECK_QUICK);
  _screen = DScreen::CHAT;
  DMsg* m = msgById(_look);
  if (!m || m->chat < 0 || !canReact(*m)) return;
  const uint32_t ticket = _net.react(_chats[m->chat].addr, m->mid, KISS_EMOJI[e].utf8);
  if (!ticket) { showAlert("Couldn't send", 2000); return; }
  copyText(m->mine, KISS_EMOJI[e].utf8, sizeof(m->mine));
  m->mine_ticket = ticket;
  m->mine_status = MSG_OUT_PENDING;
  messagesChanged();
  _sel_msg = -1;
  if (_ui.recent[0] == e) return;
  int from = 0;
  while (from < DECK_QUICK - 1 && _ui.recent[from] != e) from++;
  memmove(_ui.recent + 1, _ui.recent, from);
  _ui.recent[0] = e;
  saveUiPrefs();
}

// ---------------------------------------------------------------- from the network

void DeckUi::onMessage(const MsgIn& in) {
  int chat = findChat(in.addr);
  if (in.reaction_to) {                        // belongs to an earlier message
    DMsg* m = chat < 0 ? NULL : msgByMid(in.reaction_to, chat);
    if (!m) return;
    copyText(m->reaction, in.reaction, sizeof(m->reaction));
    messagesChanged();
    if (!(_screen == DScreen::CHAT && _chat == chat)) {
      char shown[24], msg[64];
      toAscii(shown, in.reaction, sizeof(shown));
      snprintf(msg, sizeof(msg), "%s reacted: %s", _chats[chat].name, shown);
      showAlert(msg, 2500);
    }
    _dirty = true;
    return;
  }
  if (chat < 0) {
    _net.addContact(in.addr);
    rebuildChats();
    chat = findChat(in.addr);
    if (chat < 0) { showAlert("Message dropped: too many chats", 4000); return; }
  }
  // Apps name the message a reply belongs to; here every reply starts with a line of it.
  static char text[MSGR_TEXT + 1];
  const DMsg* to = in.reply_to ? msgByMid(in.reply_to, chat) : NULL;
  if (to && in.text[0] != '>') {
    char q[64], one[48];
    const char* words = kissSplitQuote(to->text, q, sizeof(q));
    if (*words == 0) words = to->pic ? "picture" : q;
    kissSnippet(words, one, sizeof(one), 40);
    snprintf(text, sizeof(text), "> %s\n", one);
    copyText(text + strlen(text), in.text, sizeof(text) - strlen(text));
  } else copyText(text, in.text, sizeof(text));
  DMsg* m = addMsg(chat, MSG_IN, text);
  memcpy(m->mid, in.id, sizeof(m->mid));
  m->written = in.written; m->sig = in.signal; m->link = in.link; m->unverified = !in.verified;
  if (in.image && !keepPicture(*m, in.image, in.image_len)) {
    char kind[8], note[96];
    int pw, ph;
    toAscii(kind, in.image_type ? in.image_type : "", sizeof(kind));
    if (jpegSize(in.image, in.image_len, pw, ph)) strcpy(note, "[a picture, but there is no room to keep it]");
    else snprintf(note, sizeof(note), "[a picture this device cannot show: %s, %u KB]", kind[0] ? kind : "unknown kind", (unsigned)((in.image_len + 1023) / 1024));
    addNote(*m, note);
  }
  markActivity(chat, true);
  if (!(_screen == DScreen::CHAT && _chat == chat)) {
    char msg[64];
    snprintf(msg, sizeof(msg), "%s from %s", in.image ? "Picture" : "Message", _chats[chat].name);
    showAlert(msg, 2500);
  }
  sound(S_MESSAGE);
  wake();
}

void DeckUi::onTransfer(size_t done, size_t total) {
  const bool was = _rx_total != 0;
  _rx_done = done; _rx_total = total;
  if (was != (total != 0) || total) _dirty = true;
}

void DeckUi::onDelivery(uint32_t ticket, Delivery d, uint8_t attempt, const Signal* receipt) {
  for (int i = 0; i < DECK_MAX_MSGS; i++) {
    DMsg& m = _msgs[i];
    if (m.id && ticket && m.mine_ticket == ticket) {        // our reaction to it
      m.mine_status = d == Delivery::DELIVERED ? MSG_OUT_DELIVERED : d == Delivery::FAILED ? MSG_OUT_FAILED : MSG_OUT_PENDING;
      if (d == Delivery::DELIVERED) m.mine_ticket = 0;
      if (d != Delivery::TRYING) messagesChanged();
      _dirty = true;
      return;
    }
    if (!m.id || !ticket || m.ticket != ticket) continue;
    m.attempt = attempt;
    if (receipt) m.sig = *receipt;
    m.status = d == Delivery::DELIVERED ? MSG_OUT_DELIVERED : d == Delivery::FAILED ? MSG_OUT_FAILED : MSG_OUT_PENDING;
    if (d == Delivery::DELIVERED) { m.ticket = 0; sound(S_DELIVERED); }
    if (d == Delivery::FAILED && !(_screen == DScreen::CHAT && _chat == m.chat)) {   // there, the message says so
      char msg[64];
      snprintf(msg, sizeof(msg), "Not delivered to %s", _chats[m.chat].name);
      showAlert(msg, 4000);
    }
    if (d != Delivery::TRYING) messagesChanged();
    _dirty = true;
    return;
  }
}

// ---------------------------------------------------------------- notifications

void DeckUi::sound(Sound s) {
  static const DeckNote dm[] = { { 1319, 60 }, { 0, 30 }, { 1568, 60 }, { 0, 30 }, { 1976, 90 } };
  static const DeckNote ack[] = { { 2093, 25 } };
  if (_ui.quiet) return;
  if (s == S_MESSAGE) _hal.play(dm, 5);
  else _hal.play(ack, 1);
}

void DeckUi::wake() {
  if (!_hal.screenOn()) _hal.setScreen(true);
  if (_screen == DScreen::CHAT && _chat >= 0) _chats[_chat].unread = 0;   // it is on the screen again
  _auto_off = millis() + timeoutMillis();
  _dirty = true;
}

void DeckUi::showAlert(const char* text, int millis_dur) {
  copyText(_alert, text, sizeof(_alert));
  _alert_until = (millis() + millis_dur) | 1;
  _dirty = true;
}

void DeckUi::showPrompt(DPrompt p) {
  if (_screen != DScreen::PROMPT) _prompt_return = _screen;
  _prompt = p;
  _prompt_yes = true;
  _screen = DScreen::PROMPT;
}

// ---------------------------------------------------------------- time

long DeckUi::localDay(uint32_t ts) const {
  return ts ? (long)(((int64_t)ts + _ui.tz_halfhours * 1800L) / 86400) : 0;
}

static const char* WEEKDAYS[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char* MONTHS[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

static void civilFromDays(long z, int& y, int& m, int& d) {   // days since 1970 -> date
  z += 719468;
  long era = (z >= 0 ? z : z - 146096) / 146097;
  long doe = z - era * 146097;
  long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  long mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y = yoe + era * 400 + (m <= 2);
}

// clock_only: "14:05"; else a day label for separators ("Today", "Yesterday",
// weekday within a week, "Nov 3")
void DeckUi::formatTime(uint32_t ts, char* out, bool clock_only) {
  if (ts == 0) { strcpy(out, clock_only ? "--:--" : "Time unknown"); return; }
  int64_t local = (int64_t)ts + _ui.tz_halfhours * 1800L;
  if (clock_only) {
    sprintf(out, "%02d:%02d", (int)((local / 3600) % 24), (int)((local / 60) % 60));
    return;
  }
  long day = localDay(ts), today = localDay(_net.now());
  if (day == today) strcpy(out, "Today");
  else if (day == today - 1) strcpy(out, "Yesterday");
  else if (day > today - 7 && day < today) strcpy(out, WEEKDAYS[(day + 4) % 7]);
  else {
    int y, m, d;
    civilFromDays(day, y, m, d);
    sprintf(out, "%s %d", MONTHS[m - 1], d);
  }
}

// ---------------------------------------------------------------- input

void DeckUi::clearCompose() {
  _compose[0] = 0;
  _compose_len = 0;
  _reply_prefix[0] = 0;
}

void DeckUi::openChat(int idx) {
  if (idx < 0 || idx >= _num_chats) return;
  if (_chat != idx) clearCompose();
  _chat = idx;
  _chats[idx].unread = 0;
  _sel_msg = -1;
  _scroll_px = 0;
  _screen = DScreen::CHAT;
  _dirty = true;
}

void DeckUi::goTab(int tab) {
  _set_edit = false;
  _screen = tab == 0 ? DScreen::CHATS : tab == 1 ? DScreen::PEOPLE : DScreen::SETTINGS;
}

// printable characters, backspace; returns true if the key was used
bool DeckUi::composeKey(int key) {
  if (key == KEY_BACKSPACE) {
    if (_compose_len > 0) { _compose[--_compose_len] = 0; return true; }
    if (_reply_prefix[0] && _screen == DScreen::CHAT) { _reply_prefix[0] = 0; return true; }   // stop replying
    return false;
  }
  if (key >= 0x20 && key < 0x7F) {
    if (_compose_len < composeLimit()) { _compose[_compose_len++] = (char)key; _compose[_compose_len] = 0; }
    return true;
  }
  return false;
}

void DeckUi::keyChats(int key) {
  int order[DECK_MAX_CHATS];
  int n = sortedChats(order);
  if (key == KEY_UP) { if (_list_sel > 0) _list_sel--; }
  else if (key == KEY_DOWN) { if (_list_sel + 1 < n) _list_sel++; }
  else if (key == KEY_RIGHT) goTab(1);
  else if (n == 0) { if (key == KEY_CLICK || key == KEY_ENTER) goTab(1); }
  else if (key == KEY_CLICK || key == KEY_ENTER) openChat(order[_list_sel]);
  else if (key == KEY_BACKSPACE) {
    const DChat& c = _chats[order[_list_sel]];
    memcpy(_prompt_addr, c.addr, MSGR_ADDR);
    copyText(_prompt_name, c.name, sizeof(_prompt_name));
    showPrompt(DPrompt::REMOVE_CHAT);
  } else if (key >= 0x20 && key < 0x7F) {
    openChat(order[_list_sel]);      // start typing straight away
    composeKey(key);
  }
}

void DeckUi::keyPeople(int key) {
  if (key == KEY_UP) { if (_ppl_sel > 0) _ppl_sel--; }
  else if (key == KEY_DOWN) { if (_ppl_sel + 1 < _num_people) _ppl_sel++; }
  else if (key == KEY_LEFT) goTab(0);
  else if (key == KEY_RIGHT) goTab(2);
  else if (key == KEY_CLICK || key == KEY_ENTER) { openPerson(_ppl_sel); return; }
  if (_ppl_sel < _num_people) memcpy(_ppl_addr, _people[_ppl_sel].addr, MSGR_ADDR);
}

// settings rows: 'H' group header, else an item id
struct SetRow { char kind; const char* title; };
static const SetRow SET_ROWS[] = {
  { 'H', "This T-Deck" },
  { 'n', "Your name" },
  { 'f', "Announce yourself" },
  { 'r', "Radio" },
  { 'H', "Messaging" },
  { 'k', "Keep messages" },
  { 'x', "Clear all messages" },
  { 'H', "Appearance and alerts" },
  { 's', "Sound" },
  { 't', "Time zone" },
  { 'o', "Screen timeout" },
  { 'H', "App" },
  { 'a', "About" },
};
#define NUM_SET_ROWS (int)(sizeof(SET_ROWS) / sizeof(SET_ROWS[0]))

void DeckUi::activateSetting(int item) {
  switch (SET_ROWS[item].kind) {
    case 'n':
      clearCompose();
      copyText(_compose, _net.name(), MSGR_NAME);
      _compose_len = strlen(_compose);
      _screen = DScreen::NAME;
      break;
    case 'f':
      showAlert(_net.announce() ? "Announced: others can now write to you" : "Couldn't announce", 2500);
      break;
    case 'r':
      showAlert("Change the radio with the web page or the desktop app", 3000);
      break;
    case 'k':
      if (_ui.keep_msgs) showPrompt(DPrompt::KEEP_OFF);   // turning it off clears everything: ask first
      else {
        _ui.keep_msgs = 1;
        saveUiPrefs();
        saveMessages();
        showAlert("Messages are saved on this device", 2500);
      }
      break;
    case 'x':
      showPrompt(DPrompt::CLEAR_MESSAGES);
      break;
    case 's':
      _ui.quiet = !_ui.quiet;
      saveUiPrefs();
      sound(S_MESSAGE);   // a sample, if it is on now
      break;
    case 't':
    case 'o':
      _set_edit = true;
      break;
    case 'a':
      _screen = DScreen::ABOUT;
      break;
  }
}

void DeckUi::adjustSetting(int item, int dir) {
  if (SET_ROWS[item].kind == 't') {
    int v = _ui.tz_halfhours + dir;
    if (v >= -24 && v <= 28) _ui.tz_halfhours = v;
  } else if (SET_ROWS[item].kind == 'o') {
    int v = _ui.timeout_idx + dir;
    if (v >= 0 && v < NUM_TIMEOUTS) _ui.timeout_idx = v;
  }
}

void DeckUi::keySettings(int key) {
  if (_set_edit) {
    if (key == KEY_UP) adjustSetting(_set_sel, 1);
    else if (key == KEY_DOWN) adjustSetting(_set_sel, -1);
    else if (key == KEY_CLICK || key == KEY_ENTER || key == KEY_LEFT || key == KEY_BACKSPACE) {
      _set_edit = false;
      saveUiPrefs();
      wake();   // new timeout
    }
    return;
  }
  if (key == KEY_UP) {
    for (int i = _set_sel - 1; i >= 0; i--) if (SET_ROWS[i].kind != 'H') { _set_sel = i; break; }
  } else if (key == KEY_DOWN) {
    for (int i = _set_sel + 1; i < NUM_SET_ROWS; i++) if (SET_ROWS[i].kind != 'H') { _set_sel = i; break; }
  } else if (key == KEY_CLICK || key == KEY_ENTER) activateSetting(_set_sel);
  else if (key == KEY_LEFT) goTab(1);
}

// ACTIONS: the menu for the highlighted message
void DeckUi::openActions() {
  _num_actions = 0;
  if (_msgs[_sel_msg].pic) _actions[_num_actions++] = ACT_PICTURE;
  if (_msgs[_sel_msg].status == MSG_OUT_FAILED) _actions[_num_actions++] = ACT_RESEND;
  _actions[_num_actions++] = ACT_REPLY;
  if (canReact(_msgs[_sel_msg])) _actions[_num_actions++] = ACT_REACT;
  _actions[_num_actions++] = ACT_DETAILS;
  _actions[_num_actions++] = ACT_CANCEL;
  _action_sel = 0;
  _screen = DScreen::ACTIONS;
}

void DeckUi::runAction(uint8_t act) {
  _screen = DScreen::CHAT;
  if (_sel_msg < 0) return;                    // overwritten meanwhile
  DMsg& m = _msgs[_sel_msg];
  if (act == ACT_REPLY) startReply(m);
  else if (act == ACT_REACT) startReaction(m);
  else if (act == ACT_PICTURE || act == ACT_DETAILS) {
    _look = m.id;
    _screen = act == ACT_DETAILS ? DScreen::DETAILS : DScreen::PICTURE;
  }
  else if (act == ACT_RESEND && m.status == MSG_OUT_FAILED) {
    static char text[MSGR_TEXT + 1];
    copyText(text, m.text, sizeof(text));
    const uint16_t id = m.id;
    m.id = 0;                                  // the new copy replaces it
    if (!sendText(text)) m.id = id;
    _sel_msg = -1;
  }
}

void DeckUi::keyActions(int key) {
  if (key == KEY_UP) { if (_action_sel > 0) _action_sel--; }
  else if (key == KEY_DOWN) { if (_action_sel + 1 < _num_actions) _action_sel++; }
  else if (key == KEY_CLICK || key == KEY_ENTER) runAction(_actions[_action_sel]);
  else if (key == KEY_LEFT || key == KEY_BACKSPACE) _screen = DScreen::CHAT;
}

void DeckUi::keyReact(int key) {
  const int all = DECK_QUICK + DECK_EMOJI_IMAGES, g = _emo_sel - DECK_QUICK;
  if (key == KEY_CLICK || key == KEY_ENTER) sendReaction(_emo_sel);
  else if (key == KEY_BACKSPACE || (key == KEY_LEFT && _emo_sel == 0)) _screen = DScreen::CHAT;
  else if (key == KEY_LEFT) _emo_sel--;
  else if (key == KEY_RIGHT) { if (_emo_sel + 1 < all) _emo_sel++; }
  else if (key == KEY_DOWN) {
    if (g < 0) _emo_sel = DECK_QUICK + _emo_sel * EMO_COLS / DECK_QUICK;
    else if (g / EMO_COLS < (DECK_EMOJI_IMAGES - 1) / EMO_COLS) _emo_sel = _emo_sel + EMO_COLS < all ? _emo_sel + EMO_COLS : all - 1;
  } else if (key == KEY_UP) {
    if (g >= EMO_COLS) _emo_sel -= EMO_COLS;
    else if (g >= 0) _emo_sel = g * DECK_QUICK / EMO_COLS;
  }
}

void DeckUi::keyChat(int key) {
  int slots[DECK_MAX_MSGS];
  int count = chatMessages(_chat, slots, DECK_MAX_MSGS);
  int pos = -1;
  for (int i = 0; i < count; i++) if (slots[i] == _sel_msg) pos = i;
  if (pos < 0) _sel_msg = -1;

  if (composeKey(key)) return;
  if (key == KEY_ENTER || key == KEY_CLICK) {
    if (_sel_msg >= 0) openActions();
    else sendCompose();
  } else if (key == KEY_UP) {
    if (count == 0) return;
    if (pos < 0) _sel_msg = slots[count - 1];
    else if (pos > 0) _sel_msg = slots[pos - 1];
  } else if (key == KEY_DOWN) {
    if (pos >= 0) _sel_msg = pos + 1 < count ? slots[pos + 1] : -1;
  } else if (key == KEY_LEFT || key == KEY_BACKSPACE) {
    if (_sel_msg >= 0) _sel_msg = -1;
    else if (key == KEY_LEFT && _compose_len == 0) {
      _screen = DScreen::CHATS;
      int order[DECK_MAX_CHATS];
      int n = sortedChats(order);
      for (int i = 0; i < n; i++) if (order[i] == _chat) _list_sel = i;
    }
  }
}

void DeckUi::keyName(int key) {
  if (composeKey(key)) return;
  if ((key == KEY_ENTER || key == KEY_CLICK) && _compose_len > 0) {
    _net.setName(_compose);
    clearCompose();
    _screen = _setup ? DScreen::PEOPLE : DScreen::SETTINGS;
    showAlert(_setup ? "All set. People appear here as they are heard." : "Name saved", 2500);
    _setup = false;
  } else if (key == KEY_LEFT && !_setup) {
    clearCompose();
    _screen = DScreen::SETTINGS;
  }
}

void DeckUi::keyPrompt(int key) {
  if (key == KEY_LEFT || key == KEY_RIGHT || key == KEY_UP || key == KEY_DOWN) {
    _prompt_yes = !_prompt_yes;
    return;
  }
  bool yes, no;
  if (key == KEY_CLICK) { yes = _prompt_yes; no = !_prompt_yes; }
  else {
    yes = key == KEY_ENTER || key == 'y' || key == 'Y';
    no = key == KEY_BACKSPACE || key == 'n' || key == 'N';
  }
  if (!yes && !no) return;
  const DPrompt p = _prompt;
  _prompt = DPrompt::NONE;
  _screen = _prompt_return;
  if (!yes) return;
  if (p == DPrompt::REMOVE_CHAT) removeChat();
  if (p == DPrompt::CLEAR_MESSAGES) clearMessages();
  if (p == DPrompt::KEEP_OFF) {
    _ui.keep_msgs = 0;
    saveUiPrefs();
    clearMessages();
  }
}

void DeckUi::handleKey(int key) {
  _touch_scrolled = false;
  switch (_screen) {
    case DScreen::CHATS:    keyChats(key); break;
    case DScreen::PEOPLE:   keyPeople(key); break;
    case DScreen::SETTINGS: keySettings(key); break;
    case DScreen::CHAT:     keyChat(key); break;
    case DScreen::ACTIONS:  keyActions(key); break;
    case DScreen::REACT:    keyReact(key); break;
    case DScreen::NAME:     keyName(key); break;
    case DScreen::ABOUT:
      if (key == KEY_LEFT || key == KEY_CLICK || key == KEY_ENTER || key == KEY_BACKSPACE) _screen = DScreen::SETTINGS;
      break;
    case DScreen::PROMPT:   keyPrompt(key); break;
    case DScreen::PICTURE:
    case DScreen::DETAILS:
      if (key == KEY_LEFT || key == KEY_CLICK || key == KEY_ENTER || key == KEY_BACKSPACE) _screen = DScreen::CHAT;
      break;
  }
  _dirty = true;
}

void DeckUi::key(int key) {
  if (key == KEY_LONG_PRESS) {   // hold the trackball: screen off / on
    if (_hal.screenOn()) _hal.setScreen(false);
    else wake();
    return;
  }
  const bool was_off = !_hal.screenOn();
  wake();
  if (!was_off) handleKey(key);   // the first input only wakes the screen
}

// ---------------------------------------------------------------- touch

void DeckUi::addHit(int x, int y, int w, int h, uint8_t type, uint8_t index) {
  if (_num_hits >= DECK_MAX_HITS || w <= 0 || h <= 0) return;
  _hits[_num_hits++] = { (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, type, index };
}

void DeckUi::tap(int x, int y) {
  const bool was_off = !_hal.screenOn();
  wake();
  if (!was_off) tapAt(x, y);
  _dirty = true;
}

void DeckUi::drag(int dy) {
  const bool was_off = !_hal.screenOn();
  wake();
  if (!was_off) dragBy(dy);
  _dirty = true;
}

void DeckUi::tapAt(int x, int y) {
  const DHit* hit = NULL;
  for (int i = _num_hits - 1; i >= 0 && hit == NULL; i--) {   // topmost first
    const DHit& h = _hits[i];
    if (x < h.x || x >= h.x + h.w || y < h.y || y >= h.y + h.h) continue;
    // a popup takes every tap: only its own targets count
    if (_screen == DScreen::ACTIONS && h.type != HIT_ACTION) continue;
    if (_screen == DScreen::PROMPT && h.type != HIT_YES && h.type != HIT_NO) continue;
    hit = &h;
  }
  if (hit == NULL) {
    if (_screen == DScreen::PICTURE) _screen = DScreen::CHAT;
    else if (_screen == DScreen::ACTIONS) _screen = DScreen::CHAT;   // tap outside: dismiss
    else if (_screen == DScreen::CHAT) _sel_msg = -1;
    return;
  }
  switch (hit->type) {
    case HIT_TAB: goTab(hit->index); break;
    case HIT_BACK:
      if (_screen == DScreen::CHAT) { _sel_msg = -1; clearCompose(); }
      handleKey(_screen == DScreen::REACT ? KEY_BACKSPACE : KEY_LEFT);
      break;
    case HIT_SEND:
      _sel_msg = -1;
      sendCompose();
      break;
    case HIT_REPLY_CANCEL: _reply_prefix[0] = 0; break;
    case HIT_CHAT_ROW: {
      int order[DECK_MAX_CHATS];
      if (hit->index < sortedChats(order)) { _list_sel = hit->index; openChat(order[hit->index]); }
      break;
    }
    case HIT_PERSON_ROW: openPerson(hit->index); break;
    case HIT_MSG:
      _sel_msg = hit->index;
      openActions();
      break;
    case HIT_PICTURE:
      _look = _msgs[hit->index].id;
      _screen = DScreen::PICTURE;
      break;
    case HIT_PERSON:
      _look = 0;
      _screen = DScreen::DETAILS;
      break;
    case HIT_EMOJI: {                          // index: 0 = the quick row, else the grid
      const int col = (x - hit->x) * (hit->index ? EMO_COLS : DECK_QUICK) / hit->w;
      sendReaction(hit->index ? DECK_QUICK + (_emo_top + (y - hit->y) / EMO_H) * EMO_COLS + col : col);
      break;
    }
    case HIT_ACTION: runAction(_actions[hit->index]); break;
    case HIT_YES:
    case HIT_NO:
      if (_screen == DScreen::PROMPT) {
        _prompt_yes = hit->type == HIT_YES;
        keyPrompt(KEY_CLICK);
      } else if (_screen == DScreen::NAME) keyName(KEY_ENTER);
      break;
    case HIT_SET_ROW:
      if (_set_edit) {
        bool same = hit->index == _set_sel;
        _set_edit = false;
        saveUiPrefs();
        wake();
        if (same) break;
      }
      _set_sel = hit->index;
      activateSetting(_set_sel);
      break;
  }
}

// Finger moving up scrolls the content up (shows what's below), as on a phone.
void DeckUi::dragBy(int dy) {
  if (_screen == DScreen::CHAT) {
    _sel_msg = -1;
    _scroll_px += dy;   // finger down: older messages come into view
    return;
  }
  if (_screen == DScreen::SETTINGS && _set_edit) {   // adjusting a value: up = more
    _drag_acc += dy;
    while (_drag_acc <= -18 || _drag_acc >= 18) {
      bool down = _drag_acc > 0;
      _drag_acc += down ? -18 : 18;
      adjustSetting(_set_sel, down ? -1 : 1);
    }
    return;
  }
  _touch_scrolled = true;
  if (_screen == DScreen::REACT) {
    _drag_acc += dy;
    while (_drag_acc <= -EMO_H || _drag_acc >= EMO_H) { const bool down = _drag_acc > 0; _drag_acc += down ? -EMO_H : EMO_H; _emo_top += down ? -1 : 1; }
  } else if (_screen == DScreen::SETTINGS) _set_top -= dy;
  else if (_screen == DScreen::CHATS || _screen == DScreen::PEOPLE) {
    int& top = _screen == DScreen::CHATS ? _list_top : _ppl_top;
    _drag_acc += dy;
    while (_drag_acc <= -ROW_H / 2 || _drag_acc >= ROW_H / 2) {
      bool down = _drag_acc > 0;
      _drag_acc += down ? -ROW_H / 2 : ROW_H / 2;
      top += down ? -1 : 1;   // whole rows; half a row of finger per row feels right
    }
  }
}

// ---------------------------------------------------------------- drawing

void DeckUi::drawBattery(int right_x, int y) {
  const uint16_t mv = _hal.batteryMv();
  if (mv == 0) return;
  int pct = mv <= 3300 ? 0 : mv >= 4150 ? 100 : (mv - 3300) * 100 / 850;
  uint16_t c = pct < 20 ? C_ERROR : C_MUTED;
  int x = right_x - 20;
  G->drawRect(x, y, 18, 10, c);
  G->fillRect(x + 18, y + 3, 2, 4, c);
  int w = 14 * pct / 100;
  if (w > 0) G->fillRect(x + 2, y + 2, w, 6, c);
}

void DeckUi::drawAvatar(const uint8_t* addr, const char* name, int cx, int cy, int r) {
  char seed[17], a[2];
  shortAddr(addr, seed, 8);
  uint32_t rgb = avatarRgb(seed);
  G->fillCircle(cx, cy, r, rgb565(rgb));
  avatarGlyph(name, a);
  drawText(G, FONT_BOLD, cx - textWidth(FONT_BOLD, a) / 2, cy - 7, isLight(rgb) ? 0x0000 : 0xFFFF, a);
}

void DeckUi::drawAppBar(const char* title, const char* subtitle, bool back, int avatar_chat) {
  G->fillRect(0, 0, DECK_W, BAR_H, C_BG);
  int x = 8;
  if (back) {   // arrow
    G->drawLine(8, 15, 16, 7, C_TEXT);
    G->drawLine(8, 15, 16, 23, C_TEXT);
    G->drawFastHLine(8, 15, 13, C_TEXT);
    addHit(0, 0, 48, BAR_H, HIT_BACK, 0);
    x = 28;
  }
  if (avatar_chat >= 0) {
    drawAvatar(_chats[avatar_chat].addr, _chats[avatar_chat].name, x + 10, 15, 11);
    x += 26;
  }
  char buf[48];
  if (subtitle) {
    ellipsize(FONT_BOLD, title, 236 - x, buf, sizeof(buf));
    drawText(G, FONT_BOLD, x, 1, C_TEXT, buf);
    ellipsize(FONT_SMALL, subtitle, 236 - x, buf, sizeof(buf));
    drawText(G, FONT_SMALL, x, 19, C_MUTED, buf);
  } else {
    ellipsize(FONT_TITLE, title, 200 - x, buf, sizeof(buf));
    G->setFont(FONT_TITLE);
    G->setTextColor(C_TEXT);
    G->setCursor(x, 22);
    G->print(buf);
    // our name, then the battery
    char name[24];
    ellipsize(FONT_SMALL, _net.name(), 90, name, sizeof(name));
    drawText(G, FONT_SMALL, DECK_W - 28 - textWidth(FONT_SMALL, name), 11, C_MUTED, name);
  }
  drawBattery(DECK_W - 4, 10);
}

void DeckUi::drawNav() {
  int y = DECK_H - NAV_H;
  G->fillRect(0, y, DECK_W, NAV_H, C_IN_BUBBLE);
  static const char* labels[3] = { "Chats", "People", "Settings" };
  const int now = _screen == DScreen::CHATS ? 0 : _screen == DScreen::PEOPLE ? 1 : 2;
  for (int i = 0; i < 3; i++) {
    bool sel = i == now;
    int cx = 53 + i * 107;
    addHit(i * 107, y, 107, NAV_H, HIT_TAB, i);
    int w = textWidth(sel ? FONT_BOLD : FONT, labels[i]);
    if (sel) G->fillRoundRect(cx - w / 2 - 12, y + 4, w + 24, 22, 11, C_SEC_CONT);
    drawText(G, sel ? FONT_BOLD : FONT, cx - w / 2, y + 6, sel ? C_TEXT : C_MUTED, labels[i]);
    const int unread = i == 0 ? totalUnread() : 0;
    if (unread > 0) {
      char b[6];
      if (unread > 99) strcpy(b, "99+"); else sprintf(b, "%d", unread);
      int bw = textWidth(FONT_SMALL, b) + 8;
      int bx = cx + w / 2 + 4;
      G->fillRoundRect(bx, y + 3, bw, 12, 6, C_ERROR);
      drawText(G, FONT_SMALL, bx + 4, y + 5, C_ON_PRIMARY, b);
    }
  }
}

// Text as it is drawn: a reply reads "[what it quotes] what was said".
void DeckUi::describeMessage(const DMsg& m, char* body, int body_size) {
  static char text[MSGR_TEXT + 1];
  char q[64];
  toAscii(text, m.text, sizeof(text));
  const char* reply = kissSplitQuote(text, q, sizeof(q));
  if (q[0]) {
    char snip[48];
    kissSnippet(kissQuoteWords(q), snip, sizeof(snip), 24);
    snprintf(body, body_size, "[%s] %s", snip, reply);
  } else copyText(body, text, body_size);
}

int DeckUi::messageHeight(const DMsg& m) {
  describeMessage(m, g_body, sizeof(g_body));
  int h = PAD_Y + linesOf(g_body) * LINE_H + META_H + PAD_Y - 2;
  if (m.pic) { int w, ph; jpegFit(m.pic_w, m.pic_h, PIC_W, PIC_H, w, ph); h += ph + 4; }
  return h + (m.reaction[0] || m.mine[0] ? REACT_H : 0);
}

// Our reaction, as drawn beside theirs: "you", the emoji, and how far it got.
#define MINE_GAP 12
static const char* mineState(const DMsg& m) { return m.mine_status == MSG_OUT_PENDING ? "..." : m.mine_status == MSG_OUT_FAILED ? "not delivered" : ""; }
int DeckUi::mineWidth(const DMsg& m) {
  if (!m.mine[0]) return 0;
  char shown[32];
  toAscii(shown, m.mine, sizeof(shown));
  const char* s = mineState(m);
  return textWidth(FONT_SMALL, "you") + 4 + textWidth(FONT, shown) + (*s ? 4 + textWidth(FONT_SMALL, s) : 0);
}

// Between the lines `top` and `bottom` of the screen.
void DeckUi::drawPixels(const DPic& p, int x, int y, int top, int bottom) {
  uint16_t* buf = G->getBuffer();
  int from = 0, n = p.w;
  if (x < 0) { from = -x; n += x; }
  if (x + from + n > DECK_W) n = DECK_W - x - from;
  if (n <= 0) return;
  for (int i = 0; i < p.h; i++) if (y + i >= top && y + i < bottom) memcpy(buf + (y + i) * DECK_W + x + from, p.px + i * p.w + from, n * 2);
}

void DeckUi::drawMessage(const DMsg& m, int y_bottom, bool selected) {
  describeMessage(m, g_body, sizeof(g_body));
  int n = linesOf(g_body);
  bool own = m.status != MSG_IN;

  char meta[64];
  formatTime(m.ts, meta, true);
  const int ticks = m.status == MSG_OUT_DELIVERED ? 2 : 0;
  if (!own && m.unverified) strcat(meta, "  sender not verified");
  else if (!own) {
    char how[48];
    signalText(m.sig, how, sizeof(how));
    if (how[0]) snprintf(meta + strlen(meta), sizeof(meta) - strlen(meta), "  %s", how);
  }
  if (m.status == MSG_OUT_PENDING) {
    if (m.attempt > 1) sprintf(meta + strlen(meta), "  try %d...", m.attempt);
    else strcat(meta, "  ...");
  }
  if (m.status == MSG_OUT_FAILED) strcat(meta, "  not delivered");
  int meta_w = textWidth(FONT_SMALL, meta) + (ticks ? 4 + ticks * 5 + 2 : 0);

  int pw = 0, ph = 0;
  if (m.pic) jpegFit(m.pic_w, m.pic_h, PIC_W, PIC_H, pw, ph);
  int w = meta_w > pw ? meta_w : pw;
  for (int i = 0; i < n; i++) { int lw = textWidth(FONT, g_lines[i]); if (lw > w) w = lw; }
  char theirs[32] = "";
  toAscii(theirs, m.reaction, sizeof(theirs));
  const int theirs_w = theirs[0] ? textWidth(FONT, theirs) : 0, both_w = theirs_w + (theirs_w && m.mine[0] ? MINE_GAP : 0) + mineWidth(m);
  if (both_w > w) w = both_w;
  w += 2 * PAD_X;
  int h = PAD_Y + n * LINE_H + META_H + PAD_Y - 2 + (m.pic ? ph + 4 : 0) + (m.reaction[0] || m.mine[0] ? REACT_H : 0);
  int y = y_bottom - h;
  int x = own ? DECK_W - 6 - w : 6;

  auto hit = [&](int hx, int top, int hw, int bottom, uint8_t type) {      // only what can be seen
    if (top < BAR_H) top = BAR_H;
    if (bottom > DECK_H - COMPOSE_H) bottom = DECK_H - COMPOSE_H;
    if (bottom > top) addHit(hx, top, hw, bottom - top, type, &m - _msgs);
  };
  hit(own ? x : 0, y, own ? w : x + w, y_bottom, HIT_MSG);
  uint16_t bg = own ? C_OUT_BUBBLE : C_IN_BUBBLE;
  G->fillRoundRect(x, y, w, h, 9, bg);
  G->fillRect(own ? x + w - 9 : x, y + h - 9, 9, 9, bg);   // the tail corner stays square
  if (selected) {
    G->drawRoundRect(x - 2, y - 2, w + 4, h + 4, 10, C_PRIMARY);
    G->drawRoundRect(x - 3, y - 3, w + 6, h + 6, 11, C_PRIMARY);
  }

  int ty = y + PAD_Y;
  if (m.pic) {
    const DPic* p = ty < DECK_H && ty + ph > BAR_H ? picture(m, false) : NULL;
    if (p && p->px) drawPixels(*p, x + PAD_X, ty, 0, DECK_H);
    else {
      G->fillRect(x + PAD_X, ty, pw, ph, C_SEC_CONT);
      drawText(G, FONT_SMALL, x + PAD_X + 6, ty + ph / 2 - 4, C_MUTED, p ? "damaged picture" : "picture...");
    }
    hit(x + PAD_X, ty, pw, ty + ph, HIT_PICTURE);
    ty += ph + 4;
  }
  for (int i = 0; i < n; i++, ty += LINE_H) if (ty > -LINE_H && ty < DECK_H) drawText(G, FONT, x + PAD_X, ty - 2, C_TEXT, g_lines[i]);
  if (m.reaction[0] || m.mine[0]) {
    int rx = x + PAD_X;
    if (theirs_w) { drawText(G, FONT, rx, ty, C_TEXT, theirs); rx += theirs_w + MINE_GAP; }
    if (m.mine[0]) {
      char shown[32];
      toAscii(shown, m.mine, sizeof(shown));
      drawText(G, FONT_SMALL, rx, ty + 5, C_MUTED, "you"); rx += textWidth(FONT_SMALL, "you") + 4;
      drawText(G, FONT, rx, ty, C_TEXT, shown); rx += textWidth(FONT, shown) + 4;
      drawText(G, FONT_SMALL, rx, ty + 5, m.mine_status == MSG_OUT_FAILED ? C_ERROR : C_MUTED, mineState(m));
    }
    ty += REACT_H;
  }
  int mx = x + w - PAD_X - meta_w;
  drawText(G, FONT_SMALL, mx, ty + 1, m.status == MSG_OUT_FAILED || m.unverified ? C_ERROR : C_MUTED, meta);
  int tx = mx + textWidth(FONT_SMALL, meta) + 4;
  for (int t = 0; t < ticks; t++) drawTick(G, tx + t * 5, ty + 2, C_PRIMARY);
}

void DeckUi::drawCompose(const char* placeholder) {
  int y = DECK_H - COMPOSE_H;
  if (_reply_prefix[0] && _screen == DScreen::CHAT) {   // as the app: what you're replying to, with an X
    int ry = y - REPLY_H;
    G->fillRect(0, ry, DECK_W, REPLY_H, C_SURFACE);
    G->fillRect(6, ry + 4, 2, REPLY_H - 8, C_PRIMARY);
    char line[64], buf[64];
    snprintf(line, sizeof(line), "Replying to %s", _reply_label);
    ellipsize(FONT_SMALL, line, DECK_W - 44, buf, sizeof(buf));
    drawText(G, FONT_SMALL, 14, ry + 6, C_MUTED, buf);
    G->drawLine(DECK_W - 20, ry + 6, DECK_W - 12, ry + 14, C_MUTED);
    G->drawLine(DECK_W - 12, ry + 6, DECK_W - 20, ry + 14, C_MUTED);
    addHit(DECK_W - 32, ry, 32, REPLY_H, HIT_REPLY_CANCEL, 0);
  }
  G->fillRect(0, y, DECK_W, COMPOSE_H, C_BG);
  bool typing = _compose_len > 0;
  G->drawRoundRect(4, y + 3, 280, 26, 13, typing ? C_PRIMARY : C_OUTLINE);
  if (typing) {
    // the end of the text, so the cursor stays in view
    const char* t = _compose;
    while (textWidth(FONT, t) > 252) t++;
    drawText(G, FONT, 14, y + 6, C_TEXT, t);
    int cx = 14 + textWidth(FONT, t) + 1;
    if ((millis() / 500) % 2 == 0) G->drawFastVLine(cx, y + 9, 14, C_PRIMARY);
  } else {
    drawText(G, FONT, 14, y + 6, C_MUTED, placeholder);
  }
  // send button
  addHit(286, y, 34, COMPOSE_H, HIT_SEND, 0);
  G->fillCircle(302, y + 16, 13, typing ? C_PRIMARY : C_IN_BUBBLE);
  uint16_t pc = typing ? C_ON_PRIMARY : C_OUTLINE;
  G->fillTriangle(296, y + 9, 310, y + 16, 296, y + 23, pc);
  G->fillTriangle(296, y + 9, 300, y + 16, 296, y + 23, typing ? C_PRIMARY : C_IN_BUBBLE);
}

// Which rows of a list to show: where the finger left it, or so that the highlight is in view.
void DeckUi::listWindow(int n, int rows, int& sel, int& top) {
  if (sel >= n) sel = n > 0 ? n - 1 : 0;
  if (_touch_scrolled) {
    if (top > n - rows) top = n - rows;
    if (top < 0) top = 0;
    if (sel < top) sel = top;
    if (sel >= top + rows) sel = top + rows - 1;
  } else {
    if (sel < top) top = sel;
    if (sel >= top + rows) top = sel - rows + 1;
    if (top > n - rows) top = n > rows ? n - rows : 0;
  }
}

void DeckUi::drawChats() {
  drawAppBar("Chats", NULL, false, -1);
  int order[DECK_MAX_CHATS];
  int n = sortedChats(order);
  const int rows = (DECK_H - NAV_H - BAR_H) / ROW_H;
  listWindow(n, rows, _list_sel, _list_top);

  if (n == 0) {
    const char* t = "No conversations yet.";
    const char* hint = "Pick someone under People.";
    drawText(G, FONT, 160 - textWidth(FONT, t) / 2, 90, C_MUTED, t);
    drawText(G, FONT, 160 - textWidth(FONT, hint) / 2, 110, C_MUTED, hint);
  }
  for (int r = 0; r < rows && _list_top + r < n; r++) {
    int ci = order[_list_top + r];
    DChat& c = _chats[ci];
    int y = BAR_H + r * ROW_H;
    addHit(0, y, DECK_W, ROW_H, HIT_CHAT_ROW, _list_top + r);
    if (_list_top + r == _list_sel) {
      G->fillRect(0, y, DECK_W, ROW_H, C_IN_BUBBLE);
      G->fillRect(0, y + 4, 3, ROW_H - 8, C_PRIMARY);
    }
    drawAvatar(c.addr, c.name, 22, y + ROW_H / 2, 14);

    // right column: time, unread badge
    DMsg* last = lastMsg(ci);
    int right_w = 0;
    if (last && last->ts) {
      char t[16];
      formatTime(last->ts, t, localDay(last->ts) == localDay(_net.now()));
      if (strlen(t) > 6) t[3] = 0;   // weekday -> "Mon"
      drawTextRight(G, FONT_SMALL, DECK_W - 8, y + 5, c.unread ? C_PRIMARY : C_MUTED, t);
      right_w = textWidth(FONT_SMALL, t);
    }
    if (c.unread) {
      char b[6];
      sprintf(b, "%d", c.unread);
      int bw = textWidth(FONT_SMALL, b) + 10;
      G->fillRoundRect(DECK_W - 8 - bw, y + 18, bw, 14, 7, C_ERROR);
      drawText(G, FONT_SMALL, DECK_W - 8 - bw + (bw - textWidth(FONT_SMALL, b)) / 2 + 1, y + 21, C_ON_PRIMARY, b);
      if (bw > right_w) right_w = bw;
    }

    int tx = 44, tw = DECK_W - tx - right_w - 14;
    char buf[64];
    ellipsize(c.unread ? FONT_BOLD : FONT, c.name, tw, buf, sizeof(buf));
    drawText(G, c.unread ? FONT_BOLD : FONT, tx, y + 1, C_TEXT, buf);

    static char prev[MSGR_TEXT + 80];
    strcpy(prev, "No messages yet");
    if (last) {
      describeMessage(*last, g_body, sizeof(g_body));
      snprintf(prev, sizeof(prev), "%s%s%s", last->status != MSG_IN ? "You: " : "", last->pic ? (g_body[0] ? "[picture] " : "[picture]") : "", g_body);
      for (char* p = prev; *p; p++) if (*p == '\n') *p = ' ';
    }
    ellipsize(FONT, prev, DECK_W - tx - 34, buf, sizeof(buf));
    drawText(G, FONT, tx, y + 18, C_MUTED, buf);
  }
  drawNav();
}

void DeckUi::drawPeople() {
  drawAppBar("People", NULL, false, -1);
  rebuildPeople();
  const int rows = (DECK_H - NAV_H - BAR_H) / ROW_H;
  listWindow(_num_people, rows, _ppl_sel, _ppl_top);
  if (_num_people == 0) {
    const char* t = "Nobody heard yet.";
    const char* hint = "People appear when they announce.";
    drawText(G, FONT, 160 - textWidth(FONT, t) / 2, 90, C_MUTED, t);
    drawText(G, FONT, 160 - textWidth(FONT, hint) / 2, 110, C_MUTED, hint);
  }
  for (int r = 0; r < rows && _ppl_top + r < _num_people; r++) {
    const Person& p = _people[_ppl_top + r];
    int y = BAR_H + r * ROW_H;
    addHit(0, y, DECK_W, ROW_H, HIT_PERSON_ROW, _ppl_top + r);
    if (_ppl_top + r == _ppl_sel) {
      G->fillRect(0, y, DECK_W, ROW_H, C_IN_BUBBLE);
      G->fillRect(0, y + 4, 3, ROW_H - 8, C_PRIMARY);
    }
    char name[MSGR_NAME], buf[48], ago[24], how[48];
    shownName(p, name, sizeof(name));
    drawAvatar(p.addr, name, 22, y + ROW_H / 2, 14);
    const bool chat = findChat(p.addr) >= 0;
    ellipsize(FONT, name, DECK_W - 44 - (chat ? 50 : 14), buf, sizeof(buf));
    drawText(G, FONT, 44, y + 1, C_TEXT, buf);
    if (chat) drawTextRight(G, FONT_SMALL, DECK_W - 8, y + 5, C_PRIMARY, "Chat");
    agoText(p.heard_ms, ago, sizeof(ago));
    Signal sig = p.signal;
    sig.hops = p.hops;                         // as announced: a single number for "how far"
    signalText(sig, how, sizeof(how));
    drawTextRight(G, FONT_SMALL, DECK_W - 8, y + 22, C_MUTED, how);
    drawText(G, FONT_SMALL, 44, y + 22, C_MUTED, ago);
  }
  drawNav();
}

void DeckUi::drawChat() {
  if (_chat < 0 || _chat >= _num_chats) {
    _screen = DScreen::CHATS;
    drawChats();
    return;
  }
  const int area_top = BAR_H, area_bottom = DECK_H - COMPOSE_H - (_reply_prefix[0] ? REPLY_H : 0);
  int slots[DECK_MAX_MSGS];
  int count = chatMessages(_chat, slots, DECK_MAX_MSGS);
  static int heights[DECK_MAX_MSGS];
  static bool seps[DECK_MAX_MSGS];
  int sel_pos = -1;
  for (int k = 0; k < count; k++) {
    heights[k] = messageHeight(_msgs[slots[k]]);
    seps[k] = k == 0 || localDay(_msgs[slots[k]].ts) != localDay(_msgs[slots[k - 1]].ts);
    if (slots[k] == _sel_msg) sel_pos = k;
  }
  // newest at the bottom; scroll up just enough to show the highlighted one
  int shift = 0;
  if (sel_pos < 0) {   // touch scroll, within what there is
    int total = 0;
    for (int k = 0; k < count; k++) total += heights[k] + MSG_GAP + (seps[k] ? SEP_H : 0);
    int max_shift = total - (area_bottom - area_top);
    if (max_shift < 0) max_shift = 0;
    if (_scroll_px > max_shift) _scroll_px = max_shift;
    if (_scroll_px < 0) _scroll_px = 0;
    shift = _scroll_px;
  } else {
    int below = 0;
    for (int k = count - 1; k > sel_pos; k--) below += heights[k] + MSG_GAP + (seps[k] ? SEP_H : 0);
    int need = below + heights[sel_pos] + MSG_GAP + (seps[sel_pos] ? SEP_H : 0);
    if (need > area_bottom - area_top) shift = need - (area_bottom - area_top);
  }
  int y = area_bottom - MSG_GAP + shift;
  for (int k = count - 1; k >= 0 && y > area_top; k--) {
    if (y - heights[k] < area_bottom) drawMessage(_msgs[slots[k]], y, slots[k] == _sel_msg);
    y -= heights[k] + MSG_GAP;
    if (seps[k]) {
      char label[16];
      formatTime(_msgs[slots[k]].ts, label, false);
      int w = textWidth(FONT_SMALL, label) + 16;
      if (y - SEP_H < area_bottom) {
        G->fillRoundRect(160 - w / 2, y - SEP_H + 3, w, 14, 7, C_IN_BUBBLE);
        drawText(G, FONT_SMALL, 160 - w / 2 + 8, y - SEP_H + 6, C_MUTED, label);
      }
      y -= SEP_H;
    }
  }
  if (count == 0) {
    const char* t = "No messages yet";
    drawText(G, FONT, 160 - textWidth(FONT, t) / 2, 100, C_MUTED, t);
  }
  char hex[9], sub[64], how[48] = "";
  shortAddr(_chats[_chat].addr, hex, 4);
  Person who;
  for (int i = 0; i < _net.contactCount(); i++) if (_net.contact(i, who) && !memcmp(who.addr, _chats[_chat].addr, MSGR_ADDR)) {
    if (who.signal.hops == 0) who.signal.hops = who.hops;
    signalText(who.signal, how, sizeof(how));
  }
  if (how[0]) copyText(sub, how, sizeof(sub));
  else snprintf(sub, sizeof(sub), "%s - encrypted", hex);
  drawAppBar(_chats[_chat].name, sub, true, _chat);
  addHit(48, 0, DECK_W - 80, BAR_H, HIT_PERSON, 0);
  if (_sel_msg >= 0) drawTextRight(G, FONT_SMALL, DECK_W - 30, 6, C_PRIMARY, "click: options");
  drawCompose("Message...");
}

void DeckUi::drawActions() {
  drawChat();   // a popup over the dimmed thread
  dimScreen(G);
  static const char* LABELS[] = { "Reply", "Send again", "Cancel", "View picture", "Details", "React" };
  const int RH = 30;
  int h = 12 + _num_actions * RH;
  int w = 220, x = (DECK_W - w) / 2, y = (DECK_H - h) / 2;
  G->fillRoundRect(x, y, w, h, 14, C_SURFACE);
  G->drawRoundRect(x, y, w, h, 14, C_OUTLINE_VAR);
  for (int i = 0; i < _num_actions; i++) {
    int ry = y + 6 + i * RH;
    addHit(x, ry, w, RH, HIT_ACTION, i);
    if (i == _action_sel) G->fillRoundRect(x + 6, ry, w - 12, RH - 2, 8, C_SEC_CONT);
    drawText(G, FONT, x + 16, ry + 6, _actions[i] == ACT_CANCEL ? C_MUTED : C_TEXT, LABELS[_actions[i]]);
  }
}

void DeckUi::drawSettings() {
  const int top = BAR_H, bottom = DECK_H - NAV_H;
  // keep the selected row in view
  int ys[NUM_SET_ROWS], total = 0;
  for (int i = 0; i < NUM_SET_ROWS; i++) {
    ys[i] = total;
    total += SET_ROWS[i].kind == 'H' ? HDR_H : ROW_H;
  }
  int sel_y = ys[_set_sel], sel_h = ROW_H;
  if (_touch_scrolled) {
    int max_top = total - (bottom - top);
    if (_set_top > max_top) _set_top = max_top;
    if (_set_top < 0) _set_top = 0;
    if (sel_y < _set_top || sel_y + sel_h > _set_top + (bottom - top)) {   // highlight the nearest row in view
      for (int i = 0; i < NUM_SET_ROWS; i++) {
        if (SET_ROWS[i].kind == 'H' || ys[i] < _set_top) continue;
        if (ys[i] + ROW_H <= _set_top + (bottom - top)) { _set_sel = i; break; }
      }
    }
  } else {
    if (sel_y - HDR_H < _set_top) _set_top = sel_y - HDR_H;
    if (_set_top < 0) _set_top = 0;
    if (sel_y + sel_h > _set_top + (bottom - top)) _set_top = sel_y + sel_h - (bottom - top);
  }

  for (int i = 0; i < NUM_SET_ROWS; i++) {
    int y = top + ys[i] - _set_top;
    if (y + ROW_H < top || y >= bottom) continue;
    const SetRow& r = SET_ROWS[i];
    if (r.kind == 'H') {
      drawText(G, FONT_SMALL, 14, y + 6, C_PRIMARY, r.title);
      continue;
    }
    bool sel = i == _set_sel;
    addHit(0, y, DECK_W, ROW_H, HIT_SET_ROW, i);
    if (sel) {
      G->fillRect(0, y, DECK_W, ROW_H, _set_edit ? C_SEC_CONT : C_IN_BUBBLE);
      G->fillRect(0, y + 4, 3, ROW_H - 8, C_PRIMARY);
    }
    char sub[96];
    sub[0] = 0;
    switch (r.kind) {
      case 'n': snprintf(sub, sizeof(sub), "%s - what others see", _net.name()); break;
      case 'f': strcpy(sub, "Others need to hear you before they can write"); break;
      case 'r': {
        const RadioInfo i = _net.radio();
        snprintf(sub, sizeof(sub), "%.3f MHz, %g kHz, SF%d, %d dBm", i.freq_mhz, i.bw_khz, i.sf, i.power_dbm);
        break;
      }
      case 's': strcpy(sub, _ui.quiet ? "Off" : "On, for new messages"); break;
      case 'k': strcpy(sub, _ui.keep_msgs ? "On - saved here, kept after a restart" : "Off - gone after a restart"); break;
      case 'x': {
        int n = 0;
        for (int k = 0; k < DECK_MAX_MSGS; k++) if (_msgs[k].id) n++;
        snprintf(sub, sizeof(sub), "%d message%s on this device", n, n == 1 ? "" : "s");
        break;
      }
      case 't': {
        int hh = abs(_ui.tz_halfhours) / 2;
        snprintf(sub, sizeof(sub), "UTC%c%d%s, for message times", _ui.tz_halfhours < 0 ? '-' : '+', hh, (abs(_ui.tz_halfhours) % 2) ? ":30" : "");
        break;
      }
      case 'o': snprintf(sub, sizeof(sub), "%s", TIMEOUT_NAMES[_ui.timeout_idx]); break;
      case 'a': strcpy(sub, "Version, address, radio"); break;
    }
    if (sel && _set_edit) strcat(sub, "  (drag or roll, tap when done)");
    drawText(G, FONT, 14, y + 1, C_TEXT, r.title);
    char buf[72];
    ellipsize(FONT_SMALL, sub, DECK_W - 24, buf, sizeof(buf));
    drawText(G, FONT_SMALL, 14, y + 22, sel && _set_edit ? C_PRIMARY : C_MUTED, buf);
  }
  drawNav();
  drawAppBar("Settings", NULL, false, -1);   // last: rows scrolled up go under it
}

void DeckUi::drawName() {
  drawAppBar("Your name", "What others see", !_setup, -1);
  drawText(G, FONT, 14, 52, C_TEXT, _setup ? "Welcome! Pick a name to start." : "Change your name");
  drawText(G, FONT, 14, 76, C_MUTED, "Type it and press Enter.");
  int y = 112;
  G->drawRoundRect(10, y, 300, 30, 8, C_PRIMARY);
  const char* t = _compose;
  while (textWidth(FONT, t) > 280) t++;
  drawText(G, FONT, 20, y + 7, C_TEXT, t);
  if ((millis() / 500) % 2 == 0) G->drawFastVLine(20 + textWidth(FONT, t) + 1, y + 8, 15, C_PRIMARY);
  char cnt[16];
  snprintf(cnt, sizeof(cnt), "%d/%d", _compose_len, composeLimit());
  drawTextRight(G, FONT_SMALL, 306, y + 36, C_MUTED, cnt);
  // Save button (Enter does the same)
  int bw = textWidth(FONT_BOLD, "Save") + 32, bx = 310 - bw, by = y + 52;
  G->fillRoundRect(bx, by, bw, 30, 15, _compose_len ? C_PRIMARY : C_IN_BUBBLE);
  drawText(G, FONT_BOLD, bx + 16, by + 7, _compose_len ? C_ON_PRIMARY : C_OUTLINE, "Save");
  addHit(bx, by, bw, 30, HIT_YES, 0);
}

void DeckUi::drawAbout() {
  drawAppBar("About", "K.I.S.S. Messenger for Reticulum", true, -1);
  char line[80], hex[33];
  int y = BAR_H + 6;
  auto row = [&](const char* k, const char* v) {
    drawText(G, FONT_SMALL, 14, y + 4, C_MUTED, k);
    char buf[64];
    ellipsize(FONT, v, DECK_W - 104, buf, sizeof(buf));
    drawText(G, FONT, 96, y, C_TEXT, buf);
    y += 21;
  };
  auto small = [&](const char* k, const char* v) {
    drawText(G, FONT_SMALL, 14, y + 4, C_MUTED, k);
    drawText(G, FONT_SMALL, 96, y + 4, C_TEXT, v);
    y += 21;
  };
  row("Name", _net.name());
  shortAddr(_net.address(), hex, 16);
  small("Address", hex);   // all of it: others may need to type it
  row("Firmware", _net.version());
  const RadioInfo r = _net.radio();
  snprintf(line, sizeof(line), "%.3f MHz, BW%g, SF%d, CR%d", r.freq_mhz, r.bw_khz, r.sf, r.cr);
  small("Radio", line);
  const uint16_t mv = _hal.batteryMv();
  if (mv) snprintf(line, sizeof(line), "%u.%02u V", mv / 1000, (mv % 1000) / 10);
  row("Battery", mv ? line : "Unknown");
  snprintf(line, sizeof(line), "%d heard, %d chats", _num_people, _num_chats);
  row("People", line);
  row("Keyboard", _hal.keyboardPresent() ? "Connected" : "Not found");
  const uint32_t now = _net.now();
  if (now) {
    char t[8];
    int yy, mm, dd;
    formatTime(now, t, true);
    civilFromDays(localDay(now), yy, mm, dd);
    snprintf(line, sizeof(line), "%s %s %d, %s", WEEKDAYS[(localDay(now) + 4) % 7], MONTHS[mm - 1], dd, t);
  }
  row("Clock", now ? line : "Not known yet");
}

void DeckUi::drawPrompt() {
  // the screen behind, dimmed
  _screen = _prompt_return;
  if (_screen == DScreen::SETTINGS) drawSettings();
  else drawChats();
  _screen = DScreen::PROMPT;
  dimScreen(G);

  char title[96];
  const char *body, *yes_label, *no_label = "Cancel";
  if (_prompt == DPrompt::KEEP_OFF) {
    strcpy(title, "Stop keeping messages?");
    body = "All messages are cleared now, and new ones are gone after a restart. Chats stay.";
    yes_label = "Turn off";
  } else if (_prompt == DPrompt::CLEAR_MESSAGES) {
    strcpy(title, "Clear all messages?");
    body = "Every chat's messages are deleted from this device. Chats stay.";
    yes_label = "Clear";
  } else {
    snprintf(title, sizeof(title), "Remove the chat with %s?", _prompt_name);
    body = "Its messages are deleted from this device. They can still write to you.";
    yes_label = "Remove";
  }
  char tl[3][64], bl[6][64];
  int tn = wrapText(FONT_BOLD, title, 264, tl, 3);
  int bn = wrapText(FONT, body, 264, bl, 6);
  int h = 14 + tn * LINE_H + 6 + bn * LINE_H + 44;
  int x = 14, w = DECK_W - 28, y = (DECK_H - h) / 2;
  G->fillRoundRect(x, y, w, h, 16, C_SURFACE);
  G->drawRoundRect(x, y, w, h, 16, C_OUTLINE_VAR);
  int ty = y + 12;
  for (int i = 0; i < tn; i++) { drawText(G, FONT_BOLD, x + 14, ty, C_TEXT, tl[i]); ty += LINE_H; }
  ty += 6;
  for (int i = 0; i < bn; i++) { drawText(G, FONT, x + 14, ty, C_MUTED, bl[i]); ty += LINE_H; }

  // buttons, right-aligned: text button, then filled
  int by = y + h - 36;
  int yw = textWidth(FONT_BOLD, yes_label) + 28, nw = textWidth(FONT_BOLD, no_label) + 28;
  int yx = x + w - 12 - yw, nx = yx - 8 - nw;
  if (_prompt_yes) G->fillRoundRect(yx, by, yw, 28, 14, C_PRIMARY);
  else {
    G->drawRoundRect(yx, by, yw, 28, 14, C_OUTLINE);
    G->fillRoundRect(nx, by, nw, 28, 14, C_SEC_CONT);
  }
  addHit(yx, by - 4, yw, 36, HIT_YES, 0);
  addHit(nx, by - 4, nw, 36, HIT_NO, 0);
  drawText(G, FONT_BOLD, yx + 14, by + 6, _prompt_yes ? C_ON_PRIMARY : C_PRIMARY, yes_label);
  drawText(G, FONT_BOLD, nx + 14, by + 6, C_PRIMARY, no_label);
}

// The whole screen; anything closes it.
void DeckUi::drawPicture() {
  const DMsg* m = msgById(_look);
  if (!m || !m->pic) { _screen = DScreen::CHAT; drawChat(); return; }
  const DPic* p = picture(*m, true);
  if (p && p->px) { drawPixels(*p, (DECK_W - p->w) / 2, (DECK_H - p->h) / 2, 0, DECK_H); return; }
  const char* t = p ? "This picture is damaged" : "Opening the picture...";
  drawText(G, FONT, 160 - textWidth(FONT, t) / 2, 110, C_MUTED, t);
}

// Choosing an emoji: the quick row, and below it all there are.
void DeckUi::drawReact() {
  const DMsg* m = msgById(_look);
  if (!m || m->chat < 0 || !canReact(*m)) { _screen = DScreen::CHAT; drawChat(); return; }
  char one[48], shown[48];
  kissSnippet(m->text[0] ? m->text : m->pic ? "picture" : "", one, sizeof(one), 30);
  toAscii(shown, one, sizeof(shown));
  drawAppBar("React", shown, true, -1);
  auto cell = [&](int x, int y, int w, int h, int e, bool on) {
    if (on) { G->fillRoundRect(x + 1, y, w - 2, h, 8, C_SEC_CONT); G->drawRoundRect(x + 1, y, w - 2, h, 8, C_PRIMARY); }
    drawEmoji(G, x + (w - DECK_EMOJI_PX) / 2, y + (h - DECK_EMOJI_PX) / 2, e);
  };
  const int qw = DECK_W / DECK_QUICK;
  for (int i = 0; i < DECK_QUICK; i++) cell(i * qw, BAR_H + 4, qw, 30, _emo_quick[i], _emo_sel == i);
  addHit(0, BAR_H, qw * DECK_QUICK, EMO_TOP - BAR_H - 2, HIT_EMOJI, 0);
  G->drawFastHLine(8, EMO_TOP - 3, DECK_W - 16, C_OUTLINE_VAR);

  const int rows = (DECK_EMOJI_IMAGES + EMO_COLS - 1) / EMO_COLS, sel = _emo_sel < DECK_QUICK ? 0 : (_emo_sel - DECK_QUICK) / EMO_COLS;
  if (!_touch_scrolled) {
    if (sel < _emo_top) _emo_top = sel;
    if (sel >= _emo_top + EMO_ROWS) _emo_top = sel - EMO_ROWS + 1;
  }
  if (_emo_top > rows - EMO_ROWS) _emo_top = rows - EMO_ROWS;
  if (_emo_top < 0) _emo_top = 0;
  for (int i = _emo_top * EMO_COLS; i < DECK_EMOJI_IMAGES && i < (_emo_top + EMO_ROWS) * EMO_COLS; i++)
    cell(i % EMO_COLS * EMO_W, EMO_TOP + (i / EMO_COLS - _emo_top) * EMO_H, EMO_W, EMO_H, gridEmoji(i), _emo_sel == DECK_QUICK + i);
  addHit(0, EMO_TOP, EMO_COLS * EMO_W, EMO_ROWS * EMO_H, HIT_EMOJI, 1);
  // where in the list this is
  const int track = EMO_ROWS * EMO_H, bar = track * EMO_ROWS / rows;
  G->fillRect(DECK_W - 2, EMO_TOP + (track - bar) * _emo_top / (rows - EMO_ROWS), 2, bar, C_OUTLINE);
}

// Everything known about a message, or about the person of the open chat.
void DeckUi::drawDetails() {
  const DMsg* m = _look ? msgById(_look) : NULL;
  if ((_look && !m) || _chat < 0) { _screen = DScreen::CHAT; drawChat(); return; }
  drawAppBar(m ? "Message details" : _chats[_chat].name, m ? _chats[_chat].name : "Details", true, m ? -1 : _chat);
  int y = BAR_H + 8;
  char v[96];
  auto row = [&](const char* k, const char* value) {
    if (!*value) return;
    drawText(G, FONT_SMALL, 14, y, C_MUTED, k);
    drawText(G, FONT_SMALL, 110, y, C_TEXT, value);
    y += 17;
  };
  auto num = [&](const char* k, int n) { if (n) { snprintf(v, sizeof(v), "%d", n); row(k, v); } };
  auto when = [&](const char* k, uint32_t ts) {
    if (!ts) return;
    char t[16], d[16];
    formatTime(ts, t, true); formatTime(ts, d, false);
    snprintf(v, sizeof(v), "%s, %s", d, t);
    row(k, v);
  };
  auto signal = [&](const Signal& s, bool receipt) {
    if (s.ok) {
      snprintf(v, sizeof(v), "%d dBm", (int)lroundf(s.rssi)); row(receipt ? "Receipt RSSI" : "RSSI", v);
      snprintf(v, sizeof(v), "%.1f dB", s.snr); row(receipt ? "Receipt SNR" : "SNR", v);
    }
    num(receipt ? "Receipt mesh" : "Mesh hops", s.mesh_hops);
    num(receipt ? "Receipt hops" : "Hops", s.hops);
  };
  if (!m) {
    Person p;
    memset(&p, 0, sizeof(p));
    for (int i = 0; i < _net.contactCount(); i++) if (_net.contact(i, p) && !memcmp(p.addr, _chats[_chat].addr, MSGR_ADDR)) break;
    char hex[33];
    shortAddr(_chats[_chat].addr, hex, 16);
    row("Address", hex);
    if (p.heard_ms) agoText(p.heard_ms, v, sizeof(v)); else strcpy(v, "not since the start");
    row("Last announce", v);
    if (!p.signal.hops) p.signal.hops = p.hops;
    signal(p.signal, false);
    int in = 0, out = 0, seen = 0;
    for (int i = 0; i < DECK_MAX_MSGS; i++) if (_msgs[i].id && _msgs[i].chat == _chat) { if (_msgs[i].status == MSG_IN) in++; else { out++; seen += _msgs[i].status == MSG_OUT_DELIVERED; } }
    snprintf(v, sizeof(v), "%d received, %d sent, %d delivered", in, out, seen);
    row("Messages", v);
    return;
  }
  const bool in = m->status == MSG_IN;
  when(in ? "Received" : "Sent", m->ts);
  if (in) {
    when("Written", m->written);
    row("Came as", m->link ? "over a link" : "single packet");
    row("Signature", m->unverified ? "NOT verified: sender's key unknown" : "verified");
  } else {
    row("Status", m->status == MSG_OUT_DELIVERED ? "delivered" : m->status == MSG_OUT_FAILED ? "not delivered" : "on its way");
    num("Attempts", m->attempt);
  }
  signal(m->sig, !in);
  if (m->pic) { snprintf(v, sizeof(v), "%d x %d, %u KB", m->pic_w, m->pic_h, (unsigned)((m->pic_len + 1023) / 1024)); row("Picture", v); }
  snprintf(v, sizeof(v), "%u characters", (unsigned)strlen(m->text));
  row("Text", v);
  char hex[17];
  shortAddr(m->mid, hex, 8);
  row("Id", hex);
}

// Something large on its way to us: nobody can say from whom before it is whole.
void DeckUi::drawTransfer() {
  if (!_rx_total || _screen == DScreen::PICTURE) return;
  G->fillRect(0, BAR_H, DECK_W, RX_H, C_IN_BUBBLE);
  G->fillRect(0, BAR_H, (int)((uint64_t)_rx_done * DECK_W / _rx_total), RX_H, C_OUT_BUBBLE);
  char t[48];
  snprintf(t, sizeof(t), "Receiving: %u of %u KB", (unsigned)((_rx_done + 512) / 1024), (unsigned)((_rx_total + 1023) / 1024));
  drawText(G, FONT_SMALL, 8, BAR_H + 3, C_TEXT, t);
}

void DeckUi::drawToast() {
  if (!_alert_until || (long)(millis() - _alert_until) >= 0) return;
  char lines[2][64];
  int n = wrapText(FONT_SMALL, _alert, 270, lines, 2);
  int w = 0;
  for (int i = 0; i < n; i++) { int lw = textWidth(FONT_SMALL, lines[i]); if (lw > w) w = lw; }
  w += 24;
  int h = 10 + n * 11;
  int x = (DECK_W - w) / 2, y = DECK_H - COMPOSE_H - h - 8;
  G->fillRoundRect(x, y, w, h, h / 2 < 12 ? h / 2 : 12, C_TEXT);
  for (int i = 0; i < n; i++) drawText(G, FONT_SMALL, x + 12, y + 6 + i * 11, C_BG, lines[i]);
}

void DeckUi::render() {
  if (G == NULL) return;
  G->fillScreen(C_BG);
  _num_hits = 0;
  switch (_screen) {
    case DScreen::CHATS:    drawChats(); break;
    case DScreen::PEOPLE:   drawPeople(); break;
    case DScreen::SETTINGS: drawSettings(); break;
    case DScreen::CHAT:     drawChat(); break;
    case DScreen::ACTIONS:  drawActions(); break;
    case DScreen::NAME:     drawName(); break;
    case DScreen::ABOUT:    drawAbout(); break;
    case DScreen::PROMPT:   drawPrompt(); break;
    case DScreen::PICTURE:  drawPicture(); break;
    case DScreen::DETAILS:  drawDetails(); break;
    case DScreen::REACT:    drawReact(); break;
  }
  drawTransfer();
  drawToast();
  _hal.push();
}

// ---------------------------------------------------------------- loop

void DeckUi::loop() {
  const unsigned long now = millis();
  _net.loop();

  // names can change, and people appear
  if (_screen != DScreen::PROMPT && _screen != DScreen::ACTIONS && (long)(now - _next_rebuild) >= 0) {
    _next_rebuild = now + 3000;
    const bool was = _dirty;
    rebuildChats();
    _dirty = was || _screen == DScreen::PEOPLE;
  }
  if (_store_dirty && (long)(now - _store_due) >= 0) saveMessages();
  if (_alert_until && (long)(now - _alert_until) >= 0) { _alert_until = 0; _dirty = true; }

  picStep();

  if (!_hal.screenOn()) return;
  if (timeoutMillis() && (long)(now - _auto_off) >= 0) { _hal.setScreen(false); return; }
  if (_dirty || (long)(now - _next_refresh) >= 0) {
    _dirty = false;
    render();
    // the compose cursor blinks while typing; otherwise just keep the clock fresh
    const bool typing = (_screen == DScreen::CHAT && _compose_len > 0) || _screen == DScreen::NAME;
    _next_refresh = now + (typing ? 500 : 15000);
  }
}
