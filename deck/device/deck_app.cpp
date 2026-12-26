// The T-Deck messenger on the node itself: screens, LXMF and the mesh in one loop.

#include <Arduino.h>
#include <bootloader_random.h>
#include "../../include/builtin_app.h"
#include "lxmf_node.h"        // by name, so that PlatformIO builds the library
#include "monocypher.h"
#include "../net/LxmfMessenger.h"
#include "../ui/DeckUi.h"
#include "DeckDevice.h"
#include "DeckInput.h"
#include "DeckTouch.h"

#define PIN_SDA 18
#define PIN_SCL 8

volatile int16_t DeckInput::_edges[4] = { 0, 0, 0, 0 };
void IRAM_ATTR DeckInput::isrUp()    { _edges[0]++; }
void IRAM_ATTR DeckInput::isrDown()  { _edges[1]++; }
void IRAM_ATTR DeckInput::isrLeft()  { _edges[2]++; }
void IRAM_ATTR DeckInput::isrRight() { _edges[3]++; }

static DeckDevice device(SPI, "deck");
static DeckInput  input;
static DeckTouch  touch;

struct MeshHost : lxmf::Host {
  void (*out)(const uint8_t*, uint16_t) = nullptr;
  uint8_t  key[32];
  uint32_t drawn = 0;

  // The chip's random numbers are only sure to be random while Wi-Fi or Bluetooth is on, or in this
  // mode, which the battery reading cannot share. So: collect once, and stretch it with BLAKE2b.
  void seed() {
    uint8_t raw[64];
    bootloader_random_enable();
    esp_fill_random(raw, sizeof raw);
    bootloader_random_disable();
    crypto_blake2b(key, sizeof key, raw, sizeof raw);
    crypto_wipe(raw, sizeof raw);
  }
  bool send(const uint8_t* pkt, size_t n) override { out(pkt, (uint16_t)n); return true; }
  void random(uint8_t* p, size_t n) override {
    uint8_t block[64], in[12];
    while (n) {
      const uint32_t more[2] = { esp_random(), micros() };
      drawn++;
      memcpy(in, &drawn, 4); memcpy(in + 4, more, 8);
      crypto_blake2b_keyed(block, sizeof block, key, sizeof key, in, sizeof in);
      memcpy(key, block, 32);                         // what was handed out cannot be worked out later
      const size_t k = n < 32 ? n : 32;
      memcpy(p, block + 32, k); p += k; n -= k;
    }
    crypto_wipe(block, sizeof block);
  }
  size_t load(const char* f, uint8_t* p, size_t cap) override { return device.load(f, p, cap); }
  bool   save(const char* f, const uint8_t* p, size_t n) override { return device.save(f, p, n); }
  uint8_t* grab(size_t n) override { return (uint8_t*)ps_malloc(n); }
  void     drop(uint8_t* p) override { free(p); }
};

static MeshHost       host;
static uint32_t       now_ms() { return millis(); }
static LxmfMessenger* net;
static DeckUi*        ui;

// Packets wait here until the loop gets to them: answering one from inside the frame handling would
// send while the mesh code is still at work on the frame.
static const uint8_t  QUEUE = 16;
static const uint16_t MTU   = 500;                    // Reticulum's largest packet
static struct { uint16_t n; lxmf::Rx rx; uint8_t d[MTU]; } queue[QUEUE];
static uint8_t  q_head = 0, q_count = 0;
static uint32_t q_lost = 0, q_seen = 0;

namespace builtin_app {

void begin(const Setup& s) {
  Wire.begin(PIN_SDA, PIN_SCL);
  if (!device.begin()) { Serial.println("[deck] no memory for the screen: PSRAM not found"); return; }
  host.out = s.send;
  host.seed();
  static LxmfMessenger the_net(host, now_ms, s.version);
  static DeckUi the_ui(device, the_net);
  net = &the_net;
  net->radio_info = { s.freq_hz / 1e6f, s.bw_hz / 1e3f, s.sf, s.cr, s.power_dbm };
  input.begin(Wire);
  touch.begin(Wire);
  the_ui.begin();
  ui = &the_ui;
}

void receive(const uint8_t* pkt, uint16_t n, const Radio& r) {
  if (!ui) return;
  if (n > MTU || q_count == QUEUE) { q_lost++; return; }
  auto& e = queue[(q_head + q_count++) % QUEUE];
  e.n = n; e.rx = { r.rssi, r.snr, r.ok, r.hops, 0 }; memcpy(e.d, pkt, n);
}

void loop() {
  if (!ui) return;
  if (q_count) {                                      // one per round: a signature check takes a while
    auto& e = queue[q_head];
    net->receive(e.d, e.n, e.rx);
    q_head = (q_head + 1) % QUEUE; q_count--; q_seen++;
  }
  static uint32_t look = 0;
  if (millis() - look >= 4) {                         // keyboard and touch are asked over a slow bus
    look = millis();
    const int key = input.read();
    if (key > 0) ui->key(key);
    switch (touch.read()) {
      case TOUCH_TAP:  ui->tap(touch.x, touch.y); break;
      case TOUCH_DRAG: ui->drag(touch.dy); break;
      default: break;
    }
    device.keyboard = input.keyboardPresent();
  }
  ui->loop();
  device.loop();

  static uint32_t next = 0, slowest = 0, last = 0;
  if (last && millis() - last > slowest) slowest = millis() - last;
  last = millis();
  if ((int32_t)(millis() - next) >= 0) {
    next = millis() + 10000;
    char a[33]; for (int i = 0; i < 16; i++) snprintf(a + 2 * i, 3, "%02x", net->address()[i]);
    Serial.printf("[deck] lxmf=%s ready=%d heard=%d contacts=%d links=%d pkts=%lu lost=%lu loop=%lums stack=%u heap=%u psram=%u\n", a,
                  net->node.ready(), net->heardCount(), net->contactCount(), net->node.links(), (unsigned long)q_seen, (unsigned long)q_lost,
                  (unsigned long)slowest, (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
    slowest = 0;
  }
}

}
