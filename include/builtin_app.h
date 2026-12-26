#pragma once

// An app that lives on the node itself and talks Reticulum: today the T-Deck's messenger (deck/).
// It takes the place of the app on USB or Bluetooth. Only builds with -DAGN_APP have it; all calls
// come from the main loop's task.

#include <stddef.h>
#include <stdint.h>

namespace builtin_app {
struct Setup {
  void (*send)(const uint8_t* pkt, uint16_t n);   // one whole Reticulum packet into the mesh
  const char* version;
  uint32_t freq_hz, bw_hz;
  uint8_t sf, cr;
  int8_t power_dbm;
};
void begin(const Setup& s);                       // the radio is up: it shares the screen's SPI wires
struct Radio { float rssi, snr; bool ok; uint8_t hops; };   // of the frame that brought it; hops through the mesh, 0 = unknown
void receive(const uint8_t* pkt, uint16_t n, const Radio& r);   // only copies: called while a frame is being handled
void loop();
}
