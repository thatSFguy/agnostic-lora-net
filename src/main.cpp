// main.cpp — RLM node firmware.
//
// Each node beacons periodically; every beacon carries the node's announce
// (neighbour reports + distance-vector table), and every received frame's RSSI/SNR
// feeds the portable routing core (lib/mesh). Nodes build a live per-direction
// neighbour/route table over the air; DATA packets are delivered, forwarded toward
// next_hop(), or dropped (dedup / TTL / no-route) by the relay engine, with
// hop-by-hop ARQ and application-layer SAR on top.
//
// Northbound, a host can drive the mesh as an opaque transport: a USB serial console
// + a binary HDLC `tunnel` (used by the Reticulum interface), and — with -DAGN_BLE —
// a PIN-paired BLE Nordic UART Service that tunnels app frames in/out (Req 1: BLE +
// LoRa coexist because the radio core never blocks). The routing/codec/relay/ARQ/SAR
// logic is unit-tested host-side (test/*).

#include <Arduino.h>
#include "board_config.h"
#include "packet.h"
#include "radio_hal.h"
#include "router.h"
#include "link_metric.h"
#include "announce_codec.h"
#include "forwarder.h"
#include "link_arq.h"
#include "rf_input.h"
#include "telemetry.h"
#include "kiss.h"
#include "kiss_pause.h"
#include "screen.h"
#include "rnode.h"
#include "rns_edge.h"
#include "rns_fanout.h"
#include "rns_targets.h"
#include "rns_replay.h"
#include "sar_pool.h"
#include "sar_out.h"
#include "control.h"
#include "sar.h"
#include "locator_dir.h"
#include "version_stats.h"
#include "node_table.h"            // nid_from_pubkey for the self-certifying node id
#include "monocypher.h"            // node keypair: keygen + (later) announce signing
#include "monocypher-ed25519.h"
// Persistent config (radio PHY + BLE) lives in LittleFS on internal flash — always
// compiled in (radio config is not BLE-specific). fs_compat.h gives us the same
// InternalFS/File surface on nRF52 (Adafruit LittleFS) and ESP32 (core LittleFS).
#include "fs_compat.h"
#include "ble_name.h"
#include "boot_ids.h"
#include "fwxfer.h"
#ifdef AGN_APP
#include "builtin_app.h"
#endif
#ifdef AGN_BLE
#include "ble_compat.h"    // Bluefruit on nRF52; the same calls on NimBLE for the ESP32-S3
#endif

#ifndef AGN_FW_VERSION
#  define AGN_FW_VERSION "dev"
#endif
#ifndef AGN_NODE_ID
#  define AGN_NODE_ID 0
#endif
// Build stamp so a board can always be matched to the firmware it runs (printed in the
// boot banner and by `info` — there was previously no way to tell builds apart).
static const char FW_BUILD[] = __DATE__ " " __TIME__;

// The core's USB-CDC write() BLOCKS FOREVER if a host holds DTR but stops draining:
// Adafruit_USBD_CDC::write spins `while (remain && tud_cdc_n_connected())` once the
// 256-byte FIFO fills. One stale host session (browser tab that never closed the port,
// half-dead monitor) then wedges the ENTIRE loop — LoRa included — within ~2 heartbeats,
// and the node looks dead until reboot. A mesh node must never hang on console output,
// so every print drops instead of blocking when the FIFO can't take it. Defined BEFORE
// the #define below so its internals reach the real CDC object.
class NonBlockingUSB : public Stream {
public:
#if defined(AGN_USB_UART)
    // A real serial line at a fixed speed: buffers large enough for a Reticulum frame while the
    // loop is busy, and for a few console lines without waiting.
    void begin(uint32_t baud)        { Serial.setRxBufferSize(2048); Serial.setTxBufferSize(2048); Serial.begin(baud); }
#elif defined(ESP32)
    // Native USB: the core keeps 256 bytes and silently drops what follows while the loop is
    // busy. That cut every `fwsend` line (425 characters) and long Reticulum frames.
    void begin(uint32_t baud)        { Serial.setRxBufferSize(2048); Serial.begin(baud); }
#else
    void begin(uint32_t baud)        { Serial.begin(baud); }
#endif
    int  available()        override { return Serial.available(); }
    int  read()             override { return Serial.read(); }
    int  peek()             override { return Serial.peek(); }
    void flush()            override { Serial.flush(); }
    int  availableForWrite()override { return Serial.availableForWrite(); }
    size_t write(uint8_t c) override { return write(&c, 1); }
    // Chunk through the 256-byte FIFO so frames bigger than it still go out whole to a
    // draining host; if the FIFO stays full ~20 ms the host is stalled -> latch and drop
    // everything (cheaply) until it drains again. Claim n so callers never retry-loop.
    size_t write(const uint8_t* b, size_t n) override { return quiet ? n : write_raw(b, n); }
    // KISS/RNode mode sets `quiet`: console text is dropped so only KISS frames (sent
    // with write_raw) reach the host. RNS's RNodeInterface parses any bytes that follow
    // a command reply as a new command, so a stray log line could corrupt its state.
    bool quiet = false;
    size_t write_raw(const uint8_t* b, size_t n) {
        size_t sent = 0; uint32_t stall0 = 0;
        if (stalled) {
            if (Serial.availableForWrite() < 64) return n;     // still backed up -> drop fast
            stalled = false;                                   // host is draining again
        }
        while (sent < n) {
            int avail = Serial.availableForWrite();
            if (avail > 0) {
                size_t k = n - sent; if (k > (size_t)avail) k = (size_t)avail;
                Serial.write(b + sent, k);                     // fits the FIFO: returns at once
                sent += k; stall0 = 0;
            } else {
                if (!(bool)Serial) break;                      // host gone -> drop the rest
                if (!stall0) stall0 = millis();
                else if (millis() - stall0 > 20) { stalled = true; break; }
                yield();                                       // let the USB task drain
            }
        }
        return n;
    }
    using Print::write;
    operator bool()                  { return (bool)Serial; }
private:
    bool stalled = false;
};
static NonBlockingUSB usb_serial;
#define Serial usb_serial   // all of main.cpp's console/tunnel I/O goes through the guard

// Enter sends CR alone in most terminal programs (screen, picocom, minicom, PuTTY), LF or CR LF in
// others: either ends a line, and the empty line between CR and LF is nothing.
static inline bool line_end(uint8_t c) { return c == '\r' || c == '\n'; }

static RadioHal        radio;
static node_id_t       my_id;
static mesh::Router*   router    = nullptr;  // constructed in setup() once my_id is known
static mesh::Forwarder* forwarder = nullptr;
static mesh::LinkArq   arq;                  // hop-by-hop ACK + retry
static mesh::VersionStats ver_stats;         // frames dropped for wrong proto major (Task 2)
static uint32_t        next_arq_ms = 0;
static const uint32_t  ARQ_TICK_MS = 250;    // how often to check for retransmits
static uint16_t        beacon_seq     = 0;
static uint16_t        data_seq       = 0;
static uint32_t        next_beacon_ms = 0;
static uint32_t        next_tick_ms   = 0;
static uint32_t        boot_ms        = 0;
static uint32_t        led_off_ms     = 0;   // heartbeat-wink off deadline
// LED polarity differs per board (XIAO is active-LOW, LED_STATE_ON=0; RAK/promicro
// active-HIGH). Respect it, or the v0.7.2 wink inverts to "mostly on" — solid + a
// power drain, the opposite of the diet (observed on XIAO).
#ifndef LED_STATE_ON
#define LED_STATE_ON 1
#endif
#ifdef LED_BUILTIN
static inline void led_on()  { digitalWrite(LED_BUILTIN, LED_STATE_ON); }
static inline void led_off() { digitalWrite(LED_BUILTIN, !LED_STATE_ON); }
#endif

#ifdef AGN_SCREEN
static Screen screen;
#endif

// --- SAR file transfer state (the "app" riding on the backbone) ---
static uint8_t   sar_buf[mesh::SAR_MAX_FILE];   // outbound load buffer
static uint32_t  sar_len      = 0;              // bytes loaded
static uint32_t  sar_crc      = 0;              // expected CRC of the load
static uint16_t  sar_xfer_id  = 0;              // increments per transfer (file or app packet)
static uint16_t  sar_file_xid = 0;              // transfer id of the console file send in sar_buf
static bool      sar_tx_active = false;
static node_id_t sar_tx_dst   = {};
static uint16_t  sar_tx_idx   = 0;
static uint16_t  sar_tx_count = 0;
static mesh::SarReassembler sar_rx;             // inbound reassembly (one transfer, up to 8 kB)
static mesh::SarPool        sar_pool;           // inbound app packets (<= 512 B), several senders at once
static mesh::SarOut         sar_out;            // outbound app packets needing SAR, several at once
static void sar_pool_rx(node_id_t src, const uint8_t* pay, uint16_t plen);   // fwd decl
static uint32_t  sar_quiet_until = 0;           // suppress our beacons during a transfer
// Tunnel mode: USB serial becomes a binary HDLC pipe carrying [u32 node][payload],
// so a host bridge (e.g. a Reticulum interface) can push/pull opaque app packets
// through the mesh. Enabled by the `tunnel` console command.
static bool      tunnel_mode = false;
// Beacon RX/TX console lines: invaluable on the bench, noise on a gateway feeding
// the map app (4 nodes = a line every ~2 s). Runtime-toggled; the map app sends
// `trace off` on connect.
static bool      trace_beacons = true;
// KISS TNC mode (lib/mesh/kiss.h): the USB console speaks standard KISS framing so
// stock packet software (Reticulum KISSInterface, etc.) can use the node as a plain
// TNC. USB console text is silenced while in KISS mode (NonBlockingUSB::quiet).
// TNC. KISS carries no destination, so data frames are pinned to kiss_dst
// (`kiss <node8hex>`, persisted — the node boots straight into TNC mode). BLE keeps
// the normal console/tunnel, so a KISS node stays manageable over BLE.
static bool      kiss_mode = false;
static mesh::KissPause kiss_pause;   // kiss_mode is off, but only while a USB host uses the console
static node_id_t kiss_dst  = {};
static mesh::KissDecoder kiss_rx;
// RNode host protocol on the same USB KISS link (lib/mesh/rnode.h): answers rnsd's
// RNodeInterface handshake; radio parameters are echoed shadows, never applied.
static mesh::RNodeResponder new_rnode() {
#if defined(ESP32)
    return mesh::RNodeResponder(mesh::RN_PLATFORM_ESP32, mesh::RN_MCU_ESP32);
#else
    return mesh::RNodeResponder();
#endif
}
static mesh::RNodeResponder rnode = new_rnode();
#ifdef AGN_BLE
// A second RNode session for a host on the BLE UART (Sideband, Columba, rnsd with
// port = ble://). Its radio is "on" only between the host's handshake and its disconnect.
static mesh::RNodeResponder rnode_ble = new_rnode();
#endif
// `kiss auto`: no pinned destination (kiss_dst stays zero). The node reads each RNS
// packet's header and routes it itself (lib/mesh/rns_edge.h): unicast to the node a
// destination was learned from, link traffic pinned to the LINKREQUEST's node, proofs
// back along the reverse route. Announces and PLAIN packets fan out by unicast, see below.
static mesh::RnsEdge  rns_edge;
// Fan-out (announces, PLAIN/GROUP) is held and released under an airtime budget; the
// latest announce per destination is kept to replay to a host that connects later.
static mesh::RnsFanout rns_fanout;
static mesh::RnsTargets rns_targets;                      // who gets a copy
static uint32_t rns_fanout_copies = 0;
static mesh::RnsReplay rns_replay;
static uint32_t rns_replay_count = 0;                     // announces replayed to hosts
static const uint16_t RNS_FANOUT_SHARE_PERMILLE = 20;      // 2 % of airtime
static const uint32_t RNS_FANOUT_BURST_MS       = 5000;    // most credit that can be saved up
// Credit after a start: the first packet goes to every node (no host is known yet), about a
// second each for an announce. With only the burst, that left minutes of debt, and the next
// announce waited it out while nobody could send to this node's host.
static const uint32_t RNS_FANOUT_START_MS       = 20000;
#ifdef AGN_APP
static inline bool kiss_auto() { return true; }            // the built-in app is always there
#else
static inline bool kiss_auto() { return kiss_mode && kiss_dst.is_zero(); }
#endif
static const char     KISS_PATH[]  = "/agn_kiss.cfg";
static const uint32_t KISS_MAGIC   = 0x534B4741;   // "AGKS"
struct __attribute__((packed)) KissStore { uint32_t magic; node_id_t dst; uint8_t enabled; };
static const uint8_t HDLC_FLAG = 0x7E, HDLC_ESC = 0x7D, HDLC_ESC_MASK = 0x20;
// Host-tunnel frame envelope (host<->node), TYPED + LENGTH-PREFIXED so the address can
// widen (4-byte locator today -> 16-byte node-pubkey hash later, identity-vs-locator §6)
// with no flag day, and an identity-addressed mode can be added as a type, not a rewrite:
//   frame body := [u8 addr_type][u8 addr_len][addr bytes…][payload…]
static const uint8_t TUN_ADDR_LOCATOR  = 0x01;   // addr = node-id locator (the only live type)
static const uint8_t TUN_ADDR_IDENTITY = 0x02;   // reserved: resolve-and-forward (deferred)
// Max payload delivered mesh->host in one tunnel frame. Must exceed the largest single
// RNS packet (interface HW_MTU = 500); an LXMF announce is ~213B, and capping host
// delivery at MAX_PAYLOAD(200) TRUNCATED it -> RNS rejected the broken announce.
static const uint16_t TUN_HOST_MAX     = 768;
static void tunnel_emit(node_id_t src, const uint8_t* payload, uint16_t plen);  // fwd decl
static void kiss_host_write(const uint8_t* payload, uint16_t plen, bool ble, const mesh::RxSignal& sig);   // fwd decl
static mesh::RxSignal rx_sig;           // signal of the frame on_rx() is handling; ok = false outside it
static uint32_t tun_dropped = 0;        // host packets refused because the send slots were full or too big
static void host_write(const uint8_t* d, uint16_t n);                             // fwd decl
#ifdef AGN_BLE
static void ble_rename();                                                         // fwd decl
#else
static inline void ble_rename() {}
#endif
static void rns_host_send(const uint8_t* p, uint16_t n);                          // fwd decl
static void tunnel_rx_frame(const uint8_t* f, uint16_t n);                       // fwd decl
static void tunnel_send(node_id_t dst, const uint8_t* payload, uint16_t plen);   // fwd decl

// The console (rf/ble/info/help/…) can be driven over USB serial OR, when a paired
// client is connected, over the BLE NUS — so a node can be reconfigured in the field
// over BLE (the retune-rescue path of docs/remote-config.md). Command *output* follows
// the source: g_con points at whichever transport the current command arrived on.
// handle_command()/print_info()/rf_print() locally shadow `Serial` with *g_con so all
// their prints route there; console_exec() sets/restores it per line.
static Print* g_con = &Serial;
static void handle_command(char* line);            // fwd decl (console dispatcher)
static void console_exec(char* line, Print* out);  // fwd decl (run one line, route output)

// --- persistent radio PHY config (freq/BW/SF/CR/power/sync/preamble) ------------
// Stored in LittleFS, separate from the BLE config. `rf_work` is the staging copy
// the console edits; `rf apply` commits it to the radio + flash. Save-if-dirty
// (read-back + byte-compare) avoids churning nRF52 flash.
// These same fields are what the future authenticated remote-config control plane
// will set over LoRa (see docs/remote-config.md).
static const char     RF_PATH[]  = "/agn_rf.cfg";
static const uint32_t RF_MAGIC   = 0x46524741;   // "AGRF"
static RadioCfg       rf_work;                   // staged edits (committed by `rf apply`)
struct __attribute__((packed)) RfStore { uint32_t magic; RadioCfg cfg; };

// Every persisted record goes through here. Flash is written only when the record differs
// from what is stored, so a repeated command (or a save at boot) costs no erase cycles.
static void store_save(const char* path, const void* want, uint16_t n) {
    static uint8_t cur[104];   // the largest record (the node key) is 100 bytes
    if (n <= sizeof(cur)) {
        File r(InternalFS);
        if (r.open(path, FILE_O_READ)) {
            int got = r.read((void*)cur, n);
            r.close();
            if (got == (int)n && memcmp(cur, want, n) == 0) return;
        }
    }
    InternalFS.remove(path);
    File f(InternalFS);
    if (f.open(path, FILE_O_WRITE)) { f.write((const uint8_t*)want, n); f.close(); }
}


static bool rf_read(RadioCfg& out) {
    RfStore rec;
    File f(InternalFS);
    if (!f.open(RF_PATH, FILE_O_READ)) return false;
    int n = f.read((void*)&rec, sizeof(rec));
    f.close();
    if (n != (int)sizeof(rec) || rec.magic != RF_MAGIC) return false;
    out = rec.cfg;
    return true;
}

// The carrier correction of a radio on a plain crystal. Written when it moved, at most hourly.
static const char     TRIM_PATH[] = "/agn_trim.cfg";
static const uint32_t TRIM_MAGIC  = 0x54464741;   // "AGFT"
struct __attribute__((packed)) TrimStore { uint32_t magic; int32_t hz; };
static void trim_load() {
    TrimStore rec;
    File f(InternalFS);
    if (!f.open(TRIM_PATH, FILE_O_READ)) return;
    int n = f.read((void*)&rec, sizeof(rec));
    f.close();
    if (n == (int)sizeof(rec) && rec.magic == TRIM_MAGIC) radio.set_trim_hz(rec.hz);
}
static void trim_tick() {
    static int32_t saved = radio.trim_known_hz(); static uint32_t next_ms = 0;
    if (radio.trim_known_hz() == saved || (int32_t)(millis() - next_ms) < 0) return;
    next_ms = millis() + 3600000; saved = radio.trim_known_hz();
    TrimStore want; want.magic = TRIM_MAGIC; want.hz = saved;
    store_save(TRIM_PATH, &want, sizeof(want));
    char l[64]; snprintf(l, sizeof(l), "[rf] crystal correction %ld Hz", (long)saved); Serial.println(l);
}

static void rf_save(const RadioCfg& c) {
    RfStore want; want.magic = RF_MAGIC; want.cfg = c;
    store_save(RF_PATH, &want, sizeof(want));
}

// --- battery sense (solar telemetry) ----------------------------------------
// Per-board VBAT pin and scale: mV per ADC count on nRF52 (3600 mV / 4096 x the divider), mV per
// calibrated mV on ESP32. The factors are MeshCore's for the same board. A board whose resistors
// vary has none and reports no battery until it is calibrated against a meter (`batt cal
// <measured_mV>`), which also overrides the factor on every other board. One point is enough:
// a resistive divider is linear through zero.
#if defined(AGN_BOARD_SEEED_XIAOWIO_NRF52840)
  #define AGN_VBAT_PIN PIN_VBAT
  #define AGN_VBAT_EN  VBAT_ENABLE        // LOW connects the divider; kept LOW (see batt_raw)
  #define AGN_VBAT_MV_SCALE 2.6367f       // 1M + 510k: x 3.0
#elif defined(AGN_BOARD_SEEED_WIOTRACKERL1_NRF52840)
  #define AGN_VBAT_PIN PIN_VBAT           // D16 (P0.31, AIN7); 10k/20k divider (2:1)
  #define AGN_VBAT_EN  BAT_READ           // BAT_CTL (P0.04): drive HIGH to connect
  #define AGN_VBAT_EN_ON HIGH
  #define AGN_VBAT_SETTLE_US 5000         // 100 nF filter cap across the divider
  #define AGN_VBAT_MV_SCALE 1.7578f       // x 2.0
#elif defined(AGN_BOARD_RAK_4631_NRF52840) || defined(AGN_BOARD_RAK_3401_NRF52840)
  #define AGN_VBAT_PIN PIN_A0             // WisBlock base routes VBAT/divider to A0
  #define AGN_VBAT_MV_SCALE 1.5040f       // 1M + 1.5M, x 1.711 with RAK's correction for the load
#elif defined(AGN_BOARD_SEEED_T1000E_NRF52840)
  #define AGN_VBAT_PIN PIN_A0             // on the sensor supply, which the variant leaves on
  #define AGN_VBAT_MV_SCALE 1.7578f       // x 2.0
#elif defined(AGN_BOARD_SEEED_SOLAR_NRF52840)
  #define AGN_VBAT_PIN PIN_VBAT
  #define AGN_VBAT_MV_SCALE 2.6367f       // x 3.0
#elif defined(AGN_BOARD_HELTEC_T114_NRF52840)
  #define AGN_VBAT_PIN 4                  // P0.04 (AIN2): 4.9:1 divider
  #define AGN_VBAT_EN  6                  // drive HIGH to connect the divider
  #define AGN_VBAT_EN_ON HIGH
  #define AGN_VBAT_SETTLE_US 10000        // MeshCore waits 10 ms
  #define AGN_VBAT_MV_SCALE 4.3066f       // 3600 mV / 4096 x 4.9, so usable without `batt cal`
#elif defined(AGN_BOARD_GENERIC_PROMICRO_NRF52840)
  #define AGN_VBAT_PIN BATTERY_PIN        // faketec variant names it BATTERY_PIN (17)
  // No factor: two boards measured 1.35 and 1.38, MeshCore assumes 1.82. Needs `batt cal`.
#elif defined(AGN_BOARD_HELTEC_V3_ESP32S3)
  #define AGN_VBAT_PIN 1                  // 390k/100k divider
  #define AGN_VBAT_EN  37
  #define AGN_VBAT_EN_AUTO                // on-level differs by board revision (V3.2 inverted it)
  #define AGN_VBAT_SETTLE_US 10000        // high-resistance divider
  #define AGN_VBAT_MV_SCALE 5.0715f       // 4.9, and 3.5 % for the load: MeshCore's for the same circuit on the V4
#elif defined(AGN_BOARD_HELTEC_V4_ESP32S3)
  #define AGN_VBAT_PIN 1                  // 390k/100k divider, as on the V3
  #define AGN_VBAT_EN  37
  #define AGN_VBAT_EN_ON HIGH
  #define AGN_VBAT_SETTLE_US 10000
  #define AGN_VBAT_MV_SCALE 5.0715f
#elif defined(AGN_BOARD_LILYGO_TLORAV21_ESP32)
  #define AGN_VBAT_PIN 35                 // half the battery voltage
  #define AGN_VBAT_MV_SCALE 2.0f          // read in calibrated mV, so usable without `batt cal`
#elif defined(AGN_BOARD_LILYGO_TDECK_ESP32S3)
  #define AGN_VBAT_PIN 4                  // half the battery voltage (100k/100k)
  #define AGN_VBAT_MV_SCALE 2.0f          // read in calibrated mV, so usable without `batt cal`
#elif defined(PIN_VBAT)
  #define AGN_VBAT_PIN PIN_VBAT
#endif
static const char     BATT_PATH[]  = "/agn_batt.cfg";
static const uint32_t BATT_MAGIC   = 0x54424741;   // "AGBT"
struct __attribute__((packed)) BattStore { uint32_t magic; float scale; };
#ifndef AGN_VBAT_MV_SCALE
  #define AGN_VBAT_MV_SCALE 0.0f
#endif
#ifndef AGN_VBAT_EN_ON
  #define AGN_VBAT_EN_ON LOW              // XIAO's VBAT_ENABLE is active-low
#endif
#ifndef AGN_VBAT_SETTLE_US
  #define AGN_VBAT_SETTLE_US 200
#endif
static float    batt_scale   = AGN_VBAT_MV_SCALE;    // mV per ADC count; 0 = uncalibrated
static uint16_t batt_last_mv = 0;       // refreshed ~60 s; heartbeat prints this. 0 = not known
static const uint16_t BATT_NONE_MV = 2000;   // below this no battery is connected: none runs a node

static uint16_t batt_raw() {
#ifdef AGN_VBAT_PIN
  #ifdef AGN_VBAT_EN
  #ifdef AGN_VBAT_EN_AUTO
    // Left alone, the pin is held at its off level by the board: the other one is on.
    pinMode(AGN_VBAT_EN, INPUT); delayMicroseconds(100);
    const int en_on = !digitalRead(AGN_VBAT_EN);
  #else
    const int en_on = AGN_VBAT_EN_ON;
  #endif
    pinMode(AGN_VBAT_EN, OUTPUT); digitalWrite(AGN_VBAT_EN, en_on);
    delayMicroseconds(AGN_VBAT_SETTLE_US);  // divider settle
  #endif
    uint32_t acc = 0;
  #if defined(ESP32)
    for (uint8_t i = 0; i < 8; i++) acc += analogReadMilliVolts(AGN_VBAT_PIN);
  #else
    analogReference(AR_INTERNAL);        // 0.6 V ref x6 = 3.6 V range
    analogReadResolution(12);
    for (uint8_t i = 0; i < 8; i++) acc += analogRead(AGN_VBAT_PIN);
  #endif
  #ifdef AGN_VBAT_EN
  #if defined(AGN_VBAT_EN_AUTO)
    pinMode(AGN_VBAT_EN, INPUT);         // the board holds it at its off level
  #elif AGN_VBAT_EN_ON == LOW
    // Left driven LOW, as the variant's initVariant and MeshCore leave it: floating, the pin would
    // see the battery through the divider (up to 3.9 V on P0.14, over the nRF52840's 3.6 V limit,
    // per Seeed's XIAO nRF52840 notes). The divider draws about 3 uA (1 M + 510 k).
  #else
    pinMode(AGN_VBAT_EN, OUTPUT); digitalWrite(AGN_VBAT_EN, LOW);   // active-high gate: drive it off again
  #endif
  #endif
    return (uint16_t)(acc / 8);
#else
    return 0;
#endif
}

static uint8_t batt_pct(uint16_t mv) {
    // 1S Li-ion rest-voltage curve, linear between points. Honest only when not
    // charging — the app shows raw mV alongside and trends it (plan §6).
    static const struct { uint16_t mv; uint8_t pct; } C[] = {
        {3300,0},{3450,5},{3680,10},{3740,20},{3770,30},{3790,40},
        {3820,50},{3870,60},{3920,70},{3980,80},{4060,90},{4200,100}};
    const uint8_t N = sizeof(C) / sizeof(C[0]);
    if (mv <= C[0].mv) return 0;
    for (uint8_t i = 1; i < N; i++)
        if (mv < C[i].mv)
            return (uint8_t)(C[i-1].pct +
                   (uint32_t)(C[i].pct - C[i-1].pct) * (mv - C[i-1].mv) / (C[i].mv - C[i-1].mv));
    return 100;
}

static void batt_cfg_load() {
    InternalFS.begin();   // idempotent — this runs BEFORE rf_load's begin (boot order);
                          // File ops on an un-begun LittleFS hang setup() (XIAO, 0.6.0)
    BattStore rec;
    File f(InternalFS);
    if (!f.open(BATT_PATH, FILE_O_READ)) return;
    int n = f.read((void*)&rec, sizeof(rec));
    f.close();
    if (n == (int)sizeof(rec) && rec.magic == BATT_MAGIC) batt_scale = rec.scale;
}

static void batt_cfg_save() {
    BattStore want; want.magic = BATT_MAGIC; want.scale = batt_scale;
    store_save(BATT_PATH, &want, sizeof(want));
}

static void kiss_cfg_load() {
    InternalFS.begin();   // idempotent (boot-order safe)
    KissStore rec;
    File f(InternalFS);
    if (!f.open(KISS_PATH, FILE_O_READ)) return;
    int n = f.read((void*)&rec, sizeof(rec));
    f.close();
    if (n == (int)sizeof(rec) && rec.magic == KISS_MAGIC) {
        kiss_dst = rec.dst;
        if (rec.enabled == 2) { kiss_dst = node_id_t{}; kiss_mode = true; }   // kiss auto
        else kiss_mode = rec.enabled && !rec.dst.is_zero();
    }
}
static void kiss_cfg_save() {
    KissStore want; want.magic = KISS_MAGIC; want.dst = kiss_dst; want.enabled = kiss_mode ? (kiss_dst.is_zero() ? 2 : 1) : 0;
    store_save(KISS_PATH, &want, sizeof(want));
}

// Operator-set "friendly" name (e.g. "Rob's Gateway"). Empty => fall back to RLM-<id>.
// It IS the BLE advertised name, and is reported in telemetry/info so the controller and
// web apps show it as the node's alias instead of the raw hex id. Set with `name <text>`.
static const uint8_t  AGN_NAME_MAX = 20;
static char node_name[AGN_NAME_MAX + 1] = {0};
static const char     NODE_PATH[]  = "/agn_node.cfg";
static const uint32_t NODE_MAGIC   = 0x324E4741;   // "AGN2" (bumped from "AGND" for the name field)
struct __attribute__((packed)) NodeStore { uint32_t magic; uint8_t unused; char name[AGN_NAME_MAX + 1]; };
static void node_cfg_load() {
    InternalFS.begin();
    NodeStore rec; File f(InternalFS);
    if (!f.open(NODE_PATH, FILE_O_READ)) return;
    int n = f.read((void*)&rec, sizeof(rec)); f.close();
    if (n == (int)sizeof(rec) && rec.magic == NODE_MAGIC) {
        rec.name[AGN_NAME_MAX] = 0; strncpy(node_name, rec.name, AGN_NAME_MAX); node_name[AGN_NAME_MAX] = 0;
    }
}
static void node_cfg_save() {
    NodeStore want = {}; want.magic = NODE_MAGIC;
    strncpy(want.name, node_name, AGN_NAME_MAX); want.name[AGN_NAME_MAX] = 0;
    store_save(NODE_PATH, &want, sizeof(want));
}

static void batt_refresh() {            // cheap cached read for heartbeat/info
    const float mv = batt_scale > 0.0f ? batt_raw() * batt_scale : 0.0f;
    batt_last_mv = mv >= BATT_NONE_MV ? (uint16_t)mv : 0;
}

// --- power settings for unattended (solar) nodes ---------------------------------
// idle sleep: the MCU sleeps between radio events instead of spinning (docs/idle-power.md).
// low-battery cut-off: below `cut` mV the node stops its radio and sleeps, checking the
// battery once a minute, and reboots into normal service at `resume` mV. Both are off by
// default and both need nothing but this node: a cut-off only acts on a calibrated
// battery reading, so a board without battery sense never trips it.
static const char     PWR_PATH[]  = "/agn_pwr.cfg";
static const uint32_t PWR_MAGIC   = 0x52574741;   // "AGWR"
struct __attribute__((packed)) PwrStore { uint32_t magic; uint8_t sleep; uint16_t cut_mv; uint16_t resume_mv; };
static bool     pwr_sleep     = false;
static uint16_t pwr_cut_mv    = 0;       // 0 = cut-off disabled
static uint16_t pwr_resume_mv = 0;
static const uint16_t PWR_MIN_GAP_MV   = 150;    // resume must sit this far above the cut-off
static const uint16_t PWR_PLAUSIBLE_MV = 2500;   // below this there is no battery on the pin
static void pwr_cfg_load() {
    PwrStore rec;
    File f(InternalFS);
    if (!f.open(PWR_PATH, FILE_O_READ)) return;
    int n = f.read((void*)&rec, sizeof(rec));
    f.close();
    if (n == (int)sizeof(rec) && rec.magic == PWR_MAGIC) {
        pwr_sleep = rec.sleep != 0; pwr_cut_mv = rec.cut_mv; pwr_resume_mv = rec.resume_mv;
    }
}
static void pwr_cfg_save() {
    PwrStore want; want.magic = PWR_MAGIC; want.sleep = pwr_sleep ? 1 : 0;
    want.cut_mv = pwr_cut_mv; want.resume_mv = pwr_resume_mv;
    store_save(PWR_PATH, &want, sizeof(want));
}
// Accepts 0 (off) or a cut-off of 2800..4000 mV; a missing or too-close resume level is
// set to the cut-off plus 300 mV. Returns false if the cut-off is out of range.
static bool pwr_set_lowbatt(uint16_t cut, uint16_t resume) {
    if (cut == 0) { pwr_cut_mv = 0; pwr_resume_mv = 0; return true; }
    if (cut < 2800 || cut > 4000) return false;
    if (resume < cut + PWR_MIN_GAP_MV) resume = (uint16_t)(cut + 300);
    pwr_cut_mv = cut; pwr_resume_mv = resume;
    return true;
}
static bool pwr_batt_low() {
    return pwr_cut_mv && batt_last_mv >= PWR_PLAUSIBLE_MV && batt_last_mv < pwr_cut_mv;
}
// --- location: a ~1 km map cell (lib/mesh/cell.h), sent with the battery broadcast. Off until set.
static const char     LOC_PATH[]  = "/agn_loc.cfg";
static const uint32_t LOC_MAGIC   = 0x434C4741;   // "AGLC"
struct __attribute__((packed)) LocStore { uint32_t magic; uint32_t cell; };
static uint32_t my_cell = 0;            // 0 = no location
static bool     cell_changed = false;   // tell the mesh soon, also when it was removed
static void loc_cfg_load() {
    LocStore rec; File f(InternalFS);
    if (!f.open(LOC_PATH, FILE_O_READ)) return;
    int n = f.read((void*)&rec, sizeof(rec));
    f.close();
    if (n == (int)sizeof(rec) && rec.magic == LOC_MAGIC && mesh::cell_ok(rec.cell)) my_cell = rec.cell;
}
static void loc_set(uint32_t cell) {
    if (cell == my_cell) return;
    my_cell = cell; cell_changed = true;
    LocStore want; want.magic = LOC_MAGIC; want.cell = cell;
    store_save(LOC_PATH, &want, sizeof(want));
}

static void lowbatt_cutoff();   // fwd decl: needs the radio and the watchdog
static uint32_t pwr_slept = 0;  // loop passes that ended in an MCU sleep (`info`)

// --- announce cache (passive 1-hop topology for the map app) ----------------
// Last announce heard from each direct neighbour + its RF metrics. The beacons
// already carry every node's neighbour report; caching them gives `nbrdump` —
// the map's tier-2 telemetry — without a single extra packet on the air.
struct AnnCache {
    node_id_t src;
    uint32_t  ms;
    float     rssi, snr;
    uint8_t   batt_pct_plus1;   // from the beacon payload: 0 = unknown, 1..101 = 0..100%
    uint8_t   n;
    mesh::Announce::Report rep[mesh::MAX_NEIGHBORS];
    bool      used;
};
static AnnCache ann_cache[8];

static void ann_cache_put(node_id_t src, const mesh::Announce& a, float rssi, float snr, uint8_t batt_pp1) {
    AnnCache* slot = nullptr;
    for (auto& c : ann_cache) if (c.used && c.src == src) { slot = &c; break; }
    if (!slot) for (auto& c : ann_cache) if (!c.used) { slot = &c; break; }
    if (!slot) {                       // full: evict the stalest
        slot = &ann_cache[0];
        for (auto& c : ann_cache) if ((int32_t)(c.ms - slot->ms) < 0) slot = &c;
    }
    uint8_t n = a.n_reports;
    if (n > mesh::MAX_NEIGHBORS) n = mesh::MAX_NEIGHBORS;
    slot->used = true; slot->src = src; slot->ms = millis();
    slot->rssi = rssi; slot->snr = snr; slot->batt_pct_plus1 = batt_pp1; slot->n = n;
    memcpy(slot->rep, a.reports, sizeof(mesh::Announce::Report) * n);
}

static const AnnCache* ann_cache_find(node_id_t src) {
    for (auto& c : ann_cache) if (c.used && c.src == src) return &c;
    return nullptr;
}

// Load the persisted PHY at boot, or fall back to the compile-time network defaults.
static RadioCfg rf_load() {
    InternalFS.begin();   // idempotent; BLE config shares the same FS
    RadioCfg c;
    if (rf_read(c)) return c;
    return radio_default_config();
}

static void rf_print(const RadioCfg& c, const char* tag) {
    Print& Serial = *g_con;   // route to the active console sink (USB or BLE)
    char m[120];
    snprintf(m, sizeof(m),
        "[rf] freq_hz=%lu bw_hz=%lu sf=%u cr=%u power_dbm=%d sync=0x%02X preamble=%u (%s)",
        (unsigned long)c.freq_hz, (unsigned long)c.bw_hz,
        (unsigned)c.sf, (unsigned)c.cr, (int)c.power_dbm, (unsigned)c.sync,
        (unsigned)c.preamble, tag);
    Serial.println(m);
}
#ifdef AGN_BLE
static volatile bool ble_connected = false;
static uint32_t  ble_rxb = 0, ble_txb = 0;
// Notify back-pressure diagnostics (BR-11, the 183-of-231B truncated announce):
// qfull = times a notify found the HVN queue full and had to wait/retry (back-pressure
// WORKING); drops = whole frames abandoned after the retry budget (client missed one
// frame — recoverable upstream, unlike a truncation, which poisons the retry layers).
static uint32_t  ble_tx_qfull = 0, ble_tx_drops = 0;
static volatile uint32_t ble_rx_lost = 0;   // bytes from the central that found the receive FIFO full
static void ble_rx_overflow_cb(uint16_t, uint16_t leftover) { ble_rx_lost += leftover; }
// NUS-frame diagnostics (catches the classic "phone sends a frame too big for the ATT
// MTU and doesn't chunk it" bug): completed HDLC tunnel frames seen on BLE, and the
// largest in-progress accumulator. If a phone announce fires and `frames` does NOT
// increment while `fmax` jumps to ~MTU-3, the closing FLAG never arrived => the write
// was truncated host-side (chunk BLE writes to <=20B, contract §0.2).
static uint32_t  ble_frames = 0;
static uint16_t  ble_open_max = 0;
#endif

// A host transport (USB tunnel or BLE) is attached and wants opaque app frames.
static inline bool host_tunnel_active() {
#ifdef AGN_APP
    return true;
#endif
#ifdef AGN_BLE
    if (ble_connected) return true;
#endif
    // KISS mode counts: without it a KISS/RNode host could send but never received
    // (inbound data fell through to the text "[RX] DATA delivered" print instead).
    return tunnel_mode || kiss_mode;
}

// Scheduled reboot (board-agnostic — used by remote CTRL_BLE-on and CTRL_RETUNE, neither of which
// is BLE-only). They persist their change to flash then reboot; the boot path applies it cleanly.
static uint32_t  reboot_at = 0;   // millis() at which to reboot; 0 = none
static bool      fw_heard_ann = false;   // a signed announce verified since boot (firmware trial health check)
#ifdef AGN_FW_LOADER
static void fw_console(char* a);   // defined with the firmware-update code below
static void fwx_on_msg(node_id_t src, const uint8_t* pay, uint16_t plen);
static bool fwx_manifest(const uint8_t* v);
static bool fwx_go(const uint8_t* v);
static void fw_boot_check();
static void fw_tick();
static void fwx_boot();
static void fwx_tick();
#endif
static void node_reboot() {
#if defined(ESP32)
    esp_restart();
#else
    NVIC_SystemReset();
#endif
}

#ifdef AGN_BLE
// --- BLE peripheral (Nordic UART Service) -----------------------------------
// A phone/Web-Bluetooth client connects over BLE; we tunnel its app frames into
// the LoRa mesh and deliver mesh packets back out over BLE. So the full path is
// webapp -> BLE -> LoRa mesh -> BLE -> webapp, with the node also proving Req 1
// (BLE link stays up while the LoRa radio is busy).
// 768-byte receive FIFO (default 256): a Reticulum host writes a whole 500-byte packet in
// back-to-back chunks, faster than the loop drains it while a LoRa frame is being handled.
static BLEUart   bleuart(768);
static char      ble_pin[7]      = "000000";   // 6-digit pairing PIN
static bool      ble_advertising = false;
static bool      ble_inited      = false;      // SoftDevice/BLE stack brought up yet?

// These callbacks run in the SoftDevice event task — NEVER do USB/console I/O here.
// Printing from this context took the node down outright (bisected on hardware: the
// build with prints-in-callbacks failed 100%, identical build without them works).
// They only latch flags; ble_evt_drain() prints from the main loop.
static volatile bool    ble_evt_conn = false, ble_evt_disc = false;
static volatile bool    ble_evt_pair = false, ble_evt_sec  = false;
static volatile uint8_t ble_evt_disc_reason = 0, ble_evt_auth = 0;
static volatile bool    ble_dump_pending = false;   // new client owed the binding dump
// A BLE host has finished the RNode handshake: it gets KISS frames and nothing else.
static inline bool ble_rnode_on() { return ble_connected && kiss_mode && rnode_ble.state() == 1; }
static void ble_connect_cb(uint16_t)            { ble_connected = true;  ble_evt_conn = true; ble_dump_pending = true; }
static void ble_disconnect_cb(uint16_t, uint8_t reason) {
    ble_connected = false; ble_evt_disc_reason = reason; ble_evt_disc = true;
    ble_dump_pending = false;
}
static void ble_pair_complete_cb(uint16_t, uint8_t auth_status) {
    ble_evt_auth = auth_status; ble_evt_pair = true;
}
static void ble_secured_cb(uint16_t) { ble_evt_sec = true; }

static void loc_dump_to_client();   // fwd decl — needs locdir, defined later

// Main-loop side of the BLE event logging. Disconnect reason is the HCI error
// (0x13=remote ended, 0x16=local ended, 0x08=conn timeout, 0x3D=MIC failure/bond
// mismatch, 0x05=auth failure); pair auth_status 0x00=success, else the SMP failure
// (0x01 passkey-entry fail, 0x04 confirm-value/PIN mismatch, 0x08 timeout).
static void ble_evt_drain() {
    char m[48];
    // A fresh client gets the CURRENT directory as `loc` lines (pushes only cover
    // bindings learned after attach). Wait for the notify subscription — the connect
    // event fires before CCCD setup, and anything sent earlier is silently lost.
    if (ble_dump_pending && bleuart.notifyEnabled()) {
        ble_dump_pending = false;
        loc_dump_to_client();
    }
    if (ble_evt_conn) { ble_evt_conn = false; Serial.println("[ble] connected"); }
    if (ble_evt_sec)  { ble_evt_sec  = false; Serial.println("[ble] link secured (encrypted)"); }
    if (ble_evt_pair) {
        ble_evt_pair = false;
        snprintf(m, sizeof(m), "[ble] pair complete auth=0x%02X %s",
                 ble_evt_auth, ble_evt_auth == 0 ? "OK" : "FAIL");
        Serial.println(m);
    }
    if (ble_evt_disc) {
        ble_evt_disc = false;
        snprintf(m, sizeof(m), "[ble] disconnect reason=0x%02X", ble_evt_disc_reason);
        Serial.println(m);
    }
}

// --- connection-interval management (BR-11) ---------------------------------
// Web Bluetooth has no connection-priority API, so a browser central drifts to a
// power-save interval (or gets starved when one adapter time-slices two GATT links)
// and the notify hop backs up — writes still trickle through, notifications don't.
// The peripheral CAN ask for speed: request a fast interval as soon as the link is
// up, and re-request every 30 s while the granted interval stays slow. This is the
// firmware-side mirror of the mobile app's BR-10 CONNECTION_PRIORITY_HIGH refresh.
// Runs from loop context only (SD calls are task-safe; console I/O is not SD-safe).
static const uint16_t BLE_CI_MIN_U    = 12;      // 15 ms in 1.25 ms units
static const uint16_t BLE_CI_MAX_U    = 24;      // 30 ms
static const uint32_t BLE_CI_RETRY_MS = 30000;
static uint32_t ble_ci_next_ms = 0;              // 0 => request immediately after connect
static uint16_t ble_ci_logged  = 0;              // last interval printed (0 = none yet)

static void ble_conn_param_tick() {
    if (!ble_connected) { ble_ci_next_ms = 0; ble_ci_logged = 0; return; }
    BLEConnection* conn = Bluefruit.Connection(Bluefruit.connHandle());
    if (!conn) return;
    uint16_t ci = conn->getConnectionInterval();          // 1.25 ms units
    if (ci && ci != ble_ci_logged) {                      // log every negotiated change
        ble_ci_logged = ci;
        char m[40];
        snprintf(m, sizeof(m), "[ble] conn interval=%u.%02ums",
                 (unsigned)(ci * 125 / 100), (unsigned)(ci * 125 % 100));
        Serial.println(m);
    }
    if ((int32_t)(millis() - ble_ci_next_ms) < 0) return;
    ble_ci_next_ms = millis() + BLE_CI_RETRY_MS;
    if (ci && ci <= BLE_CI_MAX_U) return;                 // already fast — nothing to fix
    // Direct SD call rather than BLEConnection::requestConnectionParameter(): that
    // API pins min==max, and a central offered no range rejects more often.
    ble_gap_conn_params_t want = {
        .min_conn_interval = BLE_CI_MIN_U,
        .max_conn_interval = BLE_CI_MAX_U,
        .slave_latency     = 0,
        .conn_sup_timeout  = 400,                         // 4 s (10 ms units)
    };
    sd_ble_gap_conn_param_update(conn->handle(), &want);  // outcome shows up as a ci-change log
}

// Generate a fresh 6-digit pairing PIN.
static void ble_gen_pin() {
    randomSeed((uint32_t)micros() ^ nid_fold(my_id) ^ (uint32_t)(millis() << 3));
    snprintf(ble_pin, sizeof(ble_pin), "%06lu", (unsigned long)random(0, 1000000));
}

// --- persistent config (PIN + BLE-enabled) in internal flash ----------------
// Stored in LittleFS on the nRF52's internal flash. Because
// nRF52 flash is ~10k erase cycles/page — a sloppy write loop can brick a solar
// node), we only write on a real change: read-back + byte-equal compare first.
static const char     CFG_PATH[]  = "/agn_ble.cfg";
static const uint32_t CFG_MAGIC   = 0x314E4741;   // "AGN1"
static bool           cfg_first_boot  = false;
// BLE is OFF by default. KNOWN v2 HAZARD (2026-06-14): with the SoftDevice active, the node
// hard-hangs ~20s after boot — the first signed-announce beacon TX doesn't survive SoftDevice
// coexistence (a v2 regression; the same board validated stable to uptime 353s with BLE off).
// Do NOT enable BLE on a v2 node until that beacon-TX/SoftDevice coexistence is fixed.
static bool           cfg_ble_enabled = false;
struct __attribute__((packed)) AgnBleCfg { uint32_t magic; char pin[7]; uint8_t enabled; };

static bool cfg_read(AgnBleCfg& out) {
    File f(InternalFS);
    if (!f.open(CFG_PATH, FILE_O_READ)) return false;
    int n = f.read((void*)&out, sizeof(out));
    f.close();
    return n == (int)sizeof(out) && out.magic == CFG_MAGIC;
}

static void cfg_save() {
    AgnBleCfg want = {};
    want.magic = CFG_MAGIC;
    strncpy(want.pin, ble_pin, 6); want.pin[6] = 0;
    want.enabled = ble_advertising ? 1 : 0;
    AgnBleCfg cur;
    if (cfg_read(cur) && memcmp(&cur, &want, sizeof(want)) == 0) return;  // unchanged -> no write
    store_save(CFG_PATH, &want, sizeof(want));
}

// Load PIN + enabled state at boot. On the very first boot (no config yet) a stable
// PIN is generated and persisted (below, once the SoftDevice is up), so it no longer
// changes every reboot.
static void cfg_load() {
    InternalFS.begin();
    AgnBleCfg c;
    if (cfg_read(c)) {
        strncpy(ble_pin, c.pin, 6); ble_pin[6] = 0;
        // Honor the persisted enabled state: a node that had `ble on` (e.g. set via the config
        // page) comes back up advertising after a reboot. The 2026-06-14 SAFETY GUARD that forced
        // this off was a band-aid for the ~20s post-boot hang, which turned out NOT to be a
        // BLE/SoftDevice problem at all but a stack overflow on the Ed25519 announce-verify path
        // (fixed in 1f24975: agn_main_task 2048->4096 words + off-stack crypto bufs). With the
        // real cause fixed, the guard is obsolete — see memory v2-ble-hardware-regressions.
        cfg_ble_enabled = c.enabled;
    } else { ble_gen_pin(); cfg_first_boot = true; }
}

static void ble_setup();   // fwd decl — start_adv brings the stack up on demand

static void ble_start_adv() {
    ble_setup();                          // lazily enable the SoftDevice on first use
    Bluefruit.Security.setPIN(ble_pin);   // (re)apply the current PIN before pairing
    // Report only if advertising ACTUALLY started: start() returns false when the underlying
    // sd_ble_gap_adv_start fails (the silent runtime-enable failure that left the node telling
    // the mesh ble=on while dark -> controller showed BLE on when it wasn't). Truthful now.
    ble_advertising = Bluefruit.Advertising.start(0);   // 0 = advertise until connected
}
static void ble_stop_adv() {
    if (!ble_inited) { ble_advertising = false; return; }   // never enabled — nothing to stop
    Bluefruit.Advertising.stop();
    if (ble_connected) Bluefruit.disconnect(Bluefruit.connHandle());
    ble_advertising = false;
}

// Init the SoftDevice + a PIN-secured UART, but DON'T advertise yet — BLE is turned
// on per node, on demand, from the management console (`ble on`). Lazy + idempotent:
// the SoftDevice is only enabled the first time BLE is actually turned on, so a node
// that never uses BLE pays no runtime/power cost (Req 4) — just the flash it occupies.
// Build the BLE advertised name. ALWAYS prefixed "RLM-" — the mobile app (and the web
// config apps) scan/filter on that prefix. Friendly name when the operator set one, else a
// short id slice ("RLM-<8hex>"). The name is NOT an id source — the app reads the full
// 32-hex id from `registered … at <node>` / `[hb] node=` after connecting.
static const size_t BLE_NAME_BUF = mesh::BLE_NAME_BUF;
static_assert(AGN_NAME_MAX == mesh::BLE_NAME_FRIENDLY_MAX, "the Bluetooth name buffer is sized for the friendly name");
static void ble_adv_name(char* out, size_t cap) {          // lib/mesh/ble_name.h
    char idhx[33]; nid_hex(my_id, idhx);
    mesh::ble_adv_name(out, cap, kiss_mode || kiss_pause.active(), node_name, idhx);
}

// Apply the advertised name live (after `name` or a `kiss` mode change).
static void ble_rename() {
    if (!ble_inited) return;
    char nm[BLE_NAME_BUF]; ble_adv_name(nm, sizeof(nm));
    Bluefruit.setName(nm);
    Bluefruit.ScanResponse.clearData();
    Bluefruit.ScanResponse.addName();
    if (ble_advertising && !ble_connected) { ble_stop_adv(); ble_start_adv(); }
}

static void ble_setup() {
    if (ble_inited) return;
    ble_inited = true;
    Bluefruit.configPrphBandwidth(BANDWIDTH_MAX);   // must precede begin()
    Bluefruit.begin();                              // start the SoftDevice (before radio.begin)
    Bluefruit.autoConnLed(false);                   // no blinking conn LED — solar power budget
    Bluefruit.setTxPower(4);
    // Advertise a fast preferred interval (PPCP) so a well-behaved central starts
    // fast; enforcement against drift/starvation is ble_conn_param_tick() (BR-11).
    Bluefruit.Periph.setConnIntervalMS(15, 30);
    // The BLE name must fit the 31-byte legacy advertising / scan-response payload (a Complete
    // Local Name adds 2 AD bytes). The full 32-hex id would overflow ("RLM-"+32 = 36), so the
    // default uses a short id slice ("RLM-<8hex>"); a friendly name is capped at 20 chars
    // ("RLM-"+20 = 24, fits). The "RLM-" prefix is the app's scan filter (see ble_adv_name).
    char nm[BLE_NAME_BUF]; ble_adv_name(nm, sizeof(nm));   // always "RLM-…" (app scan filter)
    Bluefruit.setName(nm);
    Bluefruit.Security.setPIN(ble_pin);             // static passkey -> phone must enter it
    Bluefruit.Periph.setConnectCallback(ble_connect_cb);
    Bluefruit.Periph.setDisconnectCallback(ble_disconnect_cb);
    Bluefruit.Security.setPairCompleteCallback(ble_pair_complete_cb);  // log SMP outcome
    Bluefruit.Security.setSecuredCallback(ble_secured_cb);             // log encryption up
    bleuart.setPermission(SECMODE_ENC_WITH_MITM, SECMODE_ENC_WITH_MITM);  // require pairing
    bleuart.begin();
    bleuart.setRxOverflowCallback(ble_rx_overflow_cb);
    Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
    Bluefruit.Advertising.addTxPower();
    Bluefruit.Advertising.addService(bleuart);
    Bluefruit.ScanResponse.addName();
    Bluefruit.Advertising.restartOnDisconnect(true);
    Bluefruit.Advertising.setInterval(32, 244);
    Bluefruit.Advertising.setFastTimeout(30);
    // advertising started later via `ble on`
}

// Service the BLE NUS. The same characteristic carries two channels, told apart with
// zero ambiguity because HDLC frames are 0x7E-delimited and ASCII console text never
// contains 0x7E:
//   * HDLC frames ([type][len][id][payload])  -> the mesh tunnel.
//   * plain text lines (CR or LF ends) -> the management console (config-over-BLE),
//     with responses sent back over BLE. This is the field-config / retune-rescue path.
// One KISS frame from a BLE host: frame[0] = command, the rest its payload.
static void ble_kiss_frame(const uint8_t* fr, uint16_t n) {
    mesh::RNodeReply rr;
    rnode_ble.set_battery(batt_last_mv ? batt_pct(batt_last_mv) : 0);
    mesh::RNodeResponder::Result res = rnode_ble.handle(fr, n, &rr);
    if (rr.len) {
        uint8_t rf[16]; uint16_t rn = mesh::kiss_encode(rr.cmd, rr.data, rr.len, rf, sizeof(rf));
        if (rn) host_write(rf, rn);                 // BLE is connected, so this goes to BLE
    }
    if (res == mesh::RNodeResponder::DATA) {
        ble_frames++;
        if (kiss_dst.is_zero()) rns_host_send(fr + 1, (uint16_t)(n - 1));
        else tunnel_send(kiss_dst, fr + 1, (uint16_t)(n - 1));
    }
}

static void ble_poll() {
#if defined(ESP32)
    if (Bluefruit.Advertising.tick(millis())) Serial.println("[ble] advertising had stopped: started again");
#endif
    if (!ble_inited) return;   // stack not up (BLE never enabled) — nothing to service
    ble_evt_drain();           // print latched BLE events from loop context (never in callbacks)
    ble_conn_param_tick();     // keep the notify hop's connection interval fast (BR-11)
    static uint8_t  bf[2 + sizeof(node_id_t) + TUN_HOST_MAX];   // HDLC tunnel frame (envelope+payload)
    static uint16_t bl = 0;
    static bool     inf = false, esc = false;
    static char     cl[720];               // text console-line accumulator (as USB: `fwsend` is 425)
    static uint16_t cn = 0;
    // KISS (RNode) channel: 0xC0-delimited, shares bf with the HDLC channel, since a host
    // speaks one or the other. Only in KISS mode, so 0xC0 stays free for text otherwise.
    static bool     kin = false, kesc = false;
    if (!ble_connected) { rnode_ble = new_rnode(); kin = false; inf = false; }
    while (bleuart.available()) {
        uint8_t c = (uint8_t)bleuart.read();
        ble_rxb++;
        if (kiss_mode && !inf) {
            if (c == mesh::KISS_FEND) {
                if (kin && bl > 0) ble_kiss_frame(bf, bl);
                kin = true; bl = 0; kesc = false; cn = 0;
                continue;
            }
            if (kin) {
                if (c == mesh::KISS_FESC) { kesc = true; continue; }
                if (kesc) { kesc = false; c = (c == mesh::KISS_TFEND) ? mesh::KISS_FEND : (c == mesh::KISS_TFESC) ? mesh::KISS_FESC : c; }
                if (bl < sizeof(bf)) bf[bl++] = c;
                continue;
            }
        }
        if (c == HDLC_FLAG) {                       // frame boundary -> tunnel channel
            if (inf) { inf = false; if (bl > 0) { ble_frames++; tunnel_rx_frame(bf, bl); } }
            else     { inf = true; bl = 0; esc = false; }
            cn = 0;                                 // never part of a text line
            continue;
        }
        if (inf) {                                  // inside an HDLC tunnel frame
            if (bl < sizeof(bf)) {
                if (c == HDLC_ESC) esc = true;
                else { bf[bl++] = esc ? (c ^ HDLC_ESC_MASK) : c; esc = false; }
                if (bl > ble_open_max) ble_open_max = bl;   // diag: high-water of an in-flight frame
            }
            continue;
        }
        // Outside any frame: accumulate a text console line (config-over-BLE).
        if (line_end(c)) {
            if (cn > 0) { cl[cn] = 0; cn = 0; console_exec(cl, &bleuart); }
        } else if (cn < sizeof(cl) - 1) {
            cl[cn++] = (char)c;
        }
    }
}
#endif // AGN_BLE
// resend queue (sender side, fed by NACKs)
static uint16_t  sar_resend[mesh::SAR_MAX_FRAGS];
static uint16_t  sar_resend_n   = 0;
static uint16_t  sar_resend_idx = 0;
static bool      sar_resend_active = false;
// missing-fragment request (receiver side)
static node_id_t sar_rx_sender   = {};
static uint32_t  sar_rx_last_ms  = 0;
static uint16_t  sar_rx_last_xfer = 0xFFFF;
static uint8_t   sar_nack_rounds = 0;
static const uint32_t SAR_NACK_TIMEOUT_MS = 6000;   // sender quiet this long => ask for missing
static const uint8_t  SAR_MAX_NACK_ROUNDS = 6;
// A fixed NACK timeout lock-steps two half-duplex receivers recovering from the same
// collision: both ask, both answers collide, repeat (observed live: 6 straight wasted
// rounds — one transfer died at the round cap). Same disease the beacons already cure
// with jitter. Re-rolled per event so the two timers can never stay synchronized.
static uint32_t sar_nack_jit = 0;
static void sar_nack_rearm() {
    sar_rx_last_ms = millis();
    sar_nack_jit   = (nid_fold(my_id) & 0x3FF) + (uint32_t)random(0, 2000);
}
// While mid-receiving a transfer, our own initial-pass TX is deferred (half-duplex:
// talking means not hearing the fragments we're missing) — but only while the inbound
// is fresh, so a vanished sender can't gag our TX for good.
static const uint32_t SAR_RX_DEFER_MS = 10000;
static bool sar_rx_busy() {
    for (uint8_t i = 0; i < mesh::SAR_POOL_SLOTS; i++) {
        const mesh::SarPoolSlot* ps = sar_pool.at(i);
        if (ps->used && !ps->complete() && (uint32_t)(millis() - ps->last_ms) < SAR_RX_DEFER_MS) return true;
    }
    return sar_rx.active() && !sar_rx.complete() &&
           (int32_t)(millis() - sar_rx_last_ms) < (int32_t)SAR_RX_DEFER_MS;
}
// Outbound app packets that need SAR live in sar_out (lib/mesh/sar_out): four slots,
// each keeping its bytes until the receiver's DONE or the grace below, so a NACK for an
// earlier packet is still answered after a later one has started. One transfer per
// destination at a time; a packet to another destination starts after a short gap and
// does not wait for the first one's DONE (BR-6 queued these behind a single buffer).
// The grace covers the receiver's NACK timer; the DONE gap leaves the channel clear for
// the receiver's own replies (part-request, proof) before the next packet to it. The gap
// was 1.5 s when a queued frame could not see a reply already arriving; the pump now
// waits for an arriving frame and for an overheard frame's ACK, and 0.4 s is enough for
// a reply to start. A 2 kB Reticulum resource went from 23 s to 19.5 s with no more
// retransmits.
static const uint32_t TQ_DRAIN_GRACE_MS = SAR_NACK_TIMEOUT_MS + 4000;
static const uint32_t TQ_DONE_GAP_MS    = 400;
static uint8_t   sar_out_queued = 0;    // slots reported "queued", for the "dequeued" line
// True while an app packet's fragments are going out (first pass or resends).
static bool sar_out_airing() {
    for (uint8_t i = 0; i < mesh::SAR_OUT_SLOTS; i++) {
        const mesh::SarOutSlot* s = sar_out.at(i);
        if (s->state == mesh::SAR_OUT_SENDING || (s->state == mesh::SAR_OUT_SENT && s->resend_mask)) return true;
    }
    return false;
}

// Cadence for ageing out dead neighbours/routes.
static const uint32_t TICK_PERIOD_MS = 5000;

// Beacon cadence. Airtime is the scarcest resource (§2.4): one short beacon with
// per-node jitter so two nodes don't lock-step and collide forever. The PERIOD is
// runtime-configurable (`net beacon <s>`, persisted) because the right value is a
// function of airtime: a ~60 B beacon is ~35 ms at SF7 but ~600 ms at SF11 — a
// fixed 10 s period costs 0.3% duty at SF7 and 5.5% PER NODE at SF11 (≈150 mAh/day
// of a solar cell at 22 dBm). Default is AUTO: constant ~0.3-0.5% duty per SF.
// NETWORK-COORDINATED setting: neighbour/route timeouts derive from the period,
// so mismatched nodes falsely expire each other — change it like a retune.
static const uint32_t NET_MAGIC  = 0x544E4741;   // "AGNT"
static const char     NET_PATH[] = "/agn_net.cfg";
struct __attribute__((packed)) NetStore { uint32_t magic; uint32_t beacon_ms; }; // 0 = auto
static uint32_t net_beacon_cfg = 0;              // persisted setting; 0 = auto-by-SF

static uint32_t beacon_auto_ms(uint8_t sf) {     // ~constant duty across SFs
    switch (sf) {
        case 12: return 140000;
        case 11: return 75000;
        case 10: return 40000;
        case 9:  return 25000;
        case 8:  return 15000;
        default: return 10000;                   // SF5-7
    }
}
// The table above was sized at 250 kHz. Airtime grows as bandwidth shrinks, so scale the
// period by 250 kHz / BW (SF7 at 62.5 kHz: 40 s). At 10 s there, the 233-byte beacon kept
// each node on air about 7% of the time and one unicast in nine overlapped a beacon.
static uint32_t beacon_period_ms() {
    if (net_beacon_cfg) return net_beacon_cfg;
    uint32_t p = beacon_auto_ms(radio.config().sf), bw = radio.config().bw_hz;
    if (bw > 0 && bw < 250000) p = (uint32_t)((uint64_t)p * 250000 / bw);
    return p > 600000 ? 600000 : p;
}
static uint32_t beacon_jitter_ms()   { return beacon_period_ms() / 4; }
// Miss ~6 beacons (incl. jitter) before declaring a neighbour dead; routes ride
// the same horizon. At the old fixed numbers (10 s / 90 s) this is unchanged.
static uint32_t neighbor_timeout_ms() { uint32_t t = beacon_period_ms() * 9; return t < 90000 ? 90000 : t; }
// A beacon carries about two routes, in rotation, so a route learned from a neighbour is
// refreshed once per pass through that neighbour's table, not every beacon. Three times
// the neighbour timeout (27 beacon periods) covers a table of some 25 routes with margin
// for lost beacons. Routes through a neighbour that goes silent still go at once, with it.
static uint32_t route_timeout_ms()    { return neighbor_timeout_ms() * 3; }

static void net_cfg_load() {
    InternalFS.begin();   // idempotent (boot-order safe — see batt_cfg_load)
    NetStore rec;
    File f(InternalFS);
    if (!f.open(NET_PATH, FILE_O_READ)) return;
    int n = f.read((void*)&rec, sizeof(rec));
    f.close();
    if (n == (int)sizeof(rec) && rec.magic == NET_MAGIC) net_beacon_cfg = rec.beacon_ms;
}
static void net_cfg_save() {
    NetStore want; want.magic = NET_MAGIC; want.beacon_ms = net_beacon_cfg;
    store_save(NET_PATH, &want, sizeof(want));
}

// --- Node identity keypair (self-certifying id) ---
// Each node mints its OWN Ed25519 keypair once, at first boot, and persists it. The node id
// is blake2b(pubkey)[0:16] — self-certifying and collision-free. The secret key never leaves
// the node; it signs the node's own announces (see signed-announce work). This is independent
// of the *controller* pubkey (ctrl_pubkey), which authenticates inbound commands.
static const char     KEY_PATH[]  = "/agn_key.cfg";
static const uint32_t KEY_MAGIC   = 0x59454B41;   // "AKEY"
struct __attribute__((packed)) KeyStore { uint32_t magic; uint8_t sk[64]; uint8_t pk[32]; };
static uint8_t node_sk[64];
static uint8_t node_pk[32];
static bool    node_have_key = false;

#if defined(ESP32)
#  include <bootloader_random.h>
#endif
// Fill `buf` with hardware-TRNG entropy. A node with no real RNG must NOT mint a guessable
// key, so an unsupported target fails to BUILD rather than silently fall back to a PRNG.
// Called before the SoftDevice is enabled, so direct NRF_RNG access is safe (no sd_rand).
static void entropy_fill(uint8_t* buf, size_t n) {
#if defined(NRF_RNG)
    NRF_RNG->CONFIG = RNG_CONFIG_DERCEN_Msk;          // bias correction on
    NRF_RNG->TASKS_START = 1;
    for (size_t i = 0; i < n; i++) {
        NRF_RNG->EVENTS_VALRDY = 0;
        while (!NRF_RNG->EVENTS_VALRDY) { /* wait for a byte */ }
        buf[i] = (uint8_t)NRF_RNG->VALUE;
    }
    NRF_RNG->TASKS_STOP = 1;
#elif defined(ESP32)
    for (size_t i = 0; i < n; i += 4) {
        uint32_t r = esp_random();
        size_t c = (n - i >= 4) ? 4 : (n - i);
        memcpy(buf + i, &r, c);
    }
#else
    #error "no hardware TRNG for this target — node keygen would be insecure"
#endif
}

static bool key_cfg_load() {
    InternalFS.begin();
    KeyStore rec; File f(InternalFS);
    if (!f.open(KEY_PATH, FILE_O_READ)) return false;
    int n = f.read((void*)&rec, sizeof(rec)); f.close();
    if (n == (int)sizeof(rec) && rec.magic == KEY_MAGIC) {
        memcpy(node_sk, rec.sk, 64); memcpy(node_pk, rec.pk, 32);
        return true;
    }
    return false;
}

static void key_cfg_save() {
    KeyStore want; want.magic = KEY_MAGIC;
    memcpy(want.sk, node_sk, 64); memcpy(want.pk, node_pk, 32);
    store_save(KEY_PATH, &want, sizeof(want));
}

// Load the persisted keypair, or mint one on first boot, and return the self-certifying
// node id. A build-time -DAGN_NODE_ID=... still overrides for bench/debug (no keypair: the
// node can't sign its announces, but routing works).
static node_id_t node_key_init() {
    if ((uint32_t)AGN_NODE_ID != 0u) return nid_from_u32((uint32_t)AGN_NODE_ID);
    if (!key_cfg_load()) {
        uint8_t seed[32];
#if defined(ESP32)
        // Bluetooth is not on yet, and without a radio the chip's random numbers are only sure to be
        // random with this noise source. It borrows the ADC, which nothing uses this early.
        bootloader_random_enable();
        entropy_fill(seed, sizeof(seed));
        bootloader_random_disable();
#else
        entropy_fill(seed, sizeof(seed));
#endif
        crypto_ed25519_key_pair(node_sk, node_pk, seed);   // consumes (wipes) seed
        key_cfg_save();
    }
    node_have_key = true;
    return mesh::nid_from_pubkey(node_pk);
}

// --- Signed announces -----------------------------------------------------------
// A node signs its own announce (announce_sign/announce_verify in the codec) so peers —
// and, via the gateway console, the controller — can verify the id<->pubkey binding:
// id == blake2b(pubkey) AND a valid Ed25519 sig over the announce body.
//
// Identity directory: each id is verified ONCE (verify-once — the crypto runs only when a
// new/unverified id is first heard, not on every beacon). Separate from the routing tables
// (which still key on full NodeId); this is the firmware-local verified set.
static mesh::NodeTable id_table;

static uint32_t last_beacon_ms = 0;
static uint32_t schedule_next_beacon() {
    return millis() + beacon_period_ms() + (uint32_t)random(0, beacon_jitter_ms());
}
// Meeting a new neighbour, or one that restarted, brings our next beacon forward. Two
// nodes need a beacon each way before either can address the other (link aliases, and the report that gives a link its
// cost); on the plain schedule that took one to two periods, 40 to 90 s at 62.5 kHz/SF7.
// The early beacon goes 1-4 s from now, never within a quarter period of our previous
// one, so a node that keeps appearing and vanishing cannot make us talk more than that.
static void beacon_soon() {
    uint32_t at = millis() + 1000 + (uint32_t)random(0, 3000);
    uint32_t floor_ms = last_beacon_ms + beacon_period_ms() / 4;
    if (last_beacon_ms && (int32_t)(at - floor_ms) < 0) at = floor_ms + (uint32_t)random(0, 1000);
    if ((int32_t)(next_beacon_ms - at) > 0) next_beacon_ms = at;
}

// --- Outbound TX queue -----------------------------------------------------
// The radio sends one frame at a time (non-blocking). Beacons, data, forwards,
// ACKs and ARQ retransmits are all TX sources, so they enqueue here and a single
// pump drains to the radio whenever it's free. Keeps every path non-blocking and
// stops two sends from colliding mid-air.
static const uint8_t TXQ_DEPTH = 6;
struct TxItem { uint16_t len; uint8_t fast; uint8_t frame[1 + MAX_PAYLOAD]; };
static bool    txq_next_fast = false;  // the next frame pushed continues a burst: no contention wait
static TxItem  txq[TXQ_DEPTH];
static uint8_t txq_head = 0, txq_tail = 0, txq_count = 0;

static bool txq_push(const uint8_t* frame, uint16_t len) {
    if (txq_count >= TXQ_DEPTH || len > sizeof(txq[0].frame)) return false;
    txq[txq_tail].len = len;
    txq[txq_tail].fast = txq_next_fast; txq_next_fast = false;
    memcpy(txq[txq_tail].frame, frame, len);
    txq_tail = (uint8_t)((txq_tail + 1) % TXQ_DEPTH);
    txq_count++;
    return true;
}

// Bench event log (build with -DAGN_EVLOG): a ring of link-level events with ms
// timestamps, dumped and cleared by the `evlog` console command. Off in normal builds.
#ifdef AGN_EVLOG
struct EvRec { uint32_t t; char ev; uint8_t flags, seq, b4; uint16_t len; };
static EvRec   evlog[256];
static uint16_t evlog_n = 0;           // total recorded (ring index = n % 256)
static void ev(char e, const uint8_t* f, uint16_t len) {
    EvRec& r = evlog[evlog_n++ % 256];
    r.t = millis(); r.ev = e; r.len = len;
    r.flags = (f && len >= sizeof(LinkHeader)) ? f[offsetof(LinkHeader, flags)] : 0;
    r.seq   = (f && len >= sizeof(LinkHeader)) ? f[offsetof(LinkHeader, link_seq)] : 0;
    r.b4    = (f && len > sizeof(LinkHeader)) ? f[sizeof(LinkHeader)] : 0;
}
static uint8_t bench_sar_drop = 0;
#else
static inline void ev(char, const uint8_t*, uint16_t) {}
#endif

// On-air time of a `len`-byte frame at the active PHY (Semtech LoRa formula, explicit
// header, CRC on), in ms.
static uint32_t lora_airtime_ms(uint16_t len) {
    const RadioCfg& c = radio.config();
    float tsym = (float)(1UL << c.sf) * 1000.0f / (float)c.bw_hz;                 // ms
    int   de   = tsym > 16.0f ? 1 : 0;
    int   num  = 8 * (int)len - 4 * (int)c.sf + 28 + 16;
    int   den  = 4 * ((int)c.sf - 2 * de);
    int   nsym = 8 + (num > 0 ? ((num + den - 1) / den) * (int)c.cr : 0);
    return (uint32_t)(((float)c.preamble + 4.25f + (float)nsym) * tsym) + 1;
}

// ACK turnaround. After a frame that asks for a link ACK, the next hop needs the channel
// to answer. Sending our next frame straight away talks over that ACK: we miss the ACK
// and the peer, busy transmitting it, misses our frame. Every second frame of a burst
// was lost that way, and because all the retransmits fall due together they collided in
// the same pattern until ARQ gave up. So after an ACK_REQ frame the pump holds further
// frames until its ACK arrives or the ACK's airtime plus a turnaround margin has passed.
// ACKs we owe others are exempt and always go first: the peer is in the same hold.
static bool     txq_ack_wait = false;
static uint8_t  txq_ack_seq  = 0;
static bool     txq_ack_air  = false;  // the ACK_REQ frame is still being sent
static uint32_t txq_ack_t0   = 0;      // when it left the air
static uint32_t txq_holds = 0, txq_hold_acked = 0, txq_hold_expired = 0;   // `info` counters
static uint32_t txq_ack_hold_ms() { return lora_airtime_ms(HEADER_BYTES) * 3 / 2 + 120; }
// Relay turn. When the next hop is not the frame's destination, its link ACK means it is
// about to send the frame on, then wait for that hop's ACK. Our next frame would land on
// top of the forward: both nodes start within milliseconds, too close for a channel scan
// to catch, the relay misses ours while it transmits and its receiver gets both at once.
// (Bench, three boards: every fragment through a relay collided this way and a 380-byte
// packet took 18 s.) So after such an ACK we keep quiet for the forward's airtime and its
// ACK turnaround. Link ACKs we owe are exempt, as with the hold above.
static uint32_t txq_fwd_quiet_ms = 0;   // quiet time the frame on air will need, 0 if delivered by the next hop
static uint32_t txq_quiet_until  = 0;
static bool     txq_quiet        = false;
static uint32_t txq_relay_waits  = 0;   // `info` counter
static uint32_t txq_overheard_n = 0;    // `info` counter
static void txq_overheard(uint32_t quiet_ms) {
    uint32_t until = millis() + quiet_ms;
    if (!txq_quiet || (int32_t)(until - txq_quiet_until) > 0) { txq_quiet = true; txq_quiet_until = until; }
    txq_overheard_n++;
}
static void txq_ack_seen(uint8_t seq) {
    if (txq_ack_wait && seq == txq_ack_seq) {
        txq_ack_wait = false; txq_hold_acked++;
        if (txq_fwd_quiet_ms) { txq_quiet = true; txq_quiet_until = millis() + txq_fwd_quiet_ms; txq_relay_waits++; }
    }
}

static uint16_t txq_air_len = 0;       // length of the frame most recently handed to the radio

// ARQ retransmit timeout for a `len`-byte frame, scaled to the active PHY: its own airtime,
// the ACK turnaround, and a margin for the 250 ms ARQ tick and CAD backoff. The wait runs
// from the moment the pump hands the frame to the radio (arq.on_sent). arq_timeout_ms()
// adds the time to drain what is queued ahead; it is only the fallback deadline set when
// the frame is queued, in case it never reaches the radio.
// A fixed 5 s (sized for SF11) made a single lost frame at SF7 arrive seconds after the
// frames behind it. The random part keeps two nodes' retransmits from falling due together.
static uint32_t arq_sent_timeout_ms(uint16_t len) {
    return lora_airtime_ms(len) + txq_ack_hold_ms() + 300 + (uint32_t)random(0, 200);
}
static uint32_t arq_timeout_ms(uint16_t len) {
    uint32_t t = arq_sent_timeout_ms(len);
    if (radio.busy()) t += lora_airtime_ms(txq_air_len ? txq_air_len : HEADER_BYTES);
    for (uint8_t k = 0; k < txq_count; k++)
        t += lora_airtime_ms(txq[(txq_head + k) % TXQ_DEPTH].len) + txq_ack_hold_ms();
    return t;
}

// Contention window. When the channel goes quiet, every node with a frame waiting sees it
// at the same moment; a channel scan takes a few ms, so two of them scan, find it clear
// and transmit together. With traffic both ways between two nodes that happened again
// and again (each end fired right after the other's link ACK): 2 kB each way took
// 153-187 s, slower than through a relay. So a new frame waits until the channel has been
// quiet for a fixed gap plus a random number of slots, drawn per frame; whoever draws
// fewer goes first and the other hears its preamble. Link ACKs and the later frames of a
// burst skip the wait: they follow their predecessor closely, inside the fixed gap, so
// nobody else can get in between. A node whose channel has been quiet for a while sends
// at once.
static const uint32_t TXQ_GAP_MS = 50, TXQ_SLOT_MS = 30;
static const uint8_t  TXQ_SLOTS  = 6;
static uint32_t txq_last_busy = 0;      // last time the channel was in use (ours or heard)
static uint32_t txq_cw_ms     = 0;      // this frame's wait; 0 = not drawn yet
static void txq_pump() {
    if (radio.busy()) { txq_last_busy = millis(); return; }
    if (txq_ack_wait) {
        if (txq_ack_air) { txq_ack_air = false; txq_ack_t0 = millis(); }
        else if ((uint32_t)(millis() - txq_ack_t0) >= txq_ack_hold_ms()) { txq_ack_wait = false; txq_hold_expired++; ev('H', nullptr, txq_ack_seq); }
    }
    if (txq_count == 0) return;
    // A frame is arriving: keep ours queued, not parked in the radio. Parked, it would go
    // out the moment the channel clears, ahead of the link ACK we are about to owe, and
    // delay that ACK by a whole frame — past the sender's hold and retransmit timeout.
    if (radio.receiving()) { txq_last_busy = millis(); return; }
    uint8_t k = 0; bool is_ack = false;                    // first queued link ACK, if any
    for (; k < txq_count; k++) {
        const TxItem& it = txq[(txq_head + k) % TXQ_DEPTH];
        if (it.len >= sizeof(LinkHeader) && (it.frame[offsetof(LinkHeader, flags)] & LINK_FLAG_IS_ACK)) { is_ack = true; break; }
    }
    if (txq_quiet && (int32_t)(millis() - txq_quiet_until) >= 0) txq_quiet = false;
    if (!is_ack) { if (txq_ack_wait || txq_quiet) return; k = 0; }
    TxItem& it = txq[(txq_head + k) % TXQ_DEPTH];
    if (!is_ack && !it.fast) {
        if (!txq_cw_ms) txq_cw_ms = TXQ_GAP_MS + TXQ_SLOT_MS * (uint32_t)random(0, TXQ_SLOTS);
        uint32_t idle = millis() - txq_last_busy;
        if (idle < txq_cw_ms) return;
    }
    if (!radio.send(it.frame, it.len)) return;
    if (!is_ack) txq_cw_ms = 0;
    txq_air_len = it.len;
    ev('T', it.frame, it.len);
    if (!is_ack && it.len >= sizeof(LinkHeader) && (it.frame[offsetof(LinkHeader, flags)] & LINK_FLAG_ACK_REQ)) {
        txq_ack_wait = true; txq_ack_air = true; txq_holds++;
        txq_ack_seq = it.frame[offsetof(LinkHeader, link_seq)];
        // Each retransmit waits a random extra of up to one more frame-and-ACK time per
        // retry already made. Two nodes whose frames collided at a common neighbour
        // otherwise retry in step and collide again until both give up.
        uint8_t  tries = arq.retries_used(txq_ack_seq);
        uint32_t slot  = lora_airtime_ms(it.len) + txq_ack_hold_ms();
        arq.on_sent(txq_ack_seq, millis(),
                    arq_sent_timeout_ms(it.len) + (tries ? (uint32_t)random(0, (long)(tries * slot)) : 0));
        // Will the next hop have to send this on? (Its alias differs from the destination's.)
        txq_fwd_quiet_ms = 0;
        if (it.len >= HEADER_BYTES && router) {
            NetHeader nh; memcpy(&nh, it.frame + sizeof(LinkHeader), sizeof(nh));
            link_addr_t to = it.frame[offsetof(LinkHeader, next_hop)];
            if (!(nh.dst == NODE_ID_BROADCAST) && router->link_addr_for(nh.dst) != to)
                txq_fwd_quiet_ms = lora_airtime_ms(it.len) + txq_ack_hold_ms() + 100;
        }
    }
    for (uint8_t j = k; j > 0; j--)                        // close the gap an out-of-order ACK left
        txq[(txq_head + j) % TXQ_DEPTH] = txq[(txq_head + j - 1) % TXQ_DEPTH];
    txq_head = (uint8_t)((txq_head + 1) % TXQ_DEPTH);
    txq_count--;
}

// ARQ retransmit callback — re-enqueue the stored frame bytes verbatim.
static uint32_t diag_resends = 0;      // ARQ retransmits queued
static uint32_t diag_link_dups = 0;    // ACK_REQ frames heard twice: our ACK was lost or late
static bool arq_resend(void* /*ctx*/, const uint8_t* frame, uint16_t len) {
    // A copy still waiting in the queue will do: do not stack a second one behind it, and
    // do not count a retry that never reached the air. (Counted, a frame stuck behind a
    // busy channel was given up after one or two real transmissions.)
    for (uint8_t k = 0; k < txq_count; k++) {
        const TxItem& q = txq[(txq_head + k) % TXQ_DEPTH];
        if (q.len == len && memcmp(q.frame, frame, len) == 0) return false;
    }
    diag_resends++;
    ev('X', frame, len);
    return txq_push(frame, len);
}

// Send a frame addressed to a specific next hop. If the link header carries a real
// alias (not broadcast), stamp a link sequence + ACK request and hand it to the ARQ
// engine for retransmit; broadcast fallback frames go out unreliably.
static void tx_unicast(uint8_t* frame, uint16_t len, node_id_t next_hop, bool want_ack = true) {
    LinkHeader link;
    memcpy(&link, frame, sizeof(link));
    if (want_ack && link.next_hop != LINK_ADDR_BROADCAST) {
        uint8_t seq = arq.next_seq();
        link.link_seq = seq;
        link.flags   |= LINK_FLAG_ACK_REQ;
        memcpy(frame, &link, sizeof(link));
        uint32_t rto = arq_timeout_ms(len);                // before the push: backlog ahead of it
        txq_push(frame, len);
        arq.track(seq, next_hop, frame, len, millis(), rto);
    } else {
        txq_push(frame, len);
    }
}

// Send a tiny link-layer ACK for `seq` back to the previous hop `to`.
static void send_ack(node_id_t to, uint8_t seq) {
    uint8_t frame[HEADER_BYTES];
    link_addr_t na = router ? router->link_addr_for(to) : LINK_ADDR_NONE;

    LinkHeader link;
    link.prev_hop = router ? router->my_alias_for(to) : LINK_ADDR_NONE;
    link.next_hop = (na != LINK_ADDR_NONE) ? na : LINK_ADDR_BROADCAST;
    link.link_seq = seq;                 // echo the sequence being acknowledged
    link.flags    = LINK_FLAG_IS_ACK;

    NetHeader net;
    net.ver_type = net_ver_type(PKT_ACK);
    net.flags    = 0;
    net.ttl      = 1;                    // link-local, never relayed
    net.dst      = to;
    net.src      = my_id;
    net.pkt_id   = seq;

    memcpy(frame, &link, sizeof(link));
    memcpy(frame + sizeof(link), &net, sizeof(net));
    txq_push(frame, sizeof(frame));
}

// Assemble and transmit one beacon frame: LinkHeader + NetHeader + BeaconPayload.
static void send_beacon() {
    // Headers + BeaconPayload + the serialised routing announce (neighbour reports
    // + DV table). Sized to the radio's frame ceiling; the codec only fills what
    // fits (airtime budget, §2.4).
    uint8_t frame[1 + MAX_PAYLOAD];
    const uint16_t base = HEADER_BYTES + sizeof(BeaconPayload);

    LinkHeader link;
    link.prev_hop = LINK_ADDR_NONE;        // aliases negotiated per link in Phase 2
    link.next_hop = LINK_ADDR_BROADCAST;   // beacon = to every neighbour
    link.link_seq = (uint8_t)beacon_seq;
    link.flags    = 0;

    NetHeader net;
    net.ver_type = net_ver_type(PKT_BEACON);
    net.flags    = 0;
    net.ttl      = 1;                       // beacons are single-hop (neighbour discovery)
    net.dst      = NODE_ID_BROADCAST;
    net.src      = my_id;
    net.pkt_id   = beacon_seq;

    BeaconPayload pl;
    pl.hw_class = 0;                         // 0 = RAK4631
    // Battery rides the formerly-reserved byte: free 1-hop telemetry at beacon
    // cadence (feeds nbrdump/the map); multi-hop telemetry is Phase B's TELEM.
    pl.batt_pct_plus1 = batt_last_mv ? (uint8_t)(batt_pct(batt_last_mv) + 1) : 0;
    pl.uptime_s = (uint16_t)((millis() - boot_ms) / 1000u);

    memcpy(frame, &link, sizeof(link));
    memcpy(frame + sizeof(link), &net, sizeof(net));
    memcpy(frame + HEADER_BYTES, &pl, sizeof(pl));

    // Piggyback this node's announce so distance-vector + reverse-link quality
    // propagate.
    uint16_t ann_len = 0;
    mesh::Announce ann;
    // Reserve room for the identity tail when we can sign, so the announce never
    // crowds it out (graceful: fewer routes per beacon, never an overflow).
    const uint16_t ann_cap = (uint16_t)(sizeof(frame) - base
                                        - (node_have_key ? mesh::ANNOUNCE_SIG_TAIL : 0));
    if (router) {
        // Split the room between reports and routes (Router::reports_for). Both lists
        // rotate from beacon to beacon.
        const uint16_t room = (uint16_t)(ann_cap - mesh::ANNOUNCE_HDR_BYTES - mesh::ANNOUNCE_CAPS_BYTES);
        const uint16_t mr = router->reports_for(room);
        uint16_t nb = router->neighbors().count(); if (nb > mr) nb = mr;
        uint8_t  rf = (uint8_t)((room - nb * mesh::ANNOUNCE_REPORT_BYTES) / mesh::ANNOUNCE_ROUTE_BYTES);
        router->build_announce(ann, beacon_seq, (uint8_t)mr, rf);
        ann_len = mesh::announce_serialize(ann, frame + base, ann_cap);
    }
    uint16_t frame_len = base + ann_len;

    // Append [pubkey][sig] — the self-certifying identity tail (signed announce).
    if (node_have_key) {
        mesh::announce_sign(frame + base, ann_len, node_pk, node_sk, frame + frame_len);
        frame_len += mesh::ANNOUNCE_SIG_TAIL;
    }

    if (txq_push(frame, frame_len)) {
        if (trace_beacons) {
            char hdr[88]; char myidhx[33]; nid_hex(my_id, myidhx);
            snprintf(hdr, sizeof(hdr), "[TX] beacon seq=%u from %s  +announce %uB",
                     (unsigned)beacon_seq, myidhx, (unsigned)ann_len);
            Serial.println(hdr);
        }
        beacon_seq++;
        last_beacon_ms = millis() | 1;
        if (router) router->announced(ann, ann.n_reports);
    } else {
        Serial.println("[TX] queue full, beacon dropped");
    }
}

// Originate a unicast DATA packet toward `dst` carrying `payload` (opaque to the
// backbone, §2.5). `verbose` prints a per-packet TX line (off for bulk SAR sends).
static void send_data_bytes(node_id_t dst, const uint8_t* payload, uint16_t plen, bool verbose, bool want_ack = true) {
    uint8_t  frame[1 + MAX_PAYLOAD];
    if (plen > MAX_PAYLOAD - HEADER_BYTES) plen = MAX_PAYLOAD - HEADER_BYTES;

    // Directed link addressing: stamp the next hop's alias so only it acts. The
    // next hop toward dst is a direct neighbour; if its alias isn't negotiated yet,
    // fall back to broadcast so the frame still propagates during convergence.
    node_id_t   nh = router ? router->next_hop(dst) : node_id_t{};
    link_addr_t na = (router && !nh.is_zero()) ? router->link_addr_for(nh) : LINK_ADDR_NONE;
    LinkHeader  link;
    link.prev_hop = (router && !nh.is_zero()) ? router->my_alias_for(nh) : LINK_ADDR_NONE;
    link.next_hop = (na != LINK_ADDR_NONE) ? na : LINK_ADDR_BROADCAST;
    link.link_seq = (uint8_t)data_seq;
    link.flags    = 0;

    NetHeader  net;
    net.ver_type = net_ver_type(PKT_DATA);
    net.flags    = 0;
    net.ttl      = DEFAULT_TTL;
    net.dst      = dst;
    net.src      = my_id;
    net.pkt_id   = data_seq;

    memcpy(frame, &link, sizeof(link));
    memcpy(frame + sizeof(link), &net, sizeof(net));
    memcpy(frame + HEADER_BYTES, payload, plen);

    if (forwarder) forwarder->mark_seen(my_id, data_seq);  // ignore our own rebroadcast

    if (verbose) {
        char hdr[120]; char dsthx[33]; nid_hex(dst, dsthx); char nhhx[33]; nid_hex(nh, nhhx);
        snprintf(hdr, sizeof(hdr), "[TX] data  id=%u -> %s  (next hop %s alias %u)",
                 (unsigned)data_seq, dsthx, nhhx, (unsigned)link.next_hop);
        Serial.println(hdr);
    }
    tx_unicast(frame, HEADER_BYTES + plen, nh, want_ack);   // ARQ-tracked when directed
    data_seq++;
}

static void send_data(node_id_t dst, const char* msg) {
    send_data_bytes(dst, (const uint8_t*)msg, (uint16_t)strlen(msg), true);
}

// Relay a received frame onward toward `next` with TTL decremented to `out_ttl`.
// Re-stamps the link header for the NEW next hop (its own alias, sequence + ACK).
static void forward_frame(const uint8_t* buf, uint16_t len, node_id_t next, uint8_t out_ttl) {
    uint8_t frame[1 + MAX_PAYLOAD];
    if (len > sizeof(frame)) return;
    memcpy(frame, buf, len);

    LinkHeader link;
    memcpy(&link, frame, sizeof(link));
    link_addr_t na = router ? router->link_addr_for(next) : LINK_ADDR_NONE;
    link.prev_hop = router ? router->my_alias_for(next) : LINK_ADDR_NONE;
    link.next_hop = (na != LINK_ADDR_NONE) ? na : LINK_ADDR_BROADCAST;
    link.flags    = 0;                       // tx_unicast sets ACK_REQ/seq for this hop
    memcpy(frame, &link, sizeof(link));

    NetHeader net;
    memcpy(&net, frame + sizeof(LinkHeader), sizeof(net));
    net.ttl = out_ttl;
    memcpy(frame + sizeof(LinkHeader), &net, sizeof(net));

    // A relay sends a frame on straight after acknowledging it, and the node it came from
    // is keeping quiet for exactly that; no contention wait, or its quiet would run out.
    txq_next_fast = true;
    tx_unicast(frame, len, next);            // each hop runs its own ARQ
    txq_next_fast = false;
}

// --- distributed locator directory (Phase 2) ------------------------------------
// REGISTER/QUERY flood across the mesh, REPLY routes back by DV. The directory only
// answers "which node hosts identity X"; the mesh still routes on locators (node ids).
// See docs/identity-vs-locator.md.
static mesh::LocatorDir      locdir;
static mesh::LocatorResolver locres;
static uint16_t loc_epoch   = 0;            // per-boot nonce of this node as an id-owner
static uint16_t loc_seq     = 0;            // monotonic registration seq within this boot
static uint16_t loc_pktid   = 0;           // pkt_id space for loc packets we originate
static const uint16_t LOC_TTL_S      = 600;    // binding lifetime we advertise (s)
static const uint8_t  LOC_FLOOD_TTL  = 4;      // hop budget for REGISTER/QUERY floods
static const uint16_t LOC_RESOLVE_MS = 8000;   // give up on a QUERY after this
static const uint32_t LOC_REREG_MS   = 240000; // re-register cadence (< TTL, refresh)
static uint32_t next_rereg_ms = 0;
// A REGISTER flood is one unacked broadcast; if it's lost, peers wait the full
// LOC_REREG_MS for the refresh (observed live: a phone invisible for exactly 240 s
// after a reboot ate its flood). Fresh registrations therefore BURST: two extra
// floods over the next ~15 s so a single RF loss can't stall discovery.
static uint8_t  reg_burst_left = 0;
static uint32_t reg_burst_ms   = 0;

// Ids this node serves locally (a handful), re-registered periodically so they don't lapse.
struct LocReg { uint8_t id[mesh::LOC_ID_MAX]; uint8_t id_len; bool used; };
static LocReg my_regs[4];

// Dedup ring so a flooded REGISTER/QUERY isn't processed or re-flooded twice.
struct LocSeen { node_id_t src; uint16_t pid; bool used; };
static LocSeen loc_seen[16];
static uint8_t loc_seen_i = 0;
static bool loc_flood_seen(node_id_t src, uint16_t pid) {
    for (auto& s : loc_seen) if (s.used && s.src == src && s.pid == pid) return true;
    return false;
}
static void loc_flood_mark(node_id_t src, uint16_t pid) {
    loc_seen[loc_seen_i] = { src, pid, true };
    loc_seen_i = (uint8_t)((loc_seen_i + 1) % 16);
}
static void loc_id_hex(const uint8_t* id, uint8_t n, char* out) {
    for (uint8_t i = 0; i < n; i++) snprintf(out + 2 * i, 3, "%02X", id[i]);
    out[2 * n] = '\0';
}

// Broadcast a REGISTER/QUERY into the mesh (multi-hop flood, TTL-bounded).
static void send_loc_flood(const uint8_t* msg, uint16_t mlen, uint8_t ttl,
                           PacketType pt = PKT_LOC) {
    uint8_t frame[1 + MAX_PAYLOAD];
    if ((uint16_t)(HEADER_BYTES + mlen) > sizeof(frame)) return;
    LinkHeader link; link.prev_hop = LINK_ADDR_NONE; link.next_hop = LINK_ADDR_BROADCAST;
    link.link_seq = (uint8_t)loc_pktid; link.flags = 0;
    NetHeader net; net.ver_type = net_ver_type(pt); net.flags = 0; net.ttl = ttl;
    net.dst = NODE_ID_BROADCAST; net.src = my_id; net.pkt_id = loc_pktid;
    memcpy(frame, &link, sizeof(link));
    memcpy(frame + sizeof(link), &net, sizeof(net));
    memcpy(frame + HEADER_BYTES, msg, mlen);
    loc_flood_mark(my_id, loc_pktid);            // never re-process our own flood
    txq_push(frame, (uint16_t)(HEADER_BYTES + mlen));
    loc_pktid++;
}

// Re-broadcast a received flood with the hop budget decremented (multi-hop reach).
static void loc_reflood(const uint8_t* buf, uint16_t len, uint8_t out_ttl) {
    uint8_t frame[1 + MAX_PAYLOAD];
    if (len > sizeof(frame)) return;
    memcpy(frame, buf, len);
    LinkHeader link; memcpy(&link, frame, sizeof(link));
    link.prev_hop = LINK_ADDR_NONE; link.next_hop = LINK_ADDR_BROADCAST; link.flags = 0;
    memcpy(frame, &link, sizeof(link));
    NetHeader net; memcpy(&net, frame + sizeof(LinkHeader), sizeof(net));
    net.ttl = out_ttl; memcpy(frame + sizeof(LinkHeader), &net, sizeof(net));
    txq_push(frame, len);
}

// Send a REPLY back to the asker — DV-routed unicast, exactly like DATA.
static void send_loc_unicast(node_id_t dst, const uint8_t* msg, uint16_t mlen,
                             PacketType pt = PKT_LOC) {
    uint8_t frame[1 + MAX_PAYLOAD];
    if (mlen > MAX_PAYLOAD - HEADER_BYTES) return;
    node_id_t   nh = router ? router->next_hop(dst) : node_id_t{};
    link_addr_t na = (router && !nh.is_zero()) ? router->link_addr_for(nh) : LINK_ADDR_NONE;
    LinkHeader link;
    link.prev_hop = (router && !nh.is_zero()) ? router->my_alias_for(nh) : LINK_ADDR_NONE;
    link.next_hop = (na != LINK_ADDR_NONE) ? na : LINK_ADDR_BROADCAST;
    link.link_seq = (uint8_t)loc_pktid; link.flags = 0;
    NetHeader net; net.ver_type = net_ver_type(pt); net.flags = 0; net.ttl = DEFAULT_TTL;
    net.dst = dst; net.src = my_id; net.pkt_id = loc_pktid;
    memcpy(frame, &link, sizeof(link));
    memcpy(frame + sizeof(link), &net, sizeof(net));
    memcpy(frame + HEADER_BYTES, msg, mlen);
    if (forwarder) forwarder->mark_seen(my_id, loc_pktid);   // ignore our own rebroadcast
    tx_unicast(frame, (uint16_t)(HEADER_BYTES + mlen), nh);
    loc_pktid++;
}

// Register an opaque id as served by THIS node: cache locally + flood a REGISTER.
static void loc_register(const uint8_t* id, uint8_t id_len) {
    if (id_len == 0 || id_len > mesh::LOC_ID_MAX) return;
    if (loc_epoch == 0) { loc_epoch = (uint16_t)((uint32_t)micros() ^ nid_fold(my_id)); if (!loc_epoch) loc_epoch = 1; }
    uint16_t seq = ++loc_seq;
    int slot = -1;
    for (int i = 0; i < 4; i++) {
        if (my_regs[i].used && my_regs[i].id_len == id_len && memcmp(my_regs[i].id, id, id_len) == 0) { slot = i; break; }
        if (slot < 0 && !my_regs[i].used) slot = i;
    }
    if (slot >= 0) { my_regs[slot].used = true; my_regs[slot].id_len = id_len; memcpy(my_regs[slot].id, id, id_len); }
    locdir.upsert(id, id_len, my_id, loc_epoch, seq, LOC_TTL_S, millis());
    uint8_t msg[8 + mesh::LOC_ID_MAX];
    uint16_t mlen = mesh::loc_build_register(loc_epoch, seq, LOC_TTL_S, id, id_len, msg, sizeof(msg));
    if (mlen) send_loc_flood(msg, mlen, LOC_FLOOD_TTL);
}

// Resolve an id to its serving node. Cache hit -> answer `sink` now; miss -> flood a
// QUERY (the REPLY prints `loc <id> <node>` asynchronously via on_rx).
static void loc_resolve(const uint8_t* id, uint8_t id_len, Print* sink) {
    node_id_t loc = {};
    if (locdir.lookup(id, id_len, &loc, millis())) {
        char hx[2 * mesh::LOC_ID_MAX + 1]; loc_id_hex(id, id_len, hx);
        char lochx[33]; nid_hex(loc, lochx);
        char line[96]; snprintf(line, sizeof(line), "loc %s %s", hx, lochx);
        sink->println(line);
        return;
    }
    uint16_t qid = locres.begin(id, id_len, millis(), LOC_RESOLVE_MS);
    if (!qid) { sink->println("loc busy"); return; }
    uint8_t msg[4 + mesh::LOC_ID_MAX];
    uint16_t mlen = mesh::loc_build_query(qid, id, id_len, msg, sizeof(msg));
    if (mlen) send_loc_flood(msg, mlen, LOC_FLOOD_TTL);   // answer arrives async (or times out)
}

static void loc_dirdump(Print* sink) {
    mesh::LocatorDir::View v[mesh::LOC_DIR_CAP];
    uint16_t n = locdir.snapshot(v, mesh::LOC_DIR_CAP, millis());
    char line[96]; snprintf(line, sizeof(line), "[dir] %u binding(s):", (unsigned)n); sink->println(line);
    for (uint16_t i = 0; i < n; i++) {
        char hx[2 * mesh::LOC_ID_MAX + 1]; loc_id_hex(v[i].id, v[i].id_len, hx);
        char lochx[33]; nid_hex(v[i].loc, lochx);
        snprintf(line, sizeof(line), "  %s -> %s  ttl=%us", hx, lochx, (unsigned)v[i].ttl_s);
        sink->println(line);
    }
}

// Push notification (distributed lookup, phone↔phone discovery): when this node LEARNS
// a binding from the network, tell the attached client unsolicited, using the exact
// `loc <id> <node>` line a resolve returns — so an app discovers newly registered peers
// the moment the REGISTER flood arrives, without polling dirdump. Sent to the BLE client
// when one is connected AND always to USB (the desktop interface parses the same line).
static void loc_push_notify(const uint8_t* id, uint8_t id_len, node_id_t loc) {
    char hx[2 * mesh::LOC_ID_MAX + 1]; loc_id_hex(id, id_len, hx);
    char lochx[33]; nid_hex(loc, lochx);
    char line[96]; snprintf(line, sizeof(line), "loc %s %s", hx, lochx);
#ifdef AGN_BLE
    if (ble_connected && !ble_rnode_on()) bleuart.println(line);
#endif
    Serial.println(line);
}

// Initial sync for a freshly attached BLE client: emit every live binding as the same
// `loc <id> <node>` line as a push/reply, so the client starts with the full directory
// and the pushes keep it current — no dirdump polling. (Called from ble_evt_drain once
// the client's notify subscription is up.)
static void loc_dump_to_client() {
#ifdef AGN_BLE
    static mesh::LocatorDir::View v[mesh::LOC_DIR_CAP];   // static: off the loop stack
    uint16_t n = locdir.snapshot(v, mesh::LOC_DIR_CAP, millis());
    for (uint16_t i = 0; i < n; i++) {
        // Skip ids this node's own client registered: handing a client its own binding
        // invites it to "discover" itself and unicast announces at its own node — which
        // used to vanish into the RF echo filter (BR-5). Defense in depth with the app's
        // own self-filter and the tunnel loopback.
        bool own = false;
        for (auto& r : my_regs)
            if (r.used && r.id_len == v[i].id_len && memcmp(r.id, v[i].id, r.id_len) == 0) { own = true; break; }
        if (own) continue;
        char hx[2 * mesh::LOC_ID_MAX + 1]; loc_id_hex(v[i].id, v[i].id_len, hx);
        char lochx[33]; nid_hex(v[i].loc, lochx);
        char line[96]; snprintf(line, sizeof(line), "loc %s %s", hx, lochx);
        bleuart.println(line);
    }
#endif
}

// Handle a received PKT_LOC frame (REGISTER/QUERY flood, or REPLY unicast).
// --- Tier-1 signed control plane (lib/mesh/control), power-first --------------
// The controller's Ed25519 public key is PROVISIONED per node (`ctrlkey <64hex>`,
// at install over USB/BLE) and persisted with the replay counter. No key = no
// control surface at all. Power DECREASES apply provisionally and auto-revert in
// 60 s unless a signed CONFIRM lands — a remote command must never be able to
// strand the node it talks to.
static const char     CTRL_PATH[]  = "/agn_ctrl.cfg";
static const uint32_t CTRL_MAGIC   = 0x4C434741;   // "AGCL"
struct __attribute__((packed)) CtrlStore { uint32_t magic; uint8_t pubkey[32]; uint32_t counter; };
static bool     ctrl_have_key = false;
static uint8_t  ctrl_pubkey[32];
static uint32_t ctrl_counter = 0;          // replay floor (persisted)
static int8_t   ctrl_revert_dbm = 0;       // dead-man: power to restore
static int8_t   ctrl_pending_dbm = 0;      // the provisional value awaiting CONFIRM
static uint32_t ctrl_revert_ms = 0;        // 0 = disarmed
static const uint32_t CTRL_REVERT_WINDOW_MS = 60000;

// Heartbeat watchdog (#3). Control-plane power is runtime-only (#2), so a permanently
// absent controller could leave a node stuck at the last (low) power it was sent. If no
// valid control command arrives for CTRL_HEARTBEAT_MS, restore the saved (flash) default
// power at runtime — the loud value the node boots with.
static const uint32_t CTRL_HEARTBEAT_MS = 6UL * 3600UL * 1000UL;  // 6 h
static bool     ctrl_power_managed = false;   // control plane has set runtime power
static uint32_t ctrl_contact_ms    = 0;       // millis() of the last accepted command

// Block dead-man: a signed BLOCK auto-expires unless renewed, so a stale block can never
// permanently partition the mesh (mirrors the power revert rail). The controller renews
// by re-sending BLOCK before expiry; UNBLOCK clears immediately. Parallel to the router's
// blocked list (same MAX_BLOCKED capacity), keyed by victim id.
static const uint8_t CTRL_BLOCK_TTL_DEFAULT_MIN = 30;
static const uint8_t CTRL_BLOCK_TTL_MAX_MIN     = 120;
struct BlockTtl { node_id_t victim; uint32_t expiry_ms; };
static BlockTtl ctrl_blk[mesh::MAX_BLOCKED];   // zero-initialised: victim 0 / expiry 0 = free

static void ctrl_blk_set(node_id_t victim, uint8_t ttl_min) {
    uint32_t exp = millis() + (uint32_t)ttl_min * 60000u;
    if (!exp) exp = 1;                         // 0 means "free" — never store it
    int free = -1;
    for (uint8_t i = 0; i < mesh::MAX_BLOCKED; i++) {
        if (ctrl_blk[i].expiry_ms && ctrl_blk[i].victim == victim) { ctrl_blk[i].expiry_ms = exp; return; }
        if (!ctrl_blk[i].expiry_ms && free < 0) free = i;
    }
    if (free >= 0) { ctrl_blk[free].victim = victim; ctrl_blk[free].expiry_ms = exp; }
}

static void ctrl_blk_clear(node_id_t victim) {
    for (uint8_t i = 0; i < mesh::MAX_BLOCKED; i++)
        if (ctrl_blk[i].victim == victim) { ctrl_blk[i].victim = node_id_t{}; ctrl_blk[i].expiry_ms = 0; }
}

// Called each loop: drop blocks whose TTL elapsed (the dead-man firing).
static void ctrl_blk_sweep() {
    if (!router) return;
    uint32_t now = millis();
    for (uint8_t i = 0; i < mesh::MAX_BLOCKED; i++) {
        if (ctrl_blk[i].expiry_ms && (int32_t)(now - ctrl_blk[i].expiry_ms) >= 0) {
            router->unblock(ctrl_blk[i].victim);
            char l[80]; char vichx[33]; nid_hex(ctrl_blk[i].victim, vichx);
            snprintf(l, sizeof(l), "[ctrl] BLOCK ttl expired -> unblocked %s", vichx);
            g_con->println(l);
            ctrl_blk[i].victim = node_id_t{}; ctrl_blk[i].expiry_ms = 0;
        }
    }
}

static void ctrl_cfg_load() {
    InternalFS.begin();
    CtrlStore rec;
    File f(InternalFS);
    if (!f.open(CTRL_PATH, FILE_O_READ)) return;
    int n = f.read((void*)&rec, sizeof(rec));
    f.close();
    if (n == (int)sizeof(rec) && rec.magic == CTRL_MAGIC) {
        memcpy(ctrl_pubkey, rec.pubkey, 32);
        ctrl_counter = rec.counter;
        ctrl_have_key = true;
    }
}
static void ctrl_cfg_save() {
    CtrlStore want; want.magic = CTRL_MAGIC;
    memcpy(want.pubkey, ctrl_pubkey, 32); want.counter = ctrl_counter;
    store_save(CTRL_PATH, &want, sizeof(want));
}

static void ctrl_apply_power(int8_t dbm, bool persist) {
    RadioCfg c = radio.config();
    c.power_dbm = dbm;
    if (radio.apply_config(c) == RADIOLIB_ERR_NONE) {
        rf_work = c;
        if (persist) rf_save(c);
    }
}

// Heartbeat watchdog (#3): if the controller has gone silent for CTRL_HEARTBEAT_MS while
// it was managing our (runtime-only) power, restore the saved flash default — the loud
// value we'd boot with — so a dead controller can't strand us low forever.
static void ctrl_heartbeat_sweep() {
    if (!ctrl_power_managed) return;
    if ((int32_t)(millis() - (ctrl_contact_ms + CTRL_HEARTBEAT_MS)) < 0) return;  // still in window
    RadioCfg fcfg;
    int8_t def = rf_read(fcfg) ? fcfg.power_dbm : (int8_t)PHY_TX_POWER_DBM;
    if (radio.config().power_dbm != def) {
        ctrl_apply_power(def, false);   // restore at runtime; flash already holds it
        char l[80];
        snprintf(l, sizeof(l), "[ctrl] no controller for %lus -> power restored to default %ddBm",
                 (unsigned long)(CTRL_HEARTBEAT_MS / 1000), (int)def);
        g_con->println(l);
    }
    ctrl_power_managed = false;   // disarm until the controller returns
}

// Apply a signature-verified command and ack the controller. reply_to==my_id
// means a local self-loopback (ack goes to the console, not the air).
static void ctrl_apply_verified(const mesh::CtrlMsg& m, node_id_t reply_to) {
    char line[96];
    ctrl_counter = m.counter; ctrl_cfg_save();   // advance the replay floor
    ctrl_contact_ms = millis();                  // controller is alive (heartbeat #3)
    bool local = (reply_to == my_id);
    auto ack = [&](int8_t applied, uint8_t prov) {
        if (local) return;                       // self-loopback: console line below suffices
        uint8_t a[mesh::CTRL_ACK_BYTES];
        uint16_t an = mesh::ctrl_build_ack(m.cmd, my_id, applied, prov, m.counter, a, sizeof(a));
        if (an) send_loc_unicast(reply_to, a, an, PKT_CONTROL);
    };
    if (m.cmd == mesh::CTRL_SET) {
        // One persisted setting. ACK: applied = the key, provisional = 0. A value the node
        // will not accept is logged and not acknowledged, like any other refusal.
        const uint8_t* v = m.val;
        uint16_t u0 = (uint16_t)(v[0] | (v[1] << 8)), u1 = (uint16_t)(v[2] | (v[3] << 8));
        bool ok = true;
        switch (m.key) {
        case mesh::CTRL_SET_REBOOT:
            reboot_at = millis() + 3000;         // after the ACK has drained
            break;
        case mesh::CTRL_SET_NAME: {
            uint8_t n = 0;
            while (n < AGN_NAME_MAX && v[n]) { if (v[n] < 0x20 || v[n] == 0x7F) ok = false; n++; }
            if (!ok) break;
            memcpy(node_name, v, n); node_name[n] = 0;
            node_cfg_save(); ble_rename();
            break; }
        case mesh::CTRL_SET_BEACON:
            if (u0 != 0 && (u0 < 5 || u0 > 600)) { ok = false; break; }
            net_beacon_cfg = (uint32_t)u0 * 1000; net_cfg_save();
            break;
        case mesh::CTRL_SET_SLEEP:
            pwr_sleep = v[0] != 0; pwr_cfg_save();
            break;
        case mesh::CTRL_SET_LOWBATT:
            ok = pwr_set_lowbatt(u0, u1);
            if (ok) pwr_cfg_save();
            break;
        case mesh::CTRL_SET_CTRLKEY: {
            // Signed by the key it replaces. All-zero is refused: it would lock the node
            // to a key nobody holds.
            bool zero = true;
            for (uint8_t i = 0; i < 32; i++) if (v[i]) zero = false;
            if (zero) { ok = false; break; }
            memcpy(ctrl_pubkey, v, 32); ctrl_cfg_save();
            break; }
        case mesh::CTRL_SET_LOC: {
            bool none = !v[0] && !v[1] && !v[2] && !v[3];
            uint32_t c = mesh::cell_read(v);
            ok = none || c;
            if (ok) loc_set(c);
            break; }
#ifdef AGN_FW_LOADER
        case mesh::CTRL_SET_FW:   ok = fwx_manifest(v); break;
        case mesh::CTRL_SET_FWGO: ok = fwx_go(v);       break;
#endif
        default: ok = false;
        }
        snprintf(line, sizeof(line), "[ctrl] SET key=%u %s (counter=%lu)", (unsigned)m.key,
                 ok ? "applied" : "REFUSED", (unsigned long)m.counter);
        g_con->println(line);
        if (ok) ack((int8_t)m.key, 0);
        return;
    }
    if (m.cmd == mesh::CTRL_POWER) {
        // Control-plane power is RUNTIME-ONLY: we never persist it to flash. Flash keeps
        // the operator's high default (set via the local `rf power` console); the node
        // boots loud, the controller trims it back down each session, and a permanently
        // absent controller is caught by the heartbeat watchdog below (restores the saved
        // default). This is the "leave flash high, retune on rejoin" model.
        int8_t cur = radio.config().power_dbm;
        int8_t want = m.arg;
        if (want > LORA_MAX_TX_POWER_DBM) want = LORA_MAX_TX_POWER_DBM;
        uint8_t prov = 0;
        if (want < cur) {                        // dead-man: lowering can strand us
            ctrl_revert_dbm = cur; ctrl_pending_dbm = want;
            ctrl_revert_ms = millis() + CTRL_REVERT_WINDOW_MS;
            ctrl_apply_power(want, false);
            prov = 1;
        } else {
            ctrl_apply_power(want, false);       // runtime-only (was persisted; now #2)
            ctrl_revert_ms = 0;
        }
        ctrl_power_managed = true;               // arm the no-controller heartbeat watchdog
        snprintf(line, sizeof(line), "[ctrl] POWER %d dBm applied%s runtime-only (counter=%lu)",
                 (int)want, prov ? " PROVISIONALLY (60s revert)" : "", (unsigned long)m.counter);
        Serial.println(line);
        ack(want, prov);
    } else if (m.cmd == mesh::CTRL_CONFIRM) {
        if (ctrl_revert_ms && m.arg == ctrl_pending_dbm) {
            ctrl_revert_ms = 0;
            ctrl_apply_power(ctrl_pending_dbm, false);   // keep at runtime, do NOT persist (#2)
            Serial.println("[ctrl] CONFIRM — runtime power kept (flash default unchanged)");
            ack(ctrl_pending_dbm, 0);
        }
    } else if (m.cmd == mesh::CTRL_BLOCK) {
        // Block the recipient's link to the victim (m.aux), TTL-bounded so a stale block
        // can never permanently partition the mesh. Renewed by re-BLOCK; cleared by
        // UNBLOCK or expiry (ctrl_blk_sweep). provisional=1 advertises the auto-revert.
        if (router && !m.aux.is_zero() && m.aux != my_id) {
            uint8_t ttl = m.arg > 0 ? (uint8_t)m.arg : CTRL_BLOCK_TTL_DEFAULT_MIN;
            if (ttl > CTRL_BLOCK_TTL_MAX_MIN) ttl = CTRL_BLOCK_TTL_MAX_MIN;
            bool ok = router->block(m.aux);
            if (ok) ctrl_blk_set(m.aux, ttl);
            char auxhx[33]; nid_hex(m.aux, auxhx);
            snprintf(line, sizeof(line), "[ctrl] BLOCK %s %s (ttl %um, counter=%lu)",
                     auxhx, ok ? "applied" : "FAILED(full)",
                     (unsigned)ttl, (unsigned long)m.counter);
            Serial.println(line);
            ack(ok ? 1 : 0, 1);
        }
    } else if (m.cmd == mesh::CTRL_UNBLOCK) {
        if (router && !m.aux.is_zero()) {
            router->unblock(m.aux);
            ctrl_blk_clear(m.aux);
            char auxhx[33]; nid_hex(m.aux, auxhx);
            snprintf(line, sizeof(line), "[ctrl] UNBLOCK %s (counter=%lu)",
                     auxhx, (unsigned long)m.counter);
            Serial.println(line);
            ack(0, 0);
        }
    } else if (m.cmd == mesh::CTRL_BLE) {
        // Remote BLE toggle (arg: 1=on, 0=off). OFF applies live; ON requires a REBOOT.
        // Runtime SoftDevice enable (ble_setup -> Bluefruit.begin) is unreliable on these boards
        // even from the loop — but the BOOT path brings BLE up cleanly. So ON persists enabled=1
        // and reboots; OFF stops advertising in place. (Meshtastic likewise reboots after config.)
#ifdef AGN_BLE
        bool on = (m.arg != 0);
        // BOTH directions apply via REBOOT. Runtime SoftDevice toggling from the control path is
        // unreliable (on never advertised; a live off worked only intermittently), but the boot
        // path is deterministic: persist enabled=on, ack, reboot — on=advertise, off=stay down.
        if (!on) ble_stop_adv();      // best-effort immediate stop; the reboot is the real guarantee
        ble_advertising = on;         // cfg_save persists `enabled` from this; boot applies it
        cfg_save();
        reboot_at = millis() + 3000;  // reboot after the ack drains the TX queue
        snprintf(line, sizeof(line), "[ctrl] BLE %s — rebooting (counter=%lu)",
                 on ? "on" : "off", (unsigned long)m.counter);
        Serial.println(line);
        ack(on ? 1 : 0, 0);
#endif
    } else if (m.cmd == mesh::CTRL_RETUNE) {
        // Remote PHY retune (docs/remote-config.md §3). Atomic: unpack the signed PHY blob,
        // apply via the same seam the console uses, persist. PHY only — power stays under
        // CTRL_POWER. NO firmware auto-revert: a failed retune is recovered by the operational
        // BLE-rescue + reconcile + field-fix (§4), the gate the controller drives.
        const uint8_t* p = m.cfg;
        RadioCfg c = radio.config();          // start from current so power_dbm is preserved
        c.freq_hz  = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        c.bw_hz    = (uint32_t)p[4] | ((uint32_t)p[5] << 8) | ((uint32_t)p[6] << 16) | ((uint32_t)p[7] << 24);
        c.sf       = p[8];
        c.cr       = p[9];
        c.sync     = p[10];
        c.preamble = (uint16_t)(p[11] | (p[12] << 8));
        char l[128];
        // Validate critical params — a malformed (but validly signed) retune must not brick the radio.
        if (!(c.sf >= 5 && c.sf <= 12 && c.cr >= 5 && c.cr <= 8 && c.freq_hz && c.bw_hz)) {
            snprintf(l, sizeof(l), "[ctrl] RETUNE rejected: bad PHY (sf=%u cr=%u freq=%lu bw=%lu)",
                     (unsigned)c.sf, (unsigned)c.cr, (unsigned long)c.freq_hz, (unsigned long)c.bw_hz);
            Serial.println(l);
            ack(0, 0);
        } else {
            // Stage the new PHY to flash and REBOOT to apply it — don't retune live (unreliable
            // mid-operation; the boot path applies the persisted PHY cleanly). Also turn BLE ON so
            // a retune that breaks mesh connectivity is recoverable over BLE rescue (remote-config §4).
            rf_save(c);                       // persist the new PHY (applied on the reboot below)
#ifdef AGN_BLE
            ble_advertising = true; cfg_save();   // BLE-on rescue across the retune reboot
#endif
            snprintf(l, sizeof(l), "[ctrl] RETUNE staged freq=%lu bw=%lu sf=%u cr=%u sync=0x%02X pre=%u — rebooting (counter=%lu)",
                     (unsigned long)c.freq_hz, (unsigned long)c.bw_hz, (unsigned)c.sf, (unsigned)c.cr,
                     (unsigned)c.sync, (unsigned)c.preamble, (unsigned long)m.counter);
            Serial.println(l);
            ack(1, 0);                        // acks on the CURRENT (pre-retune) PHY before the reboot
            reboot_at = millis() + 3000;
        }
    }
}

static void on_control_rx(const uint8_t* buf, uint16_t len, const NetHeader& net, const LinkHeader& lh) {
    const uint8_t* pay = buf + HEADER_BYTES;
    uint16_t plen = (uint16_t)(len - HEADER_BYTES);
    char line[96];

    if (net.dst == NODE_ID_BROADCAST) {                  // signed COMMAND flood
        if (loc_flood_seen(net.src, net.pkt_id)) return;
        loc_flood_mark(net.src, net.pkt_id);
        mesh::CtrlMsg m;
        // Parse cheaply for the target BEFORE the (expensive) signature check so
        // bystander nodes don't burn ~100 ms of Ed25519 per flooded command —
        // the TARGET verifies; everyone else just refloods.
        bool for_me = plen >= mesh::CTRL_MSG_BYTES && ctrl_have_key;
        if (for_me) {
            node_id_t tgt; memcpy(&tgt, pay + 2, sizeof(tgt));
            for_me = (tgt == my_id);
        }
        if (for_me) {
            mesh::CtrlVerdict v = mesh::ctrl_verify(pay, plen, ctrl_pubkey, ctrl_counter, &m);
            if (v != mesh::CTRL_OK) {
                // Log locally, NEVER ack a failure (no auth oracle on the air).
                snprintf(line, sizeof(line), "[ctrl] REJECTED verdict=%u from flood id=%u",
                         (unsigned)v, (unsigned)net.pkt_id);
                Serial.println(line);
            } else {
                ctrl_apply_verified(m, net.src);     // advances counter, applies, acks
            }
        }
        if (net.ttl > 1) loc_reflood(buf, len, (uint8_t)(net.ttl - 1));
        return;
    }

    // Unicast: an ACK coming back to the controller's gateway — deliver or forward.
    if (!forwarder) return;
    mesh::PacketRef p{ net.src, net.dst, net.pkt_id, net.ttl };
    mesh::Decision d = forwarder->decide(p);
    if (d.action == mesh::Action::DELIVER) {
        mesh::CtrlAck a;
        if (mesh::ctrl_parse_ack(pay, plen, &a)) {
            char orighx[33]; nid_hex(a.origin, orighx);
            snprintf(line, sizeof(line), "[ctrl] ack %s cmd=%u applied=%d provisional=%u counter=%lu",
                     orighx, (unsigned)a.cmd, (int)a.applied,
                     (unsigned)a.provisional, (unsigned long)a.counter);
#ifdef AGN_BLE
            if (ble_connected && !ble_rnode_on()) bleuart.println(line);
#endif
            Serial.println(line);
        }
    } else if (d.action == mesh::Action::FORWARD && lh.next_hop != LINK_ADDR_BROADCAST) {
        forward_frame(buf, len, d.next_hop, d.out_ttl);
    }
}

// --- sparse telemetry: BATT flood + STATUS query/reply (lib/mesh/telemetry) ----
static mesh::TelemCache telem_cache;
static uint32_t next_batt_flood_ms = 0;     // ~6 h jittered; first report ~2 min after boot
static bool     cell_flood = false;         // a changed location goes out with the next one
static uint32_t last_status_reply_ms = 0;   // rate limit BY TARGET: one reply / 30 s, any asker
static const uint32_t TELEM_BATT_PERIOD_MS  = 6UL * 3600UL * 1000UL;
static const uint32_t STATUS_REPLY_COOLDOWN_MS = 30000;

static void telem_flood_batt() {
    // Uncalibrated: battery unknown (0), sent only for the sake of the location.
    uint8_t pp1 = batt_last_mv ? (uint8_t)(batt_pct(batt_last_mv) + 1) : 0;
    uint8_t m[8];
    uint16_t n = mesh::telem_build_batt(batt_last_mv, pp1, my_cell, m, sizeof(m));
    if (n) send_loc_flood(m, n, DEFAULT_TTL, PKT_TELEM);
    telem_cache.upsert(my_id, batt_last_mv, pp1, my_cell, millis());
}

// What this node is: a companion if a phone or computer can attach to it (RNode mode or
// Bluetooth is on), otherwise a repeater. Nothing to set: it follows from those two.
static bool node_companion() {
#ifdef AGN_BLE
    if (ble_advertising) return true;
#endif
    return kiss_mode || kiss_pause.active();
}

// `[loc] <id> cell=<6 characters>|none`, the line the controller and the set-up page read.
static const char* loc_line(node_id_t id, uint32_t cell, char* l, size_t cap) {
    char hx[33], t[mesh::CELL_TEXT + 1]; nid_hex(id, hx);
    snprintf(l, cap, "[loc] %s cell=%s", hx, mesh::cell_text(cell, t));
    return l;
}

static void telem_print_status(node_id_t origin, const mesh::TelemMsg& m) {
    char line[160]; char orighx[33]; nid_hex(origin, orighx);
    loc_line(origin, m.cell, line, sizeof(line));       // before [status], whose `nbr` lines must follow it
#ifdef AGN_BLE
    if (ble_connected && !ble_rnode_on()) bleuart.println(line);
#endif
    Serial.println(line);
    if (m.has_settings) {   // `[set] <id> lowbatt=<cut>/<resume>|off beacon=<s>|auto sleep=0|1 [board=<name>|#<number>]`
        char lb[16], bc[8];
        if (m.cut_mv) snprintf(lb, sizeof(lb), "%u/%u", (unsigned)m.cut_mv, (unsigned)m.resume_mv);
        else snprintf(lb, sizeof(lb), "off");
        if (m.beacon_s) snprintf(bc, sizeof(bc), "%u", (unsigned)m.beacon_s);
        else snprintf(bc, sizeof(bc), "auto");
        snprintf(line, sizeof(line), "[set] %s lowbatt=%s beacon=%s sleep=%u", orighx, lb, bc, m.sleep ? 1u : 0u);
        if (m.board) {      // by number when it is newer than this firmware's list
            size_t k = strlen(line); const char* bn = mesh::board_name(m.board);
            if (bn) snprintf(line + k, sizeof(line) - k, " board=%s", bn);
            else snprintf(line + k, sizeof(line) - k, " board=#%u", (unsigned)m.board);
        }
#ifdef AGN_BLE
        if (ble_connected && !ble_rnode_on()) bleuart.println(line);
#endif
        Serial.println(line);
    }
    const char* role = (m.flags & (mesh::TELEM_FLAG_COMPANION | mesh::TELEM_FLAG_BLE)) ? "companion" : "repeater";
    unsigned ble = (m.flags & mesh::TELEM_FLAG_BLE) ? 1u : 0u;
    // `name=` is LAST because a friendly name may contain spaces (controller captures to EOL).
    if (m.pct_plus1)
        snprintf(line, sizeof(line), "[status] %s fw=%s up=%umin sf=%u pwr=%d batt=%umV/%u%% role=%s ble=%u name=%s",
                 orighx, m.fw, (unsigned)m.uptime_min, (unsigned)m.sf,
                 (int)m.power_dbm, (unsigned)m.mv, (unsigned)(m.pct_plus1 - 1), role, ble, m.name);
    else
        snprintf(line, sizeof(line), "[status] %s fw=%s up=%umin sf=%u pwr=%d batt=? role=%s ble=%u name=%s",
                 orighx, m.fw, (unsigned)m.uptime_min, (unsigned)m.sf, (int)m.power_dbm, role, ble, m.name);
#ifdef AGN_BLE
    if (ble_connected && !ble_rnode_on()) bleuart.println(line);
#endif
    Serial.println(line);
    for (uint8_t i = 0; i < m.n_nbrs; i++) {
        char nbrhx[33]; nid_hex(m.nbrs[i].id, nbrhx);
        if (m.nbrs[i].rssi != 0)   // measured RF present -> controller treats it as a real SNR link
            snprintf(line, sizeof(line), "  nbr %s q_rx=%u q_tx=%u rssi=%d snr=%d",
                     nbrhx, (unsigned)m.nbrs[i].q_rx, (unsigned)m.nbrs[i].q_tx,
                     (int)m.nbrs[i].rssi, (int)m.nbrs[i].snr);
        else
            snprintf(line, sizeof(line), "  nbr %s q_rx=%u q_tx=%u",
                     nbrhx, (unsigned)m.nbrs[i].q_rx, (unsigned)m.nbrs[i].q_tx);
#ifdef AGN_BLE
        if (ble_connected && !ble_rnode_on()) bleuart.println(line);
#endif
        Serial.println(line);
    }
}

// `anndump` callback: re-emit one already-verified id↔pubkey binding as the controller
// `[ann] <id> pub=<hex> sig=ok` contract line. Lets a controller that (re)connects after
// the once-per-boot live proof resync without waiting for / forcing a fresh announce.
static void ann_redump_one(void*, const NodeId& id, const uint8_t pub[32]) {
    char idhx[33]; nid_hex(id, idhx);
    char pubhx[65]; loc_id_hex(pub, 32, pubhx);
    char l[120]; snprintf(l, sizeof(l), "[ann] %s pub=%s sig=ok", idhx, pubhx);
    if (g_con) g_con->println(l);
}

static void on_telem_rx(const uint8_t* buf, uint16_t len, const NetHeader& net, const LinkHeader& lh) {
    const uint8_t* pay = buf + HEADER_BYTES;
    uint16_t plen = (uint16_t)(len - HEADER_BYTES);
    mesh::TelemMsg m;
    if (!mesh::telem_parse(pay, plen, &m)) return;

    if (net.dst == NODE_ID_BROADCAST) {                  // BATT / QUERY flood
        if (loc_flood_seen(net.src, net.pkt_id)) return; // shared flood-dedup ring
        loc_flood_mark(net.src, net.pkt_id);
        if (m.kind == mesh::TELEM_BATT) {
            telem_cache.upsert(net.src, m.mv, m.pct_plus1, m.cell, millis());
        } else if (m.kind == mesh::TELEM_QUERY && m.target == my_id) {
            // Rate-limited by US, not by asker (asker ids are spoofable): bounds the
            // airtime a query flood can extract from this node, per the plan's
            // security posture.
            if ((int32_t)(millis() - last_status_reply_ms) >= (int32_t)STATUS_REPLY_COOLDOWN_MS) {
                last_status_reply_ms = millis();
                mesh::TelemNbr nbrs[mesh::TELEM_NBR_MAX];
                uint8_t nn = 0;
                // One frame: a reply that does not fit is never sent, so list what fits.
                const uint8_t room = mesh::telem_reply_room(AGN_FW_VERSION, node_name, my_cell,
                                                            MAX_PAYLOAD - HEADER_BYTES, true);
                if (router) {
                    const mesh::NeighborTable& nt = router->neighbors();
                    for (uint8_t i = 0; i < mesh::MAX_NEIGHBORS && nn < room; i++) {
                        const mesh::Neighbor* nb = nt.at(i);
                        if (!nb->used) continue;
                        nbrs[nn].id   = nb->id;
                        nbrs[nn].q_rx = (uint8_t)(nb->q_rx > 0 ? nb->q_rx * 100 : 0);
                        nbrs[nn].q_tx = (uint8_t)(nb->q_tx > 0 ? nb->q_tx * 100 : 0);
                        // Attach the RF we last heard this neighbour at (q_rx direction), so the
                        // controller gets a true SNR margin for remote links (Phase 2). 0 = unmeasured.
                        nbrs[nn].snr = 0; nbrs[nn].rssi = 0;
                        if (const AnnCache* ac = ann_cache_find(nb->id)) {
                            nbrs[nn].snr  = (int8_t)ac->snr;
                            nbrs[nn].rssi = (int16_t)ac->rssi;
                        }
                        nn++;
                    }
                }
                uint8_t r[MAX_PAYLOAD - HEADER_BYTES];
                uint8_t pp1 = batt_last_mv ? (uint8_t)(batt_pct(batt_last_mv) + 1) : 0;
                uint8_t flags = node_companion() ? mesh::TELEM_FLAG_COMPANION : 0;
#ifdef AGN_BLE
                if (ble_advertising) flags |= mesh::TELEM_FLAG_BLE;   // proof-of-config: report advertising state
#endif
                mesh::TelemSettings set;            // what the reply does not otherwise show
                set.cut_mv = pwr_cut_mv; set.resume_mv = pwr_resume_mv;
                set.beacon_s = (uint16_t)(net_beacon_cfg / 1000); set.sleep = pwr_sleep;
                set.board = AGN_BOARD_ID;
                uint16_t rlen = mesh::telem_build_reply(batt_last_mv, pp1,
                        (uint16_t)((millis() - boot_ms) / 60000u),
                        radio.config().power_dbm, radio.config().sf, flags, AGN_FW_VERSION,
                        node_name, nbrs, nn, my_cell, &set, r, sizeof(r));
                if (rlen) send_loc_unicast(net.src, r, rlen, PKT_TELEM);
            }
        }
        if (net.ttl > 1) loc_reflood(buf, len, (uint8_t)(net.ttl - 1));
        return;
    }

    // REPLY: DV-routed unicast — deliver to us, or forward onward.
    if (!forwarder) return;
    mesh::PacketRef p{ net.src, net.dst, net.pkt_id, net.ttl };
    mesh::Decision d = forwarder->decide(p);
    if (d.action == mesh::Action::DELIVER) {
        if (m.kind == mesh::TELEM_REPLY) {
            telem_cache.upsert(net.src, m.mv, m.pct_plus1, m.cell, millis());
            telem_print_status(net.src, m);
        }
    } else if (d.action == mesh::Action::FORWARD && lh.next_hop != LINK_ADDR_BROADCAST) {
        forward_frame(buf, len, d.next_hop, d.out_ttl);
    }
}

// Firmware image transfer (lib/mesh/fwxfer.h): routed unicast, relayed like any other.
// Every board relays it and prints a STATUS addressed to it (the sending side); only
// boards with the update loader take DATA and answer QUERY.
static void on_fw_rx(const uint8_t* buf, uint16_t len, const NetHeader& net, const LinkHeader& lh) {
    if (!forwarder || net.dst == NODE_ID_BROADCAST) return;
    mesh::PacketRef p{ net.src, net.dst, net.pkt_id, net.ttl };
    mesh::Decision d = forwarder->decide(p);
    if (d.action == mesh::Action::FORWARD && lh.next_hop != LINK_ADDR_BROADCAST) {
        forward_frame(buf, len, d.next_hop, d.out_ttl);
        return;
    }
    if (d.action != mesh::Action::DELIVER) return;
    const uint8_t* pay = buf + HEADER_BYTES;
    uint16_t plen = (uint16_t)(len - HEADER_BYTES);
    mesh::FwxStatus st;
    if (mesh::fwx_parse_status(pay, plen, &st)) {
        static char l[340]; char hx[33]; nid_hex(net.src, hx);
        int n = snprintf(l, sizeof(l), "[fwx] %s state=%u have=%u/%u missing=", hx, (unsigned)st.state, (unsigned)st.have, (unsigned)st.total);
        for (uint8_t i = 0; i < st.n && n < (int)sizeof(l) - 14; i++)
            n += snprintf(l + n, sizeof(l) - n, "%s%u+%u", i ? "," : "", (unsigned)st.r[i].start, (unsigned)st.r[i].count);
        g_con->println(l);
        return;
    }
#ifdef AGN_FW_LOADER
    fwx_on_msg(net.src, pay, plen);
#endif
}

static void on_loc_rx(const uint8_t* buf, uint16_t len, const NetHeader& net, const LinkHeader& lh) {
    const uint8_t* pay = buf + HEADER_BYTES;
    uint16_t plen = (uint16_t)(len - HEADER_BYTES);
    mesh::LocMsg m;
    if (!mesh::loc_parse(pay, plen, &m)) return;

    if (net.dst == NODE_ID_BROADCAST) {                  // REGISTER / QUERY flood
        if (loc_flood_seen(net.src, net.pkt_id)) return; // already handled this flood
        loc_flood_mark(net.src, net.pkt_id);
        if (m.kind == mesh::LOC_REGISTER) {
            // Push only on NEW or MOVED bindings (upsert==false drops stale floods, and
            // the 240 s refresh of an unchanged binding must not re-notify every client).
            mesh::LocBinding prev;
            bool had = locdir.lookup_full(m.id, m.id_len, &prev, millis());
            if (locdir.upsert(m.id, m.id_len, net.src, m.epoch, m.seq, m.ttl_s, millis())
                && (!had || prev.loc != net.src)) {
                loc_push_notify(m.id, m.id_len, net.src);
            }
        } else if (m.kind == mesh::LOC_QUERY) {
            mesh::LocBinding b;
            if (locdir.lookup_full(m.id, m.id_len, &b, millis())) {
                uint8_t r[14 + mesh::LOC_ID_MAX];
                uint16_t rlen = mesh::loc_build_reply(m.qid, b.epoch, b.seq, b.ttl_s, b.loc,
                                                      m.id, m.id_len, r, sizeof(r));
                if (rlen) send_loc_unicast(net.src, r, rlen);    // answer the asker
            }
        }
        if (net.ttl > 1) loc_reflood(buf, len, (uint8_t)(net.ttl - 1));   // extend the flood
        return;
    }

    // REPLY: DV-routed unicast — deliver to us, or forward onward.
    if (!forwarder) return;
    mesh::PacketRef p{ net.src, net.dst, net.pkt_id, net.ttl };
    mesh::Decision d = forwarder->decide(p);
    if (d.action == mesh::Action::DELIVER) {
        if (m.kind == mesh::LOC_REPLY) {
            locdir.upsert(m.id, m.id_len, m.loc, m.epoch, m.seq, m.ttl_s, millis());
            locres.on_reply(m.qid);
            // Async resolve result — via the push path so a BLE resolver gets it too
            // (it used to print to USB only: a cache-miss resolve over BLE never
            // returned its answer to the client that asked).
            loc_push_notify(m.id, m.id_len, m.loc);
        }
    } else if (d.action == mesh::Action::FORWARD && lh.next_hop != LINK_ADDR_BROADCAST) {
        forward_frame(buf, len, d.next_hop, d.out_ttl);
    }
}

// Called from radio.poll() (task context, not an ISR) for every received frame.
static void on_rx(const uint8_t* buf, uint16_t len, float rssi, float snr) {
    // Whatever this frame completes for the host carries its signal (see tunnel_emit).
    struct SigScope { ~SigScope() { rx_sig.ok = false; } } sig_scope;
    rx_sig.rssi = rssi; rx_sig.snr = snr; rx_sig.ok = true; rx_sig.hops = 0;
    txq_last_busy = millis();            // a frame just ended: the contention window starts here
    if (len < HEADER_BYTES) {
        Serial.println("[RX] runt frame, dropped");
        return;
    }

    NetHeader net;
    memcpy(&net, buf + sizeof(LinkHeader), sizeof(net));

    uint8_t rx_ver = net_ver_of(net.ver_type);
    if (rx_ver != PROTO_VERSION) {              // wrong protocol major — drop, but count it
        ver_stats.on_foreign(rx_ver);           // so a mixed-version mesh is visible (Task 2)
        return;
    }
    if (net.src == my_id) return;                            // ignore our own echo
    rx_sig.hops = mesh::hops_taken(DEFAULT_TTL, net.ttl);

    PacketType type = net_type_of(net.ver_type);

    // Learn link quality, DV updates, and aliases ONLY from beacons: a beacon is
    // single-hop (src == the actual transmitter), so RSSI/SNR attribute correctly.
    // A forwarded DATA frame's src is the origin, not the relay that just sent it.
    float q = mesh::quality_from_rf(snr, rssi);
    if (router && type == PKT_BEACON) {
        mesh::Announce ann;              // cleared to empty by default
        const uint16_t base = HEADER_BYTES + sizeof(BeaconPayload);
        bool ann_ok = false;
        if (len > base) {
            // Untrusted radio data — deserialize is bounds-checked and just leaves
            // `ann` empty if the bytes are malformed.
            ann_ok = mesh::announce_deserialize(buf + base, (uint16_t)(len - base), ann);
        }
        int32_t up = -1;
        if (len >= base) { BeaconPayload bp; memcpy(&bp, buf + HEADER_BYTES, sizeof(bp)); up = bp.uptime_s; }
        if (router->on_beacon(net.src, q, ann, millis(), up)) beacon_soon();

        // Verify the sender's self-certifying identity ONCE (verify-once): the announce
        // body is followed by [pubkey][sig]. Confirm id == blake2b(pubkey) and the sig,
        // then emit the gateway->controller binding line. Crypto runs only on first hear.
        if (ann_ok) {
            const uint8_t* region = buf + base;
            uint16_t region_len = (uint16_t)(len - base);
            uint16_t bl = mesh::announce_body_len(ann);
            if (region_len >= (uint16_t)(bl + mesh::ANNOUNCE_SIG_TAIL)) {
                node_ref r = id_table.intern(net.src, millis());
                if (!id_table.verified(r)) {       // verify-once: crypto only on first hear
                    uint8_t pub[32];
                    bool ok = mesh::announce_verify(region, bl, region + bl, pub)
                              && (mesh::nid_from_pubkey(pub) == net.src);
                    char idhx[33]; nid_hex(net.src, idhx);
                    if (ok) {
                        id_table.mark_verified(r, pub);   // retains pub for anndump re-emit
                        char pubhx[65]; loc_id_hex(pub, 32, pubhx);
                        char l[120];
                        snprintf(l, sizeof(l), "[ann] %s pub=%s sig=ok", idhx, pubhx);
                        g_con->println(l);
                        fw_heard_ann = true;
                    } else {
                        char l[64];
                        snprintf(l, sizeof(l), "[ann] %s sig=bad", idhx);
                        g_con->println(l);
                    }
                }
            }
        }
        uint8_t bpp = 0;                 // battery byte from the beacon payload
        if (len >= HEADER_BYTES + (uint16_t)sizeof(BeaconPayload)) {
            BeaconPayload bp;
            memcpy(&bp, buf + HEADER_BYTES, sizeof(bp));
            bpp = bp.batt_pct_plus1;
        }
        ann_cache_put(net.src, ann, rssi, snr, bpp);
    }

    // Link-layer filter: a directed frame carries BOTH link aliases — next_hop
    // (the alias we assigned to the sender's link) and prev_hop (the alias the
    // sender assigned to ours) — and is ours only if both match the SAME
    // neighbour. Matching next_hop alone is ambiguous on a broadcast medium:
    // every node runs its own alias space starting near 1, so with 3+ nodes a
    // frame's alias numerically equals one WE assigned to a different link
    // (observed live: spurious accepts/forwards + ACKs to the wrong neighbour
    // corrupted ARQ state and collapsed 3-node throughput ~10x).
    LinkHeader lh;
    memcpy(&lh, buf, sizeof(lh));
    ev('R', buf, len);
    node_id_t link_from = {};
    if (lh.next_hop != LINK_ADDR_BROADCAST) {
        link_from = router ? router->link_sender(lh.next_hop, lh.prev_hop) : node_id_t{};
        if (link_from.is_zero()) {       // someone else's link — not ours to act on
            // But a link ACK overheard on it says its sender has just taken a frame in and
            // may send it on at once, perhaps to us. Starting our own frame in that instant
            // collides with the forward; a short pause lets its preamble reach our receiver,
            // and from there the usual wait for an arriving frame takes over.
            // And a frame that asks for a link ACK is answered at once by its receiver.
            // Sending into that slot loses the ACK for its sender and our frame for
            // whoever is busy sending the ACK, so leave the slot free.
            if (lh.flags & LINK_FLAG_IS_ACK) txq_overheard(200);
            else if (lh.flags & LINK_FLAG_ACK_REQ) txq_overheard(txq_ack_hold_ms());
            return;
        }
    }

    // A link-layer ACK addressed to us: clear the matching pending frame, done.
    if (lh.flags & LINK_FLAG_IS_ACK) {
        arq.on_ack(lh.link_seq);
        txq_ack_seen(lh.link_seq);
        return;                          // ACKs are hop-local, never forwarded
    }

    // A directed frame that requested an ACK: acknowledge the previous hop now —
    // even for a duplicate, so the sender's retransmit stops.
    if ((lh.flags & LINK_FLAG_ACK_REQ) && !link_from.is_zero()) {
        // Diagnostics: same previous hop + link sequence seen recently = a retransmit of
        // a frame we already had, so the frame got through and its ACK did not.
        static uint16_t seen[8]; static uint8_t seen_i = 0;
        uint16_t key = (uint16_t)(((uint16_t)lh.prev_hop << 8) | lh.link_seq);
        bool dup = false;
        for (uint8_t i = 0; i < 8; i++) if (seen[i] == key) dup = true;
        if (dup) diag_link_dups++; else { seen[seen_i] = key; seen_i = (uint8_t)((seen_i + 1) % 8); }
        send_ack(link_from, lh.link_seq);
    }

    // --- LOC: distributed locator directory (REGISTER/QUERY flood, REPLY unicast) ---
    if (type == PKT_LOC) {
        on_loc_rx(buf, len, net, lh);
        return;
    }

    // --- TELEM: sparse battery floods + on-demand status query/reply ---
    if (type == PKT_TELEM) {
        on_telem_rx(buf, len, net, lh);
        return;
    }
    if (type == PKT_FW) {
        on_fw_rx(buf, len, net, lh);
        return;
    }

    // --- CONTROL: signed write path (power-first) ---
    if (type == PKT_CONTROL) {
        on_control_rx(buf, len, net, lh);
        return;
    }

    // --- DATA: deliver, forward, or drop using the relay engine ---
    if (type == PKT_DATA && forwarder) {
        mesh::PacketRef p{ net.src, net.dst, net.pkt_id, net.ttl };
        mesh::Decision d = forwarder->decide(p);
        switch (d.action) {
            case mesh::Action::DELIVER: {
                const uint8_t* pay = buf + HEADER_BYTES;
                uint16_t plen = len - HEADER_BYTES;
                char line[96];
                if (mesh::sar_is_done(pay, plen)) {
                    // Receiver confirmed CRC-OK: no NACK can follow this transfer, so
                    // collapse the drain grace — but NOT to zero. The receiver answers
                    // each completed transfer with its own frames (part-request, proof),
                    // and a back-to-back dequeue transmits straight into them: half-
                    // duplex receiver is deaf while talking, and CAD only catches
                    // preambles, not packets already mid-air. Releasing with a short
                    // gap leaves the channel clear for those answers first (observed:
                    // zero-gap drain lost a fragment on nearly every chunk and NACK
                    // churn made it SLOWER than the full 10 s grace).
                    uint16_t xid = mesh::sar_parse_done(pay, plen);
                    if (sar_out.on_done(net.src, xid, millis()) ||
                        (xid == sar_file_xid && !sar_tx_active && !sar_resend_active)) {
                        snprintf(line, sizeof(line), "[SAR] done xfer=%u acked", (unsigned)xid);
                        Serial.println(line);
                    }
                    break;
                }
                if (mesh::sar_is_nack(pay, plen)) {
                    // A receiver is asking us to resend the fragments it's missing.
                    uint16_t xid; uint16_t req[mesh::SAR_MAX_FRAGS];
                    uint16_t nr = mesh::sar_parse_nack(pay, plen, &xid, req, mesh::SAR_MAX_FRAGS);
                    uint8_t na = sar_out.on_nack(net.src, xid, req, nr, millis());
                    if (na > 0) {
                        char srchx[33]; nid_hex(net.src, srchx);
                        snprintf(line, sizeof(line), "[SAR] NACK from %s: resending %u frag(s)",
                                 srchx, (unsigned)na);
                        Serial.println(line);
                    } else if (xid == sar_file_xid && sar_len > 0 && nr > 0) {
                        memcpy(sar_resend, req, nr * sizeof(uint16_t));
                        sar_resend_n = nr; sar_resend_idx = 0; sar_resend_active = true;
                        sar_tx_dst = net.src;
                        char srchx[33]; nid_hex(net.src, srchx);
                        snprintf(line, sizeof(line), "[SAR] NACK from %s: resending %u frag(s)",
                                 srchx, (unsigned)nr);
                        Serial.println(line);
                    }
                    break;
                }
                if (mesh::sar_is_fragment(pay, plen)) {
                    // App-packet-sized transfers go to the pool, which keeps several
                    // senders apart; anything larger uses the single 8 kB reassembler.
                    uint32_t ftl = mesh::sar_fragment_total_len(pay, plen);
                    if (ftl > 0 && ftl <= mesh::SAR_POOL_MAX) { sar_pool_rx(net.src, pay, plen); break; }
                    // A file-transfer fragment — feed the reassembler, report progress.
                    uint16_t xf;  // reset the NACK round counter on a new transfer
                    memcpy(&xf, pay + 4, 2);
                    if (xf != sar_rx_last_xfer) { sar_rx_last_xfer = xf; sar_nack_rounds = 0; }
                    sar_rx.add(pay, plen);
                    sar_rx_sender  = net.src;
                    sar_nack_rearm();
                    sar_quiet_until = millis() + 8000;   // hush our beacons mid-transfer (half-duplex)
                    if (sar_rx.verify()) {
                        if (host_tunnel_active())   // hand the reassembled app packet to the host
                            tunnel_emit(sar_rx_sender, sar_rx.data(), (uint16_t)sar_rx.total_len());
                        // Confirm CRC-OK to the sender so it can free its slot now
                        // (once per xfer — late duplicate fragments re-verify too).
                        static uint16_t sar_done_sent_xfer = 0xFFFF;
                        if (sar_rx.xfer_id() != sar_done_sent_xfer) {
                            uint8_t done[mesh::SAR_DONE_BYTES];
                            uint16_t dl = mesh::sar_build_done(sar_rx.xfer_id(), done, sizeof(done));
                            if (dl) send_data_bytes(sar_rx_sender, done, dl, false);
                            sar_done_sent_xfer = sar_rx.xfer_id();
                        }
                        snprintf(line, sizeof(line), "[SAR] complete xfer=%u len=%lu frags=%u crc=OK",
                                 (unsigned)sar_rx.xfer_id(), (unsigned long)sar_rx.total_len(),
                                 (unsigned)sar_rx.frag_count());
                    } else if (sar_rx.complete()) {
                        snprintf(line, sizeof(line), "[SAR] complete xfer=%u len=%lu CRC MISMATCH",
                                 (unsigned)sar_rx.xfer_id(), (unsigned long)sar_rx.total_len());
                    } else {
                        // Last fragment in, transfer incomplete: the sender's pass is
                        // over, so name what is missing now instead of waiting out the
                        // quiet timer. Once per transfer; later rounds use the timer.
                        uint16_t fidx, fcnt; memcpy(&fidx, pay + 6, 2); memcpy(&fcnt, pay + 8, 2);
                        static uint16_t sar_fast_nack_xfer = 0xFFFF;
                        if (fcnt > 0 && fidx == (uint16_t)(fcnt - 1) && xf != sar_fast_nack_xfer &&
                            sar_nack_rounds < SAR_MAX_NACK_ROUNDS) {
                            uint16_t miss[mesh::SAR_MAX_FRAGS];
                            uint16_t nm = sar_rx.missing(miss, mesh::SAR_MAX_FRAGS);
                            uint8_t nack[1 + MAX_PAYLOAD];
                            uint16_t nlen = nm ? mesh::sar_build_nack(sar_rx.xfer_id(), miss, nm, nack,
                                                     (uint16_t)(MAX_PAYLOAD - HEADER_BYTES)) : 0;
                            if (nlen) { send_data_bytes(sar_rx_sender, nack, nlen, false); sar_nack_rounds++; sar_nack_rearm(); }
                            sar_fast_nack_xfer = xf;
                        }
                        snprintf(line, sizeof(line), "[SAR] frag %u/%u xfer=%u",
                                 (unsigned)sar_rx.got_count(), (unsigned)sar_rx.frag_count(),
                                 (unsigned)sar_rx.xfer_id());
                    }
                    Serial.println(line);
                } else if (host_tunnel_active()) {
                    tunnel_emit(net.src, pay, plen);     // opaque app packet -> host bridge (USB or BLE)
                } else {
                    char payload[64];
                    uint16_t n = plen < sizeof(payload) - 1 ? plen : (uint16_t)(sizeof(payload) - 1);
                    memcpy(payload, pay, n);
                    payload[n] = '\0';
                    char srchx[33]; nid_hex(net.src, srchx);
                    snprintf(line, sizeof(line), "[RX] DATA delivered from %s id=%u: \"%s\"",
                             srchx, (unsigned)net.pkt_id, payload);
                    Serial.println(line);
                }
                break;
            }
            case mesh::Action::FORWARD: {
                // Never relay a BROADCAST-addressed DATA frame. Broadcast is only the
                // sender's brief fallback when it has no negotiated alias for the next
                // hop yet — a 1-hop best-effort. Relaying it floods the mesh and the
                // destination hears the message twice (direct + relayed). Multi-hop is
                // carried by DIRECTED unicast once aliases negotiate (seconds).
                if (lh.next_hop == LINK_ADDR_BROADCAST) {
                    Serial.println("[FWD] skip (broadcast not relayed)");
                    break;
                }
                forward_frame(buf, len, d.next_hop, d.out_ttl);
                sar_quiet_until = millis() + 8000;   // relay stays quiet while data flows through it
                char line[128];
                char srchx[33]; nid_hex(net.src, srchx);
                char dsthx[33]; nid_hex(net.dst, dsthx);
                char nhhx[33];  nid_hex(d.next_hop, nhhx);
                snprintf(line, sizeof(line),
                         "[FWD] %s->%s id=%u via %s ttl=%u",
                         srchx, dsthx,
                         (unsigned)net.pkt_id, nhhx, (unsigned)d.out_ttl);
                Serial.println(line);
                break;
            }
            default: {
                static const char* reason[] = {"", "", "own", "dup", "ttl", "no-route"};
                char line[80];
                snprintf(line, sizeof(line), "[DROP] DATA id=%u (%s)",
                         (unsigned)net.pkt_id, reason[(uint8_t)d.action]);
                Serial.println(line);
                break;
            }
        }
        return;
    }

    // --- BEACON / other: log link metrics + table sizes ---
    if (!trace_beacons && type == PKT_BEACON) return;
    char line[112]; char srchx[33]; nid_hex(net.src, srchx);
    if (type == PKT_BEACON && len >= HEADER_BYTES + (uint16_t)sizeof(BeaconPayload)) {
        BeaconPayload pl;
        memcpy(&pl, buf + HEADER_BYTES, sizeof(pl));
        snprintf(line, sizeof(line),
                 "[RX] beacon  src=%s seq=%u up=%us  rssi=",
                 srchx, (unsigned)net.pkt_id, (unsigned)pl.uptime_s);
    } else {
        snprintf(line, sizeof(line),
                 "[RX] type=%u  src=%s seq=%u len=%u  rssi=",
                 (unsigned)type, srchx, (unsigned)net.pkt_id,
                 (unsigned)len);
    }

    // Float fields printed via Print::print(float, digits) to dodge newlib-nano's
    // missing %f in snprintf.
    Serial.print(line);
    Serial.print(rssi, 1);
    Serial.print(" dBm  snr=");
    Serial.print(snr, 1);
    Serial.print(" dB  q=");
    Serial.print(q, 2);
    Serial.print("  neighbors=");
    Serial.print(router ? router->neighbors().count() : 0);
    Serial.print("  routes=");
    Serial.println(router ? router->routes().count() : 0);
}

// --- tunnel framing (HDLC, matches RNS's PipeInterface) ---------------------
// (HDLC constants declared earlier so BLE input decoding can share them.)

// Route raw bytes to the attached host transport: BLE if a client is connected,
// else USB serial. Called with whole HDLC frames only (hdlc_write) — the abort
// semantics below depend on that.
static void host_write(const uint8_t* d, uint16_t n) {
#ifdef AGN_BLE
    if (ble_connected) {
        // Frames emitted between connect and the client's CCCD write vanish inside
        // BLEUart::write (notifyEnabled false -> 0 with no trace). Drop the whole
        // frame loudly instead — upper retry layers recover a missing frame.
        if (!bleuart.notifyEnabled()) {
            ble_tx_drops++;
            static uint32_t warn_ms = 0;
            if ((int32_t)(millis() - warn_ms) >= 0) {
                warn_ms = millis() + 5000;
                char m[56];
                snprintf(m, sizeof(m), "[ble] tx-drop no-subscriber frame=%uB", (unsigned)n);
                Serial.println(m);
            }
            return;
        }
        // Chunk at ONE ATT payload (MTU-3) so each BLEUart::write is a single
        // notification packet, i.e. all-or-nothing. A multi-packet write that hits a
        // full HVN queue mid-chunk sends a prefix then reports plain failure —
        // retrying it would duplicate bytes and pressing on truncates the frame
        // (BR-11: the 183-of-231B announce, head intact / tail gone, at the browser).
        // Floor 20 covers a pre-MTU-exchange central; cap 244 is the TXD max_len.
        // (The old fixed 128B chunking replaced here also fixed BR-4's >max_len clamp.)
        BLEConnection* conn = Bluefruit.Connection(Bluefruit.connHandle());
        uint16_t ch = conn ? (uint16_t)(conn->getMtu() - 3) : 20;
        if (ch < 20)  ch = 20;
        if (ch > 244) ch = 244;
        // Retry budget per frame: worst legit frame (~1.5KB escaped) at the 20B MTU
        // floor is ~80 packets ≈ 500ms on a healthy 30ms interval — 1200ms means only
        // a pathological link gives up. Each failed write already blocked ~100ms for
        // an HVN slot (BLE_GENERIC_TIMEOUT), so this loop can stall the main task at
        // most ~budget ms — comparable to the old code's worst case, but it now either
        // DELIVERS the frame or drops it whole with a console line, never truncates.
        const uint32_t BLE_FRAME_BUDGET_MS = 1200;
        uint32_t t0 = millis();
        for (uint16_t off = 0; off < n; ) {
            uint16_t k = (uint16_t)((n - off) < ch ? (n - off) : ch);
            if (bleuart.write(d + off, k) == k) { off += k; continue; }
            // HVN queue full (slow/starved connection interval): back-pressure, then
            // retry the SAME offset — the failed single-packet write sent nothing.
            ble_tx_qfull++;
            if (!ble_connected) return;             // link died mid-frame
            if ((int32_t)(millis() - t0) > (int32_t)BLE_FRAME_BUDGET_MS) {
                // Abandon the WHOLE frame, loudly. The partial head already out is
                // closed by the next frame's opening FLAG and discarded client-side
                // as a short frame; subsequent frames stay in sync.
                ble_tx_drops++;
                char m[56];
                snprintf(m, sizeof(m), "[ble] notify-drop qfull frame=%uB off=%u",
                         (unsigned)n, (unsigned)off);
                Serial.println(m);
                return;
            }
            delay(2);   // immediate-error paths (no semaphore wait) must not spin hot
        }
        ble_txb += n;
        return;
    }
#endif
    Serial.write(d, n);
}

// Write one HDLC frame (FLAG, byte-stuffed payload, FLAG) to the host transport.
static void hdlc_write(const uint8_t* d, uint16_t n) {
    // Sized for the worst case: a fully-escaped envelope ([type][len][locator]+payload).
    static uint8_t out[2 + 2 * (2 + sizeof(node_id_t) + TUN_HOST_MAX)];
    uint16_t o = 0;
    out[o++] = HDLC_FLAG;
    for (uint16_t i = 0; i < n; i++) {
        uint8_t b = d[i];
        if (b == HDLC_FLAG || b == HDLC_ESC) { out[o++] = HDLC_ESC; out[o++] = b ^ HDLC_ESC_MASK; }
        else out[o++] = b;
    }
    out[o++] = HDLC_FLAG;
    host_write(out, o);
}

// Emit a delivered app payload to the host as the typed envelope:
// [LOCATOR][len=sizeof(node_id)][src node-id, 16 raw bytes natural order][payload].
// (NOT little-endian — the v2 node_id is a uint8_t[16], memcpy'd verbatim; byte[0] is the
// first hex pair. The old uint32 id was LE here; the byte-array drops that reversal.)
static void tunnel_emit(node_id_t src, const uint8_t* payload, uint16_t plen) {
    if (plen > TUN_HOST_MAX) plen = TUN_HOST_MAX;
#ifdef AGN_APP
    if (!rns_edge.from_mesh(src, payload, plen, millis())) return;   // as for `kiss auto` below
    { mesh::RnsPacket rp;
      if (mesh::rns_parse(payload, plen, &rp) == mesh::RNS_PARSE_OK) rns_targets.heard(src, millis()); }
    builtin_app::receive(payload, plen, { rx_sig.rssi, rx_sig.snr, rx_sig.ok, rx_sig.hops });
    return;
#endif
#ifdef AGN_BLE
    bool usb_leg = !ble_connected;     // host_write prefers a connected BLE client
    bool ble_rn  = ble_rnode_on();     // ...which is a Reticulum host if it did the handshake
#else
    bool usb_leg = true;
    const bool ble_rn = false;
#endif
    if (kiss_mode && (usb_leg || ble_rn)) {
        // kiss auto: learn from the packet before the host sees it (its reply may need
        // the route); a loopback of our own frame is not delivered.
        if (kiss_dst.is_zero()) {
            if (!rns_edge.from_mesh(src, payload, plen, millis())) return;
            mesh::RnsPacket rp;
            if (mesh::rns_parse(payload, plen, &rp) == mesh::RNS_PARSE_OK) {
                rns_targets.heard(src, millis());          // that node has a Reticulum host
                if (rp.packet_type == mesh::RNS_ANNOUNCE)  // keep the latest per destination for late hosts
                    rns_replay.store(rp.dest, payload, plen, millis(), rx_sig);
            }
            // An RNode delivers nothing until the host has turned the radio on. Without
            // this a packet handed over before or during RNS's start-up handshake stalls
            // its reader past the 0.2 s detect window and the interface never comes up.
            // DTR down = no host: do not leave frames in the USB FIFO for the next one.
            if (!ble_rn && (rnode.state() != 1 || !(bool)usb_serial)) return;
        }
        // KISS has no addressing: the source id is dropped (RNS packets are
        // self-describing; KISS peers are point-to-point by construction).
        kiss_host_write(payload, plen, ble_rn, rx_sig);
        return;
    }
    const uint8_t alen = (uint8_t)sizeof(node_id_t);
    static uint8_t f[2 + sizeof(node_id_t) + TUN_HOST_MAX];   // static: too big for the stack
    f[0] = TUN_ADDR_LOCATOR;
    f[1] = alen;
    memcpy(f + 2, &src, alen);
    memcpy(f + 2 + alen, payload, plen);
    hdlc_write(f, (uint16_t)(2 + alen + plen));
}

// kiss auto: route one RNS packet from the host by its own header.
static void rns_host_send(const uint8_t* p, uint16_t n) {
    mesh::RnsDecision d = rns_edge.from_host(p, n, millis());
    if (d.action == mesh::RNS_UNICAST) { tunnel_send(d.node, p, n); return; }
    if (d.action != mesh::RNS_FANOUT) return;               // DROP / NO_ROUTE: nowhere to send
    // Fan-out is queued, not sent: rns_fanout_tick() releases it under the airtime budget.
    // A repeat of a packet already offered is dropped; a newer announce for a destination
    // replaces the one still waiting. The host's own announces (hop count 0: not passed on
    // for somebody else) go first.
    mesh::RnsPacket rp; uint8_t h[mesh::RNS_HASH_LEN];
    bool ok = mesh::rns_parse(p, n, &rp) == mesh::RNS_PARSE_OK;
    if (ok) mesh::rns_packet_hash(rp, h);
    const bool ann = ok && rp.packet_type == mesh::RNS_ANNOUNCE;
    rns_fanout.offer(p, n, ok ? h : nullptr, ann ? rp.dest : nullptr, millis(), ann && rp.hops == 0);
}

// Our own airtime to carry an `n`-byte app packet one hop: a single frame, or its SAR
// fragments. Link ACKs and relays' airtime are not counted.
static uint32_t rns_carry_airtime_ms(uint16_t n) {
    if (n <= MAX_PAYLOAD - HEADER_BYTES) return lora_airtime_ms((uint16_t)(HEADER_BYTES + n));
    uint32_t t = 0;
    for (uint16_t left = n; left > 0; ) {
        uint16_t c = left < mesh::SAR_CHUNK ? left : mesh::SAR_CHUNK;
        t += lora_airtime_ms((uint16_t)(HEADER_BYTES + mesh::SAR_HDR_BYTES + c));
        left = (uint16_t)(left - c);
    }
    return t;
}

// Release the next queued fan-out packet when the budget has credit: one copy at a time,
// each when the node is otherwise idle, to the targets lib/mesh/rns_targets.h picks. Every
// copy is charged. Once begun, the remaining copies do not wait for credit, so the last host
// is not minutes behind the first; the debt delays the next packet instead. With no route
// yet the packet stays queued.
static void rns_fanout_tick() {
    if (!kiss_auto() || !router) { rns_targets.cancel(); return; }
    static uint32_t serial = 0;
    if (rns_targets.pending() && serial != rns_fanout.head_serial()) rns_targets.cancel();   // pushed out
    if (!rns_targets.pending() && !rns_fanout.ready(millis())) return;
    if (sar_tx_active || sar_resend_active || sar_out.busy() || txq_count > 0 || sar_rx_busy()) return;
    const uint8_t* p; uint16_t n;
    if (!rns_fanout.head(&p, &n)) { rns_targets.cancel(); return; }
    if (!rns_targets.pending()) {
        const mesh::RoutingTable& rt = router->routes();
        auto reachable = [&rt](uint8_t i) -> const node_id_t* {
            const mesh::Route* r = rt.at(i);
            return r->used && r->dst != my_id ? &r->dst : nullptr;
        };
        if (!rns_targets.start(mesh::MAX_ROUTES, reachable, millis())) return;
        serial = rns_fanout.head_serial();
    }
    node_id_t to;
    if (!rns_targets.next(&to)) return;
    tunnel_send(to, p, n);
    rns_fanout_copies++;
    if (rns_targets.pending()) rns_fanout.charge(rns_carry_airtime_ms(n), millis());
    else                       rns_fanout.sent(rns_carry_airtime_ms(n), millis());
}

// Write one app packet to the host as a KISS data frame. A host that did the RNode handshake
// gets the packet's signal first, as from a real RNode; a plain KISS host gets only data.
static void kiss_host_write(const uint8_t* payload, uint16_t plen, bool ble, const mesh::RxSignal& sig) {
    static uint8_t kf[mesh::RN_SIGNAL_MAX + 2 * mesh::KISS_MAX_FRAME + 3];   // worst-case escaping
    uint16_t sn = (ble || rnode.state() == 1) ? mesh::rn_signal_frames(sig, kf, sizeof(kf)) : 0;
    uint16_t kn = mesh::kiss_encode(mesh::KISS_CMD_DATA, payload, plen, kf + sn, (uint16_t)(sizeof(kf) - sn));
    if (!kn) return;
    kn = (uint16_t)(kn + sn);
    if (ble) host_write(kf, kn);                       // a connected BLE client takes host_write
    else usb_serial.write_raw(kf, kn);
}

// When a host switches the RNode radio on, hand it the stored announces, one every 100 ms
// starting half a second after the handshake, so it learns the network without waiting
// for every peer to announce again.
static void rns_replay_tick() {
    static uint8_t prev_state = 0; static bool active = false;
    static uint8_t cursor = 0;     static uint32_t next_ms = 0;
    // 0 = no host, 1 = USB host with its radio on, 2 = BLE host with its radio on
    uint8_t st = kiss_auto() ? (rnode.state() == 1 ? 1 : 0) : 0;
#ifdef AGN_BLE
    if (kiss_auto() && ble_rnode_on()) st = 2;
#endif
    if (st != 0 && prev_state != st) { active = true; cursor = 0; next_ms = millis() + 500; }
    if (st == 0) active = false;
    prev_state = st;
    if (!active || (int32_t)(millis() - next_ms) < 0 || (st == 1 && !(bool)usb_serial)) return;
    const uint8_t* p; uint16_t n;
    mesh::RxSignal sig;
    if (!rns_replay.next(&cursor, &p, &n, millis(), &sig)) { active = false; return; }
    kiss_host_write(p, n, st == 2, sig);
    rns_replay_count++;
    next_ms = millis() + 100;
}

// Handle a frame from the host: [addr_type][addr_len][addr][payload] -> send into the mesh.
static void tunnel_rx_frame(const uint8_t* f, uint16_t n) {
    // Envelope rejects must be LOUD: a silently-eaten host frame looks like an app
    // that never sent — that ambiguity hid a vanishing first-send for a whole morning.
    char m[56];
    if (n < 2 ||
        n < (uint16_t)(2 + f[1]) ||                              // truncated envelope
        f[0] == TUN_ADDR_IDENTITY ||                             // reserved (resolve-and-forward) — not yet
        f[0] != TUN_ADDR_LOCATOR || f[1] != sizeof(node_id_t)) { // unknown/unsupported addr
        snprintf(m, sizeof(m), "[tun] DROPPED bad-envelope type=%u alen=%u n=%u",
                 (unsigned)(n >= 1 ? f[0] : 0), (unsigned)(n >= 2 ? f[1] : 0), (unsigned)n);
        Serial.println(m);
        return;
    }
    uint8_t addr_type = f[0];
    uint8_t addr_len  = f[1];
    (void)addr_type;
    node_id_t dst; memcpy(&dst, f + 2, sizeof(node_id_t));
    tunnel_send(dst, f + 2 + addr_len, (uint16_t)(n - 2 - addr_len));
}

// Send one host payload into the mesh (shared by the HDLC tunnel and KISS mode):
// loopback / single frame / SAR / queue / dedup, with one [tun] console line per
// ingested payload — without it a SAR-sized send is fully invisible (fragments are
// verbose=false) and a healthy transfer is indistinguishable from a silent drop.
static void tunnel_send(node_id_t dst, const uint8_t* payload, uint16_t plen) {
    char m[80];
    if (dst == my_id) {
        // Self-addressed: deliver straight back to the attached host, never the radio.
        // Transmitting would just echo into the own-packet filter — a silent black hole
        // that burned real airtime when an app mistook its own registration for a peer
        // and unicast announces/proofs at its own node on repeat (BR-5).
        tunnel_emit(my_id, payload, plen);
        char dsthx[33]; nid_hex(dst, dsthx);
        snprintf(m, sizeof(m), "[tun] >%s %uB loopback", dsthx, (unsigned)plen);
        Serial.println(m);
        return;
    }
    char dsthx[33]; nid_hex(dst, dsthx);
    if (plen <= MAX_PAYLOAD - HEADER_BYTES) {
        send_data_bytes(dst, payload, plen, false);   // fits one frame
        snprintf(m, sizeof(m), "[tun] >%s %uB 1-frame", dsthx, (unsigned)plen);
    } else {
        // Larger: segment over the mesh. An identical payload already waiting or airing
        // is an app-layer retry of a packet we haven't delivered yet; a second copy would
        // only double airtime (the original's delivery proof satisfies the retry).
        uint8_t slot = 0;
        mesh::SarOutOffer r = sar_out.offer(dst, payload, plen, (uint16_t)(sar_xfer_id + 1), millis(), &slot);
        if (r == mesh::SAR_OUT_QUEUED) {
            sar_xfer_id++;
            if (sar_out.used_count() == 1 && !sar_tx_active && !sar_resend_active) {
                snprintf(m, sizeof(m), "[tun] >%s %uB sar=%u", dsthx, (unsigned)plen,
                         (unsigned)sar_out.at(slot)->count);
            } else {
                sar_out_queued |= (uint8_t)(1u << slot);
                snprintf(m, sizeof(m), "[tun] >%s %uB queued=%u", dsthx, (unsigned)plen,
                         (unsigned)sar_out.waiting_count());
            }
        } else if (r == mesh::SAR_OUT_DUP) {
            snprintf(m, sizeof(m), "[tun] >%s %uB dup-drop", dsthx, (unsigned)plen);
        } else {
            tun_dropped++;
            snprintf(m, sizeof(m), "[tun] >%s %uB DROPPED %s", dsthx, (unsigned)plen,
                     r == mesh::SAR_OUT_FULL ? "qfull" : "too-big");
        }
    }
    Serial.println(m);
}

// --- runtime command console (USB serial) ----------------------------------
// The local control surface. `send` originates app data; `block`/`unblock` drive
// the Tier-1 link-block setting at runtime. When the controller lands (Phase 4),
// the same Router calls are invoked by signed control packets instead of typed in.
// Parse a console-supplied node id. v2 ids are 32 hex chars (16 bytes) — the old
// `nid_from_u32(strtoul(s,16))` OVERFLOWED them to 0xFFFFFFFF and addressed a
// non-existent node, so `send`/`status`/`block`/SAR to a real node went nowhere.
static node_id_t parse_id(const char* s) { node_id_t id; nid_from_hex(s, id); return id; }

static int hexnyb(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static uint16_t hex_decode(const char* s, uint8_t* out, uint16_t cap) {
    uint16_t n = 0;
    while (s[0] && s[1] && n < cap) {
        int hi = hexnyb(s[0]), lo = hexnyb(s[1]);
        if (hi < 0 || lo < 0) break;
        out[n++] = (uint8_t)((hi << 4) | lo);
        s += 2;
    }
    return n;
}

// Pace the console file send (`xfer`): stop-and-wait, one fragment fully sent + ACKed
// before the next. The per-hop ARQ recovers single-hop loss; the NACK loop recovers
// anything lost end-to-end. Handles both the initial pass and resend requests.
static void sar_file_tx_tick() {
    if (radio.busy() || txq_count > 0 || arq.pending_count() > 0) return;  // wait for prev
    // Half-duplex courtesy: hold our initial-pass fragments while mid-receiving someone
    // else's transfer (talking = not hearing the fragments we're missing — the embrace
    // where both sides transmit at each other and both transfers stall). NACK answers
    // are exempt: a peer that just NACKed us is listening, not talking.
    if (!sar_resend_active && sar_rx_busy()) return;

    uint16_t idx;
    if (sar_tx_active) {
        idx = sar_tx_idx++;
        if ((sar_tx_idx % 5) == 0 || sar_tx_idx == sar_tx_count) {
            char l[48]; snprintf(l, sizeof(l), "[SAR] sent %u/%u",
                                 (unsigned)sar_tx_idx, (unsigned)sar_tx_count);
            Serial.println(l);
        }
        if (sar_tx_idx >= sar_tx_count) sar_tx_active = false;
    } else {                                   // resending NACKed fragments
        idx = sar_resend[sar_resend_idx++];
        if (sar_resend_idx >= sar_resend_n) sar_resend_active = false;
    }

    uint8_t  frag[1 + mesh::SAR_HDR_BYTES + mesh::SAR_CHUNK];
    uint16_t flen = mesh::sar_build_fragment(sar_buf, sar_len, sar_file_xid, sar_crc,
                                             idx, frag, sizeof(frag));
    if (flen) send_data_bytes(sar_tx_dst, frag, flen, false);
}

// Pace app packets that need SAR. sar_out picks the fragment: the first pass in progress,
// else a fragment a receiver asked for again, else the oldest waiting packet whose
// destination has no transfer outstanding.
static uint32_t sar_out_relay_gap_ms = 0;   // extra gap after a pass that went through relays
static void sar_tx_tick() {
    if (sar_tx_active || sar_resend_active) { sar_file_tx_tick(); return; }
    uint32_t now = millis();
    // A packet to another destination starts once the previous one's last fragment has
    // gone out and its link ACK and DONE have had time to come back. The gap runs from
    // when that fragment was queued, so it includes the fragment's own airtime; without
    // that the next burst went out on top of the DONE and both lost frames.
    sar_out.set_other_gap(lora_airtime_ms((uint16_t)(HEADER_BYTES + mesh::SAR_HDR_BYTES + mesh::SAR_CHUNK)) +
                          (uint32_t)3 * lora_airtime_ms((uint16_t)(HEADER_BYTES + mesh::SAR_DONE_BYTES)) +
                          txq_ack_hold_ms() + 200 + sar_out_relay_gap_ms);
    sar_out.tick(now);
    mesh::SarOutPick p;
    if (!sar_out.peek(now, &p)) return;
    const mesh::SarOutSlot* s = sar_out.at(p.slot);
    // Burst: when the destination is a direct neighbour, the first pass goes out back to
    // back. Only the last fragment asks for a link ACK; the others are sent unacknowledged
    // and never wait for one, which saves an ACK's airtime and a turnaround per fragment.
    // The receiver answers the last fragment with DONE, or at once with a NACK naming what
    // it missed, and those are resent one at a time with a link ACK each.
    // Through a relay the first pass stays stop-and-wait: the relay cannot forward one
    // fragment and hear the next at the same time.
    bool burst = !p.resend && router && router->next_hop(s->dst) == s->dst;
    if (burst && p.idx > 0) {
        if (txq_count > 0) return;             // keep one fragment queued behind the radio
    } else {
        if (radio.busy() || txq_count > 0 || arq.pending_count() > 0) return;  // wait for prev
    }
    // Half-duplex courtesy, as for the file send: resends are exempt.
    if (!p.resend && sar_rx_busy()) return;

    if (!p.resend && p.idx == 0 && (sar_out_queued & (1u << p.slot))) {
        sar_out_queued &= (uint8_t)~(1u << p.slot);
        char m[80]; char dsthx[33]; nid_hex(s->dst, dsthx);
        snprintf(m, sizeof(m), "[tun] >%s %uB sar=%u dequeued", dsthx,
                 (unsigned)s->len, (unsigned)s->count);
        Serial.println(m);
    }
    uint8_t  frag[1 + mesh::SAR_HDR_BYTES + mesh::SAR_CHUNK];
    uint16_t flen = mesh::sar_build_fragment(s->buf, s->len, s->xfer_id, s->crc,
                                             p.idx, frag, sizeof(frag));
    node_id_t dst = s->dst;
    if (p.last) {
        // Through relays the last fragment still has to be sent on, and the DONE has to
        // come back the same way: per extra hop, one fragment and one DONE with their ACKs.
        const mesh::Route* r = router ? router->routes().find(dst) : nullptr;
        uint8_t extra = (r && r->hops > 1) ? (uint8_t)(r->hops - 1) : 0;
        sar_out_relay_gap_ms = (uint32_t)extra *
            (lora_airtime_ms((uint16_t)(HEADER_BYTES + mesh::SAR_HDR_BYTES + mesh::SAR_CHUNK)) +
             lora_airtime_ms((uint16_t)(HEADER_BYTES + mesh::SAR_DONE_BYTES)) + 2 * txq_ack_hold_ms());
    }
    sar_out.advance(p, now);
#ifdef AGN_EVLOG
    // Bench fault injection (`sardrop <n>`): lose fragment 1 of the next n first passes.
    if (bench_sar_drop > 0 && burst && p.idx == 1 && !p.last) { bench_sar_drop--; ev('D', nullptr, p.idx); return; }
#endif
    txq_next_fast = burst && p.idx > 0;  // later frames of a burst follow without contending
    if (flen) send_data_bytes(dst, frag, flen, false, !burst || p.last);
    txq_next_fast = false;
}

// --- pooled reassembly: one slot per (sender, transfer), each with its own recovery ---
static void sar_pool_nack(mesh::SarPoolSlot* ps) {
    uint16_t miss[mesh::SAR_POOL_FRAGS];
    uint16_t nm = ps->missing(miss, mesh::SAR_POOL_FRAGS);
    uint8_t  nack[mesh::SAR_NACK_HDR + 2 * mesh::SAR_POOL_FRAGS];
    uint16_t nlen = nm ? mesh::sar_build_nack(ps->xfer_id, miss, nm, nack, sizeof(nack)) : 0;
    if (nlen) send_data_bytes(ps->src, nack, nlen, false);
    ps->nack_rounds++;
    ps->nack_at_ms = millis();
    ps->nack_jit   = (nid_fold(my_id) & 0x3FF) + (uint32_t)random(0, 2000);
    sar_quiet_until = millis() + 8000;
}

static void sar_pool_rx(node_id_t src, const uint8_t* pay, uint16_t plen) {
    mesh::SarPoolSlot* ps = nullptr;
    if (sar_pool.add(src, pay, plen, millis(), &ps) == mesh::SAR_POOL_REJECT) return;
    ps->nack_at_ms = millis();                    // the sender is still talking: restart the quiet timer
    ps->nack_jit   = (nid_fold(my_id) & 0x3FF) + (uint32_t)random(0, 2000);
    sar_quiet_until = millis() + 8000;            // hush our beacons mid-transfer (half-duplex)
    char line[80];
    if (ps->verify()) {
        if (!ps->delivered) {                     // once: a late duplicate fragment must not redeliver
            ps->delivered = true;
            if (host_tunnel_active()) tunnel_emit(ps->src, ps->buf, (uint16_t)ps->total_len);
        }
        if (!ps->done_sent) {                     // confirm CRC-OK so the sender frees its slot now
            uint8_t done[mesh::SAR_DONE_BYTES];
            uint16_t dl = mesh::sar_build_done(ps->xfer_id, done, sizeof(done));
            if (dl) send_data_bytes(ps->src, done, dl, false);
            ps->done_sent = true;
        }
        snprintf(line, sizeof(line), "[SAR] complete xfer=%u len=%lu frags=%u crc=OK",
                 (unsigned)ps->xfer_id, (unsigned long)ps->total_len, (unsigned)ps->frag_count);
    } else if (ps->complete()) {
        snprintf(line, sizeof(line), "[SAR] complete xfer=%u len=%lu CRC MISMATCH",
                 (unsigned)ps->xfer_id, (unsigned long)ps->total_len);
        sar_pool.release(ps);                     // nothing a NACK can fix; a resend starts clean
    } else {
        // Last fragment in, transfer incomplete: the sender's pass is over, so name what
        // is missing now. Once per transfer; later rounds use the quiet timer.
        uint16_t fidx; memcpy(&fidx, pay + 6, 2);
        if (fidx == (uint16_t)(ps->frag_count - 1) && !ps->fast_nacked) { ps->fast_nacked = true; sar_pool_nack(ps); }
        snprintf(line, sizeof(line), "[SAR] frag %u/%u xfer=%u",
                 (unsigned)ps->got_count, (unsigned)ps->frag_count, (unsigned)ps->xfer_id);
    }
    Serial.println(line);
}

static void sar_pool_tick() {
    for (uint8_t i = 0; i < mesh::SAR_POOL_SLOTS; i++) {
        mesh::SarPoolSlot* ps = sar_pool.at(i);
        if (!ps->used || ps->complete()) continue;
        if (ps->nack_rounds >= SAR_MAX_NACK_ROUNDS) {            // gave up: free the slot once it is stale
            if ((uint32_t)(millis() - ps->last_ms) > 60000) sar_pool.release(ps);
            continue;
        }
        if ((uint32_t)(millis() - ps->nack_at_ms) < SAR_NACK_TIMEOUT_MS + ps->nack_jit) continue;
        sar_pool_nack(ps);
    }
}

// Receiver: if a transfer has stalled incomplete (sender went quiet), ask for the
// fragments we're still missing. Bounded rounds so a dead link gives up.
static void sar_rx_tick() {
    sar_pool_tick();
    if (!sar_rx.active() || sar_rx.complete()) return;
    if ((int32_t)(millis() - sar_rx_last_ms) < (int32_t)(SAR_NACK_TIMEOUT_MS + sar_nack_jit)) return;
    if (sar_nack_rounds >= SAR_MAX_NACK_ROUNDS) return;

    uint16_t miss[mesh::SAR_MAX_FRAGS];
    uint16_t nm = sar_rx.missing(miss, mesh::SAR_MAX_FRAGS);
    if (nm == 0) return;
    uint8_t nack[1 + MAX_PAYLOAD];
    uint16_t nlen = mesh::sar_build_nack(sar_rx.xfer_id(), miss, nm, nack,
                                         (uint16_t)(MAX_PAYLOAD - HEADER_BYTES));
    send_data_bytes(sar_rx_sender, nack, nlen, false);
    sar_nack_rounds++;
    sar_nack_rearm();
    sar_quiet_until = millis() + 8000;
    char l[64]; snprintf(l, sizeof(l), "[SAR] NACK round %u: %u missing",
                         (unsigned)sar_nack_rounds, (unsigned)nm);
    Serial.println(l);
}

static void print_info() {
    if (!router) return;
    Print& Serial = *g_con;   // route to the active console sink (USB or BLE)
    char l[192];
    snprintf(l, sizeof(l), "fw %s  built %s", AGN_FW_VERSION, FW_BUILD);
    Serial.println(l);
    snprintf(l, sizeof(l), "board %s", mesh::board_name(AGN_BOARD_ID));
    Serial.println(l);
    char myidhx[33]; nid_hex(my_id, myidhx);
    snprintf(l, sizeof(l), "node %s  neighbors=%u routes=%u blocked=%u  role=%s  name=%s",
             myidhx, (unsigned)router->neighbors().count(),
             (unsigned)router->routes().count(), (unsigned)router->blocked_count(),
             node_companion() ? "companion" : "repeater", node_name);
    Serial.println(l);
    Serial.println(loc_line(my_id, my_cell, l, sizeof(l)));
    // Protocol-version drops: only printed once a foreign-version frame has been
    // heard, so a healthy same-version mesh keeps the line clean. The controller
    // map ingests this to flag an incompatible neighbour (Task 2).
    if (ver_stats.any()) {
        char v[64];
        snprintf(v, sizeof(v), "[ver] drops=%lu last=%u supported=%u",
                 (unsigned long)ver_stats.drops(), (unsigned)ver_stats.last_ver(),
                 (unsigned)PROTO_VERSION);
        Serial.println(v);
    }
    // Authoritative block list (always printed, even when empty) so the map can sync
    // exactly which links this node is blocking. MAX_BLOCKED (8) ids fit one line.
    {
        char b[300]; int o = snprintf(b, sizeof(b), "[blocked]");
        for (uint8_t i = 0; i < router->blocked_count() && o < (int)sizeof(b) - 34; i++) {
            char bhx[33]; nid_hex(router->blocked_at(i), bhx);
            o += snprintf(b + o, sizeof(b) - o, " %s", bhx);
        }
        Serial.println(b);
    }
    snprintf(l, sizeof(l), "cad %s  busy=%lu forced=%lu",
             radio.cad_enabled() ? "on" : "off",
             (unsigned long)radio.cad_busy_count(), (unsigned long)radio.cad_forced_count());
    Serial.println(l);
    snprintf(l, sizeof(l), "arq acked=%lu dropped=%lu pending=%u rto=%lu-%lums  ackhold=%lums holds=%lu acked=%lu expired=%lu relaywait=%lu overheard=%lu",
             (unsigned long)arq.acked_count(), (unsigned long)arq.dropped_count(), (unsigned)arq.pending_count(),
             (unsigned long)(lora_airtime_ms(HEADER_BYTES) + txq_ack_hold_ms() + 300),
             (unsigned long)(lora_airtime_ms(255) + txq_ack_hold_ms() + 500),
             (unsigned long)txq_ack_hold_ms(), (unsigned long)txq_holds, (unsigned long)txq_hold_acked,
             (unsigned long)txq_hold_expired, (unsigned long)txq_relay_waits, (unsigned long)txq_overheard_n);
    Serial.println(l);
    snprintf(l, sizeof(l), "pwr sleep=%s slept=%lu lowbatt=%u/%umV batt=%umV", pwr_sleep ? "on" : "off",
             (unsigned long)pwr_slept, (unsigned)pwr_cut_mv, (unsigned)pwr_resume_mv, (unsigned)batt_last_mv);
    Serial.println(l);
#ifdef AGN_BLE
    snprintf(l, sizeof(l), "host ble_rx=%lu ble_frames=%lu ble_rxlost=%lu hostdrop=%lu notifydrop=%lu",
             (unsigned long)ble_rxb, (unsigned long)ble_frames, (unsigned long)ble_rx_lost,
             (unsigned long)tun_dropped, (unsigned long)ble_tx_drops);
    Serial.println(l);
#endif
    char dl[220];
    snprintf(dl, sizeof(dl), "diag resend=%lu linkdup=%lu rxerr=%lu crc=%lu hdr=%lu  cad=%lu inframe=%lu inpre=%lu waitout=%lu  ferr=%ldHz (%ld..%ld) osc=%s trim=%ld",
             (unsigned long)diag_resends, (unsigned long)diag_link_dups,
             (unsigned long)radio.rx_err_count(), (unsigned long)radio.rx_crc_err_count(),
             (unsigned long)radio.rx_hdr_err_count(), (unsigned long)radio.cad_count(),
             (unsigned long)radio.cad_in_frame_count(), (unsigned long)radio.cad_in_pre_count(),
             (unsigned long)radio.cad_defer_forced_count(),
             (long)radio.last_ferr_hz(), (long)radio.min_ferr_hz(), (long)radio.max_ferr_hz(),
             radio.tcxo() ? "tcxo" : "xtal", (long)radio.trim_hz());
    Serial.println(dl);
    snprintf(dl, sizeof(dl), "radio restarts=%lu lateirq=%lu", (unsigned long)radio.recover_count(), (unsigned long)radio.late_irq_count());
    Serial.println(dl);
#ifdef AGN_VBAT_PIN
    if (batt_scale > 0.0f) {
        snprintf(l, sizeof(l), "batt mv=%u pct=%u", (unsigned)batt_last_mv,
                 (unsigned)batt_pct(batt_last_mv));
        Serial.println(l);
    }
#endif
    const mesh::NeighborTable& nt = router->neighbors();
    for (uint8_t i = 0; i < mesh::MAX_NEIGHBORS; i++) {
        const mesh::Neighbor* n = nt.at(i);
        if (!n->used) continue;
        const AnnCache* ac = ann_cache_find(n->id);
        char nidhx[33]; nid_hex(n->id, nidhx);
        if (ac) {
            snprintf(l, sizeof(l), "  nbr %s  q_rx=%d q_tx=%d (x100)  myAlias=%u theirAlias=%u rssi=%d snr=%d",
                     nidhx, (int)(n->q_rx * 100), (int)(n->q_tx * 100),
                     (unsigned)n->my_alias, (unsigned)n->their_alias, (int)ac->rssi, (int)ac->snr);
        } else {
            snprintf(l, sizeof(l), "  nbr %s  q_rx=%d q_tx=%d (x100)  myAlias=%u theirAlias=%u",
                     nidhx, (int)(n->q_rx * 100), (int)(n->q_tx * 100),
                     (unsigned)n->my_alias, (unsigned)n->their_alias);
        }
        Serial.println(l);
    }
    const mesh::RoutingTable& rt = router->routes();
    for (uint8_t i = 0; i < mesh::MAX_ROUTES; i++) {
        const mesh::Route* r = rt.at(i);
        if (!r->used) continue;
        char dsthx[33]; nid_hex(r->dst, dsthx); char viahx[33]; nid_hex(r->next_hop, viahx);
        snprintf(l, sizeof(l), "  route dst=%s via=%s cost=%d hops=%u",
                 dsthx, viahx,
                 (int)(r->cost * 16), (unsigned)r->hops);
        Serial.println(l);
    }
}

#if defined(ESP32)
#  include <esp_task_wdt.h>
#  if ARDUINO_USB_MODE
#    include "hal/usb_serial_jtag_ll.h"
#  endif
#  if __has_include("soc/rtc_cntl_reg.h")
#    include "soc/rtc_cntl_reg.h"   // RTC_CNTL_OPTION1_REG / RTC_CNTL_FORCE_DOWNLOAD_BOOT
#  endif
#  if __has_include("soc/lp_aon_reg.h")
#    include "soc/lp_aon_reg.h"    // the C6 keeps the flag in its LP_AON block
#  endif
#endif

// Drop into the flashing bootloader on command — no BOOT-button / cable-replug dance.
//   ESP32-S3: set the ROM force-download-boot flag, then reset into the native-USB download
//             bootloader (esptool / `pio run -t upload` flashes directly afterwards).
//   nRF52:    reset into the Adafruit SERIAL DFU mode (GPREGRET magic 0x4E) so adafruit-nrfutil
//             flashes WITHOUT the flaky 1200-baud touch. Use the SoftDevice-safe setter when the
//             stack is up; the raw register otherwise.
// Bench-verify on first use per board (RTC reg name on S3 / serial-DFU magic on each bootloader).
static void enter_bootloader() {
#if defined(ESP32)
#  if defined(RTC_CNTL_FORCE_DOWNLOAD_BOOT)      // not on the classic ESP32: its serial chip does it
    REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
#  elif defined(LP_AON_FORCE_DOWNLOAD_BOOT)      // ESP32-C6
    REG_SET_BIT(LP_AON_SYS_CFG_REG, LP_AON_FORCE_DOWNLOAD_BOOT);
#  endif
    esp_restart();
#else
    const uint32_t SERIAL_DFU_MAGIC = 0x4E;   // DFU_MAGIC_SERIAL_ONLY_RESET (Adafruit nRF52 boot)
#  ifdef AGN_BLE
    if (ble_inited) {                          // SoftDevice owns GPREGRET while it's enabled
        sd_power_gpregret_clr(0, 0xFF);
        sd_power_gpregret_set(0, SERIAL_DFU_MAGIC);
    } else {
        NRF_POWER->GPREGRET = SERIAL_DFU_MAGIC;
    }
#  else
    NRF_POWER->GPREGRET = SERIAL_DFU_MAGIC;
#  endif
    NVIC_SystemReset();
#endif
}

static void handle_command(char* line) {
    Print& Serial = *g_con;   // route command output to the source transport (USB or BLE)
    char* cmd = strtok(line, " ");
    if (!cmd) return;

    if (!strcmp(cmd, "send")) {
        char* ids = strtok(nullptr, " ");
        char* msg = strtok(nullptr, "");          // rest of the line is the payload
        if (!ids) { Serial.println("usage: send <hexid> <msg>"); return; }
        send_data(parse_id(ids), msg ? msg : "ping");
    } else if (!strcmp(cmd, "block") || !strcmp(cmd, "unblock")) {
        char* ids = strtok(nullptr, " ");
        if (!ids) { Serial.println("usage: block/unblock <hexid>"); return; }
        node_id_t id = parse_id(ids);
        char l[64]; char idhx[33]; nid_hex(id, idhx);
        if (cmd[0] == 'b') { bool ok = router && router->block(id);
            snprintf(l, sizeof(l), "block %s -> %s", idhx, ok ? "ok" : "fail"); }
        else { if (router) router->unblock(id);
            snprintf(l, sizeof(l), "unblock %s", idhx); }
        Serial.println(l);
    } else if (!strcmp(cmd, "info")) {
        print_info();
    } else if (!strcmp(cmd, "sbegin")) {            // start loading a blob to send
        char* lenS = strtok(nullptr, " ");
        char* crcS = strtok(nullptr, " ");
        if (!lenS || !crcS) { Serial.println("usage: sbegin <len> <crc32hex>"); return; }
        sar_len = 0;
        sar_crc = (uint32_t)strtoul(crcS, nullptr, 16);
        char l[48]; snprintf(l, sizeof(l), "sbegin len=%lu crc=%08lX",
                             (unsigned long)strtoul(lenS, nullptr, 10), (unsigned long)sar_crc);
        Serial.println(l);
    } else if (!strcmp(cmd, "sdata")) {             // append hex bytes to the blob
        char* hx = strtok(nullptr, " ");
        if (!hx) { Serial.println("usage: sdata <hex>"); return; }
        uint16_t got = hex_decode(hx, sar_buf + sar_len, (uint16_t)(mesh::SAR_MAX_FILE - sar_len));
        sar_len += got;
        char l[48]; snprintf(l, sizeof(l), "sdata +%u total=%lu", (unsigned)got, (unsigned long)sar_len);
        Serial.println(l);
    } else if (!strcmp(cmd, "xfer")) {              // segment+send the blob to <hexid>
        char* ids = strtok(nullptr, " ");
        if (!ids) { Serial.println("usage: xfer <hexid>"); return; }
        sar_tx_dst = parse_id(ids); sar_file_xid = ++sar_xfer_id;
        sar_tx_count = mesh::sar_frag_count(sar_len); sar_tx_idx = 0; sar_tx_active = true;
        char l[80]; char dsthx[33]; nid_hex(sar_tx_dst, dsthx);
        snprintf(l, sizeof(l), "[SAR] xfer start -> %s len=%lu frags=%u",
                             dsthx, (unsigned long)sar_len, (unsigned)sar_tx_count);
        Serial.println(l);
    } else if (!strcmp(cmd, "dump")) {              // print the received blob as hex
        if (!sar_rx.complete()) { Serial.println("[DUMP] no complete transfer"); return; }
        uint32_t n = sar_rx.total_len(); const uint8_t* d = sar_rx.data();
        char l[48]; snprintf(l, sizeof(l), "[DUMP] len=%lu crc=%08lX",
                             (unsigned long)n, (unsigned long)mesh::sar_crc32(d, n));
        Serial.println(l);
        char hexline[65];
        for (uint32_t off = 0; off < n; off += 32) {
            uint32_t m = (n - off) < 32 ? (n - off) : 32;
            for (uint32_t i = 0; i < m; i++) snprintf(hexline + i * 2, 3, "%02X", d[off + i]);
            hexline[m * 2] = 0; Serial.println(hexline);
        }
        Serial.println("[ENDDUMP]");
    } else if (!strcmp(cmd, "tunnel")) {
        tunnel_mode = true;     // serial becomes a binary HDLC pipe for a host bridge
        Serial.println("tunnel on");
#ifdef AGN_BLE
    } else if (!strcmp(cmd, "ble")) {        // ble | ble on | ble off | ble unbond
        char* a = strtok(nullptr, " ");
        if (a && !strcmp(a, "on"))  { ble_start_adv(); cfg_save(); }
        else if (a && !strcmp(a, "off")) { ble_stop_adv(); cfg_save(); }
        else if (a && (!strcmp(a, "unbond") || !strcmp(a, "clear"))) {
            // Wipe stored bonds. Reflashing the app does NOT erase the InternalFS bond
            // store, so a node keeps stale keys after a phone deletes its pairing -> the
            // asymmetric bond makes re-pairing fail (advertises, connects briefly, drops).
            // This clears them so the next pairing starts fresh.
            ble_setup();                          // ensure the SoftDevice is up
            Bluefruit.Periph.clearBonds();
            if (ble_advertising) ble_start_adv();  // restart clean advertising
            Serial.println("BLE bonds cleared — re-pair from the phone now");
        }
        char m[120]; char myidhx[33]; nid_hex(my_id, myidhx);
        char advnm[BLE_NAME_BUF]; ble_adv_name(advnm, sizeof(advnm));
        // Show the ACTUAL advertised name AND the full id (the id is the authoritative field
        // apps/webapps should parse — `id=<32hex>`; the adv name is a discovery filter only).
        snprintf(m, sizeof(m), "BLE name=%s id=%s advertising=%d connected=%d PIN=%s",
                 advnm, myidhx, (int)ble_advertising, (int)ble_connected, ble_pin);
        Serial.println(m);
    } else if (!strcmp(cmd, "blepin")) {     // blepin | blepin random | blepin <6 digits>
        char* a = strtok(nullptr, " ");
        if (a && !strcmp(a, "random")) ble_gen_pin();
        else if (a && strlen(a) == 6) { strncpy(ble_pin, a, 6); ble_pin[6] = 0; }
        if (ble_advertising) ble_start_adv();   // re-apply for the next pairing
        cfg_save();                             // persist the new PIN across reboots
        char m[40]; snprintf(m, sizeof(m), "BLE PIN=%s (saved)", ble_pin); Serial.println(m);
    } else if (!strcmp(cmd, "bletest")) {    // bletest <size> [count] — notify-hop soak, zero RF
        // Emits seq-numbered tunnel frames straight down the node->client notify path
        // (BR-11 test hook): a laptop harness or the webclient measures loss/truncation
        // /latency of the BLE hop in isolation. Payload: 'B','T',seq_hi,seq_lo, then
        // (seq+i)&0xFF filler — any truncation point is byte-identifiable.
        char* szS  = strtok(nullptr, " ");
        char* cntS = strtok(nullptr, " ");
        if (!szS) { Serial.println("usage: bletest <payload-bytes> [count]"); return; }
        if (!ble_connected || !bleuart.notifyEnabled()) {
            Serial.println("bletest: no subscribed BLE client"); return;
        }
        uint16_t sz = (uint16_t)atoi(szS);
        if (sz < 4) sz = 4;
        if (sz > TUN_HOST_MAX) sz = TUN_HOST_MAX;
        uint16_t cnt = cntS ? (uint16_t)atoi(cntS) : 10;
        if (cnt < 1) cnt = 1;
        if (cnt > 100) cnt = 100;
        static uint8_t pat[TUN_HOST_MAX];      // static: too big for the loop-task stack
        uint32_t q0 = ble_tx_qfull, d0 = ble_tx_drops, t0 = millis();
        for (uint16_t seq = 0; seq < cnt; seq++) {
            pat[0] = 'B'; pat[1] = 'T';
            pat[2] = (uint8_t)(seq >> 8); pat[3] = (uint8_t)seq;
            for (uint16_t i = 4; i < sz; i++) pat[i] = (uint8_t)(seq + i);
            tunnel_emit(my_id, pat, sz);
        }
        char r[88];
        snprintf(r, sizeof(r), "bletest done: %u x %uB in %lums (qfull=%lu drops=%lu)",
                 (unsigned)cnt, (unsigned)sz, (unsigned long)(millis() - t0),
                 (unsigned long)(ble_tx_qfull - q0), (unsigned long)(ble_tx_drops - d0));
        Serial.println(r);
#endif
    } else if (!strcmp(cmd, "trace")) {        // trace [on|off] — beacon RX/TX console lines
        char* a = strtok(nullptr, " ");
        if (a && !strcmp(a, "on"))  trace_beacons = true;
        if (a && !strcmp(a, "off")) trace_beacons = false;
        Serial.println(trace_beacons ? "trace on (beacon RX/TX lines)" : "trace off");
    } else if (!strcmp(cmd, "sleep")) {        // sleep [on|off] — MCU sleeps between radio events
        char* a = strtok(nullptr, " ");
        if (a && (!strcmp(a, "on") || !strcmp(a, "off"))) { pwr_sleep = !strcmp(a, "on"); pwr_cfg_save(); }
        Serial.println(pwr_sleep ? "sleep on (MCU sleeps between radio events; not while a USB host has the port open)"
                                 : "sleep off");
    } else if (!strcmp(cmd, "lowbatt")) {      // lowbatt [<cut mV> [<resume mV>] | off]
        char* a = strtok(nullptr, " ");
        char* b = a ? strtok(nullptr, " ") : nullptr;
        if (a) {
            uint16_t cut = !strcmp(a, "off") ? 0 : (uint16_t)strtoul(a, nullptr, 10);
            if ((strcmp(a, "off") && cut == 0) || !pwr_set_lowbatt(cut, b ? (uint16_t)strtoul(b, nullptr, 10) : 0)) {
                Serial.println("usage: lowbatt <2800..4000 mV> [<resume mV>] | lowbatt off"); return;
            }
            pwr_cfg_save();
        }
        char l[112];
        if (!pwr_cut_mv) snprintf(l, sizeof(l), "lowbatt off  (battery now %u mV)", (unsigned)batt_last_mv);
        else snprintf(l, sizeof(l), "lowbatt cut=%umV resume=%umV  (battery now %u mV%s)", (unsigned)pwr_cut_mv,
                      (unsigned)pwr_resume_mv, (unsigned)batt_last_mv,
                      batt_scale > 0.0f ? "" : "; NOT calibrated, cut-off inactive until `batt cal`");
        Serial.println(l);
    } else if (!strcmp(cmd, "loc")) {          // loc [<cell>|off]: where this node is, as a ~1 km map cell
        char* a = strtok(nullptr, " ");
        if (a) {
            uint32_t c = mesh::cell_parse(a);
            if (!c && strcmp(a, "off")) { Serial.println("usage: loc <cell, 6 characters> | loc off"); return; }
            loc_set(c);
        }
        char t[mesh::CELL_TEXT + 1], l[48];
        snprintf(l, sizeof(l), "loc %s", my_cell ? mesh::cell_text(my_cell, t) : "off");
        Serial.println(l);
#if defined(NRF52_SERIES) && defined(LED_BUILTIN)
    } else if (!strcmp(cmd, "led")) {          // what is driving the LED pin: latch changes over 1.5 s, PWM, pin mode
        uint32_t pin = g_ADigitalPinMap[LED_BUILTIN];
        NRF_GPIO_Type* port = pin < 32 ? NRF_P0 : NRF_P1; uint32_t bit = 1UL << (pin & 31);
        uint32_t changes = 0, last = port->OUT & bit, t0 = millis();
        while (millis() - t0 < 1500) { uint32_t now = port->OUT & bit; if (now != last) { changes++; last = now; } delay(1); }
        char l[140];
        snprintf(l, sizeof(l), "led gpio=%lu latch_changes=%lu out=%u dir=%u pwm0_en=%lu pwm0_psel0=%08lX pwm1_en=%lu pwm2_en=%lu",
                 (unsigned long)pin, (unsigned long)changes, (port->OUT & bit) ? 1 : 0, (port->DIR & bit) ? 1 : 0,
                 (unsigned long)NRF_PWM0->ENABLE, (unsigned long)NRF_PWM0->PSEL.OUT[0],
                 (unsigned long)NRF_PWM1->ENABLE, (unsigned long)NRF_PWM2->ENABLE);
        Serial.println(l);
#endif
    } else if (!strcmp(cmd, "fwsend")) {       // fwsend <node id> <chunk> <hex>: one chunk of an image to a node
        char* a = strtok(nullptr, " "); char* c = strtok(nullptr, " "); char* h = strtok(nullptr, " ");
        static uint8_t d[mesh::FWX_CHUNK]; uint8_t m[3 + mesh::FWX_CHUNK];
        node_id_t dst = a ? parse_id(a) : node_id_t{};
        uint16_t n = h ? hex_decode(h, d, sizeof(d)) : 0;
        if (dst.is_zero() || !c || !n) { Serial.println("usage: fwsend <node id> <chunk> <hex>"); return; }
        if (txq_count > 0 || arq.pending_count() > 0) { Serial.println("busy"); return; }   // one at a time
        uint16_t idx = (uint16_t)strtoul(c, nullptr, 10);
        uint16_t len = mesh::fwx_build_data(idx, d, n, m, sizeof(m));
        send_loc_unicast(dst, m, len, PKT_FW);
        char l[24]; snprintf(l, sizeof(l), "ok %u", (unsigned)idx); Serial.println(l);
    } else if (!strcmp(cmd, "fwquery")) {      // fwquery <node id>: ask what it still misses; answer prints as [fwx]
        char* a = strtok(nullptr, " ");
        node_id_t dst = a ? parse_id(a) : node_id_t{};
        if (dst.is_zero()) { Serial.println("usage: fwquery <node id>"); return; }
        uint8_t q = mesh::FWX_QUERY;
        send_loc_unicast(dst, &q, 1, PKT_FW);
        Serial.println("query sent");
#ifdef AGN_FW_LOADER
    } else if (!strcmp(cmd, "fw")) {           // firmware update: status, staging, install
        fw_console(strtok(nullptr, " "));
#endif
    } else if (!strcmp(cmd, "reboot")) {
        Serial.println("rebooting"); reboot_at = millis() + 500;
    } else if (!strcmp(cmd, "name")) {         // name | name <friendly text> | name clear
        char* rest = strtok(nullptr, "");      // rest of line (the name may contain spaces)
        while (rest && *rest == ' ') rest++;   // trim leading space
        if (rest && !strcmp(rest, "clear")) {
            node_name[0] = 0; node_cfg_save();
            Serial.println("name cleared — advertising RLM-<id>");
        } else if (rest && *rest) {
            strncpy(node_name, rest, AGN_NAME_MAX); node_name[AGN_NAME_MAX] = 0;
            node_cfg_save();
            char l[48]; snprintf(l, sizeof(l), "name set: %s", node_name); Serial.println(l);
            ble_rename();
        } else {
            char l[48]; snprintf(l, sizeof(l), "name: %s", node_name[0] ? node_name : "(none — RLM-<id>)");
            Serial.println(l);
        }
    } else if (!strcmp(cmd, "net")) {          // net | net beacon <seconds>|auto
        char* a = strtok(nullptr, " ");
        char* v = a ? strtok(nullptr, " ") : nullptr;
        if (a && !strcmp(a, "beacon") && v) {
            if (!strcmp(v, "auto")) { net_beacon_cfg = 0; net_cfg_save(); }
            else {
                uint32_t s = strtoul(v, nullptr, 10);
                if (s < 5 || s > 600) { Serial.println("usage: net beacon <5..600 seconds>|auto"); return; }
                net_beacon_cfg = s * 1000; net_cfg_save();
            }
            Serial.println("WARNING: beacon period is NETWORK-COORDINATED — set the same");
            Serial.println("value on ALL nodes or they will falsely expire each other.");
        }
        char l[96];
        snprintf(l, sizeof(l), "net beacon=%lus (%s)  jitter=%lus  nbr_timeout=%lus",
                 (unsigned long)(beacon_period_ms() / 1000),
                 net_beacon_cfg ? "set" : "auto-by-SF+BW",
                 (unsigned long)(beacon_jitter_ms() / 1000),
                 (unsigned long)(neighbor_timeout_ms() / 1000));
        Serial.println(l);
    } else if (!strcmp(cmd, "bootloader") || !strcmp(cmd, "dfu")) {  // drop into the flash bootloader
#if defined(ESP32)
        Serial.println("[boot] entering ESP32 USB download mode — flash with esptool/`pio -t upload`");
#else
        Serial.println("[boot] entering nRF52 serial DFU — flash with adafruit-nrfutil (-t 0)");
#endif
        Serial.flush();
        delay(150);            // let the line reach the host before USB drops
        enter_bootloader();    // does not return
    } else if (!strcmp(cmd, "batt")) {         // batt | batt cal <measured_mV>
#ifndef AGN_VBAT_PIN
        Serial.println("batt: no VBAT sense on this board");
#else
        char* a = strtok(nullptr, " ");
        uint16_t raw = batt_raw();
        if (a && !strcmp(a, "cal")) {
            char* v = strtok(nullptr, " ");
            uint32_t mv = v ? strtoul(v, nullptr, 10) : 0;
            if (mv < 1000 || mv > 6000 || raw == 0) {
                Serial.println("usage: batt cal <measured_mV>  (1000..6000, from a real meter)");
                return;
            }
            batt_scale = (float)mv / (float)raw;
            batt_cfg_save();
            batt_refresh();
        }
        char l[88];
        if (batt_scale > 0.0f) {
            uint16_t mv = (uint16_t)(raw * batt_scale);
            snprintf(l, sizeof(l), "batt raw=%u mv=%u pct=%u scale=%lu.%04lu", (unsigned)raw,
                     (unsigned)mv, (unsigned)batt_pct(mv),
                     (unsigned long)batt_scale, (unsigned long)((batt_scale - (unsigned long)batt_scale) * 10000));
        } else {
            snprintf(l, sizeof(l), "batt raw=%u UNCALIBRATED — batt cal <measured_mV>", (unsigned)raw);
        }
        Serial.println(l);
#ifdef AGN_BOARD_GENERIC_PROMICRO_NRF52840
        // The chip's own supply input: the battery itself if the board feeds it there, whatever its resistors.
        snprintf(l, sizeof(l), "[batt] chip supply %u mV", (unsigned)(analogReadVDDHDIV5() * 5 * 3600 / 4096));
        Serial.println(l);
#endif
#endif
    } else if (!strcmp(cmd, "pub")) {          // pub — this node's own pubkey + id (provisioning)
        char idhx[33]; nid_hex(my_id, idhx);
        if (node_have_key) {
            char pubhx[65]; loc_id_hex(node_pk, 32, pubhx);
            char l[120]; snprintf(l, sizeof(l), "pub %s  id=%s", pubhx, idhx);
            Serial.println(l);
        } else {
            char l[64]; snprintf(l, sizeof(l), "pub (none — AGN_NODE_ID override)  id=%s", idhx);
            Serial.println(l);
        }
    } else if (!strcmp(cmd, "anndump")) {      // re-emit every verified [ann] binding (controller resync)
        // The live `[ann] … sig=ok` proof is printed once per boot per peer; a controller
        // that connects later sends `anndump` to re-learn them without a gateway reboot.
        id_table.for_each_verified(ann_redump_one, nullptr);
        Serial.println("anndump done");
    } else if (!strcmp(cmd, "ctrlkey")) {      // ctrlkey <64hex>|clear — controller pubkey
        char* a = strtok(nullptr, " ");
        if (a && !strcmp(a, "clear")) {
            ctrl_have_key = false; ctrl_counter = 0;
            InternalFS.remove(CTRL_PATH);
            Serial.println("ctrlkey cleared — control surface disabled");
        } else if (a) {
            uint8_t k[32];
            if (hex_decode(a, k, 32) != 32) { Serial.println("usage: ctrlkey <64 hex chars>|clear"); return; }
            if (!ctrl_have_key || memcmp(k, ctrl_pubkey, 32) != 0) ctrl_counter = 0;  // new key, new floor
            memcpy(ctrl_pubkey, k, 32); ctrl_have_key = true; ctrl_cfg_save();
            Serial.println("ctrlkey set (persisted) — signed control enabled");
        } else if (ctrl_have_key) {
            char l[64];
            snprintf(l, sizeof(l), "ctrlkey %02X%02X..%02X%02X counter=%lu",
                     ctrl_pubkey[0], ctrl_pubkey[1], ctrl_pubkey[30], ctrl_pubkey[31],
                     (unsigned long)ctrl_counter);
            Serial.println(l);
        } else Serial.println("ctrlkey: none (control surface disabled)");
    } else if (!strcmp(cmd, "ctrlsend")) {     // ctrlsend <hexblob> — flood a signed command
        char* a = strtok(nullptr, " ");
        static uint8_t blob[mesh::CTRL_MAX_BYTES];
        uint16_t n = a ? hex_decode(a, blob, sizeof(blob)) : 0;
        // POWER/CONFIRM/BLE are 87 B; RETUNE 99 B; BLOCK/UNBLOCK 103 B. Accept any valid length.
        if (n != mesh::CTRL_MSG_BYTES && n != mesh::CTRL_RTN_BYTES && n != mesh::CTRL_BLK_BYTES && n != mesh::CTRL_SET_BYTES) {
            Serial.println("usage: ctrlsend <174, 198, 206 or 238 hex chars>"); return;
        }
        node_id_t tgt; memcpy(&tgt, blob + 2, sizeof(tgt));
        if (tgt == my_id) {
            // self-targeted: verify + apply locally (bench self-test / securing the
            // gateway node itself) — it would otherwise be lost to the own-echo filter.
            if (!ctrl_have_key) { Serial.println("[ctrl] no ctrlkey set"); return; }
            mesh::CtrlMsg m;
            mesh::CtrlVerdict v = mesh::ctrl_verify(blob, n, ctrl_pubkey, ctrl_counter, &m);
            if (v != mesh::CTRL_OK) { char l[48]; snprintf(l, sizeof(l), "[ctrl] REJECTED verdict=%u", (unsigned)v); Serial.println(l); }
            else ctrl_apply_verified(m, my_id);
        } else {
            send_loc_flood(blob, n, DEFAULT_TTL, PKT_CONTROL);
            Serial.println("[ctrl] command flooded");
        }
#ifdef AGN_EVLOG
    } else if (!strcmp(cmd, "evlog")) {        // evlog — dump + clear the bench event log
        uint16_t n = evlog_n < 256 ? evlog_n : 256;
        for (uint16_t i = 0; i < n; i++) {
            const EvRec& r = evlog[(uint16_t)(evlog_n - n + i) % 256];
            char l[64];
            snprintf(l, sizeof(l), "ev %lu %c fl=%02X seq=%u len=%u b4=%02X", (unsigned long)r.t, r.ev,
                     (unsigned)r.flags, (unsigned)r.seq, (unsigned)r.len, (unsigned)r.b4);
            Serial.println(l); Serial.flush();
        }
        evlog_n = 0;
    } else if (!strcmp(cmd, "radiofault")) {   // radiofault irq | radiofault chip — bench: lose an interrupt / reset the chip
        char* a = strtok(nullptr, " ");
        if (a && !strcmp(a, "irq")) radio.test_lose_irq(); else if (a && !strcmp(a, "chip")) radio.test_reset_chip();
        Serial.println("radiofault done");
    } else if (!strcmp(cmd, "sardrop")) {      // sardrop <n> — bench: drop fragment 1 of the next n transfers
        char* a = strtok(nullptr, " ");
        bench_sar_drop = a ? (uint8_t)atoi(a) : 0;
        Serial.print("sardrop "); Serial.println(bench_sar_drop);
    } else if (!strcmp(cmd, "tunsend")) {      // tunsend <hexid> <len> [fill] — bench: send a test packet as a host would
        char* ids = strtok(nullptr, " "); char* ls = strtok(nullptr, " "); char* fs = strtok(nullptr, " ");
        if (!ids || !ls) { Serial.println("usage: tunsend <hexid> <len> [fill]"); return; }
        static uint8_t tb[TUN_HOST_MAX];
        uint16_t n = (uint16_t)atoi(ls); if (n > sizeof(tb)) n = sizeof(tb);
        uint8_t fill = fs ? (uint8_t)atoi(fs) : 0;
        for (uint16_t i = 0; i < n; i++) tb[i] = (uint8_t)(i ^ fill);
        tunnel_send(parse_id(ids), tb, n);
#endif
    } else if (!strcmp(cmd, "rns")) {          // rns — what `kiss auto` has learned
        static mesh::RnsBindingView bv[mesh::RNS_BINDINGS_CAP];     // static: 1.1 kB, off the stack
        uint32_t now = millis();
        uint16_t nb = rns_edge.dump_bindings(bv, mesh::RNS_BINDINGS_CAP, now);
        char l[144];
        snprintf(l, sizeof(l), "[rns] mode=%s bindings=%u local=%u links=%u reverse=%u",
                 kiss_auto() ? "auto" : "off", (unsigned)nb, (unsigned)rns_edge.local_count(),
                 (unsigned)rns_edge.link_count(now), (unsigned)rns_edge.reverse_count(now));
        Serial.println(l);
        snprintf(l, sizeof(l), "[rns] fanout hosts=%u queued=%u credit=%ldms sent=%lu copies=%lu dup=%lu replaced=%lu lost=%lu",
                 (unsigned)rns_targets.host_count(now), (unsigned)rns_fanout.queued(), (long)rns_fanout.credit_ms(now),
                 (unsigned long)rns_fanout.sent_count(), (unsigned long)rns_fanout_copies, (unsigned long)rns_fanout.dup_count(),
                 (unsigned long)rns_fanout.replaced_count(), (unsigned long)rns_fanout.lost_count());
        Serial.println(l);
        snprintf(l, sizeof(l), "[rns] replay stored=%u replayed=%lu",
                 (unsigned)rns_replay.count(now), (unsigned long)rns_replay_count);
        Serial.println(l);
        for (uint16_t i = 0; i < nb; i++) {
            char dh[33], nh[33];
            for (uint8_t k = 0; k < 16; k++) snprintf(dh + 2 * k, 3, "%02X", bv[i].dest[k]);
            nid_hex(bv[i].node, nh);
            snprintf(l, sizeof(l), "  dest %s -> %s ttl=%lus", dh, nh, (unsigned long)bv[i].ttl_s);
            Serial.println(l);
        }
    } else if (!strcmp(cmd, "kiss")) {         // kiss <node id> | kiss auto | kiss off — KISS TNC / RNode on USB and BLE
        char* a = strtok(nullptr, " ");
        if (a && !strcmp(a, "off")) {
            kiss_mode = false; kiss_pause.cancel(); kiss_cfg_save(); ble_rename();
            Serial.println("KISS off (persisted)");
        } else if (a && !strcmp(a, "auto")) {
            kiss_dst = node_id_t{}; kiss_mode = true; kiss_pause.cancel(); rns_edge.clear(); rns_targets.clear(); rns_fanout.clear(); rns_replay.clear(); kiss_cfg_save(); ble_rename();
            Serial.println("KISS ON (persisted): USB is now an RNode, RNS packets routed by destination.");
            Serial.println("Exit: KISS cmd 0xFF (runtime), or `kiss off` over BLE console. `rns` shows what was learned.");
        } else if (a) {
            node_id_t d = parse_id(a);
            if (d.is_zero()) { Serial.println("usage: kiss <dest node id> | kiss auto | kiss off"); return; }
            kiss_dst = d; kiss_mode = true; kiss_pause.cancel(); kiss_cfg_save(); ble_rename();
            char l[96]; char dsthx[33]; nid_hex(kiss_dst, dsthx);
            snprintf(l, sizeof(l), "KISS ON (persisted): USB is now a TNC, data -> %s.",
                     dsthx);
            Serial.println(l);
            Serial.println("Exit: KISS cmd 0xFF (runtime), or `kiss off` over BLE console.");
        } else {
            char l[80]; char dsthx[33]; nid_hex(kiss_dst, dsthx);
            bool paused = kiss_pause.active();
            snprintf(l, sizeof(l), "kiss %s dst=%s%s", kiss_mode || paused ? "on" : "off",
                     (kiss_mode || paused) && kiss_dst.is_zero() ? "auto" : dsthx,
                     paused ? " (paused while this USB port is open)" : "");
            Serial.println(l);
        }
    } else if (!strcmp(cmd, "status")) {       // status <node8hex> — on-demand remote telemetry
        char* a = strtok(nullptr, " ");
        node_id_t t = a ? parse_id(a) : node_id_t{};
        if (t.is_zero()) { Serial.println("usage: status <node id, 32 hex>"); return; }
        if (t == my_id) { Serial.println("that's this node — see `info`"); return; }
        uint8_t q[17];   // v2 query = [kind:1][target:16]; the old q[8] silently failed to build
        uint16_t n = mesh::telem_build_query(t, q, sizeof(q));
        if (n) { send_loc_flood(q, n, DEFAULT_TTL, PKT_TELEM); Serial.println("status query sent"); }
    } else if (!strcmp(cmd, "battdump")) {     // last-known battery for every node (cached)
        mesh::TelemCache::View v[mesh::TELEM_CACHE_CAP];
        uint16_t n = telem_cache.snapshot(v, mesh::TELEM_CACHE_CAP, millis());
        char l[96];
        for (uint16_t i = 0; i < n; i++) {
            char orighx[33]; nid_hex(v[i].origin, orighx);
            if (v[i].pct_plus1)
                snprintf(l, sizeof(l), "[batt] %s mv=%u pct=%u age=%lus",
                         orighx, (unsigned)v[i].mv,
                         (unsigned)(v[i].pct_plus1 - 1), (unsigned long)(v[i].age_ms / 1000u));
            else
                snprintf(l, sizeof(l), "[batt] %s UNKNOWN age=%lus",
                         orighx, (unsigned long)(v[i].age_ms / 1000u));
            Serial.println(l);
            if (v[i].cell) Serial.println(loc_line(v[i].origin, v[i].cell, l, sizeof(l)));
        }
        if (!n) Serial.println("[batt] no reports cached yet");
    } else if (!strcmp(cmd, "nbrdump")) {      // announce-derived 1-hop topology (map app)
        char l[112];
        for (auto& c : ann_cache) {
            if (!c.used) continue;
            char srchx[33]; nid_hex(c.src, srchx);
            if (c.batt_pct_plus1)
                snprintf(l, sizeof(l), "[nbrs] %s age=%lus rssi=%d snr=%d batt=%u%%",
                         srchx, (unsigned long)((millis() - c.ms) / 1000u),
                         (int)c.rssi, (int)c.snr, (unsigned)(c.batt_pct_plus1 - 1));
            else
                snprintf(l, sizeof(l), "[nbrs] %s age=%lus rssi=%d snr=%d", srchx,
                         (unsigned long)((millis() - c.ms) / 1000u), (int)c.rssi, (int)c.snr);
            Serial.println(l);
            for (uint8_t i = 0; i < c.n; i++) {
                char rephx[33]; nid_hex(c.rep[i].id, rephx);
                snprintf(l, sizeof(l), "  nbr %s q_rx=%d alias=%u", rephx,
                         (int)(c.rep[i].q * 100), (unsigned)c.rep[i].alias);
                Serial.println(l);
            }
        }
    } else if (!strcmp(cmd, "cad")) {          // cad [on|off] — CSMA listen-before-talk
        char* a = strtok(nullptr, " ");
        if (a && !strcmp(a, "on"))  radio.set_cad(true);
        if (a && !strcmp(a, "off")) radio.set_cad(false);
        char m[64];
        snprintf(m, sizeof(m), "cad %s  busy=%lu forced=%lu",
                 radio.cad_enabled() ? "on" : "off",
                 (unsigned long)radio.cad_busy_count(), (unsigned long)radio.cad_forced_count());
        Serial.println(m);
    } else if (!strcmp(cmd, "rf")) {           // rf [show] | rf <field> <val> | rf apply|revert|default
        char* a = strtok(nullptr, " ");
        char* v = a ? strtok(nullptr, " ") : nullptr;
        if (!a || !strcmp(a, "show")) {
            rf_print(radio.config(), "active");
            if (memcmp(&rf_work, &radio.config(), sizeof(RadioCfg)) != 0)
                rf_print(rf_work, "staged — rf apply to commit");
        } else if (!strcmp(a, "apply")) {
            // Commit staged PHY to the radio. WARNING: changing freq/SF/BW drops this
            // node off-air from any peer still on the old PHY (a coordinated retune).
            int16_t st = radio.apply_config(rf_work);
            if (st == RADIOLIB_ERR_NONE) {
                rf_save(radio.config());          // persist only on success (save-if-dirty)
                Serial.println("[rf] applied + saved");
                rf_print(radio.config(), "active");
            } else {
                char m[48]; snprintf(m, sizeof(m), "[rf] apply FAILED: %d (radio unchanged)", (int)st);
                Serial.println(m);
                rf_work = radio.config();         // resync staging to reality
            }
        } else if (!strcmp(a, "revert")) {
            rf_work = radio.config();
            rf_print(rf_work, "staged=active");
        } else if (!strcmp(a, "default")) {
            rf_work = radio_default_config();
            rf_print(rf_work, "staged defaults — rf apply to commit");
        } else if (v) {
            bool ok = true;
            if      (!strcmp(a, "freq"))     { uint32_t hz = mesh::rf_freq_hz(v); if (hz) rf_work.freq_hz = hz; else { ok = false; Serial.println("[rf] freq: Hz or MHz, e.g. 906625000 or 906.625"); } }
            else if (!strcmp(a, "bw"))       { uint32_t hz = mesh::rf_bw_hz(v); if (hz) rf_work.bw_hz = hz; else { ok = false; Serial.println("[rf] bw: Hz or kHz, e.g. 62500 or 62.5"); } }
            else if (!strcmp(a, "sf"))       rf_work.sf         = (uint8_t)atoi(v);
            else if (!strcmp(a, "cr"))       rf_work.cr         = (uint8_t)atoi(v);
            else if (!strcmp(a, "power") || !strcmp(a, "pwr")) rf_work.power_dbm = (int8_t)atoi(v);
            else if (!strcmp(a, "sync"))     rf_work.sync       = (uint8_t)strtol(v, nullptr, 0);
            else if (!strcmp(a, "preamble") || !strcmp(a, "pre")) rf_work.preamble = (uint16_t)atoi(v);
            else { ok = false; Serial.println("[rf] unknown field (freq|bw|sf|cr|power|sync|preamble)"); }
            if (ok) rf_print(rf_work, "staged — rf apply to commit");
        } else {
            Serial.println("[rf] usage: rf show | rf <freq|bw|sf|cr|power|sync|preamble> <val> | rf apply | rf revert | rf default");
        }
    } else if (!strcmp(cmd, "register")) {     // register <idhex> — assert this node serves id
        char* a = strtok(nullptr, " ");
        uint8_t id[mesh::LOC_ID_MAX];
        uint16_t n = a ? hex_decode(a, id, mesh::LOC_ID_MAX) : 0;
        if (n == 0) { Serial.println("usage: register <idhex> (1..16 bytes)"); }
        else {
            loc_register(id, (uint8_t)n);
            reg_burst_left = 2;
            reg_burst_ms   = millis() + 2000 + (uint32_t)random(0, 2000);
            char l[72]; char myidhx[33]; nid_hex(my_id, myidhx);
            snprintf(l, sizeof(l), "registered %u-byte id at %s",
                                 (unsigned)n, myidhx); Serial.println(l);
        }
    } else if (!strcmp(cmd, "resolve")) {      // resolve <idhex> — find the serving node
        char* a = strtok(nullptr, " ");
        uint8_t id[mesh::LOC_ID_MAX];
        uint16_t n = a ? hex_decode(a, id, mesh::LOC_ID_MAX) : 0;
        if (n == 0) Serial.println("usage: resolve <idhex>");
        else loc_resolve(id, (uint8_t)n, &Serial);   // Serial is *g_con (the source transport)
    } else if (!strcmp(cmd, "dirdump")) {
        loc_dirdump(&Serial);
    } else if (!strcmp(cmd, "help")) {
        Serial.println("send <id> <msg> | block/unblock <id> | info | sbegin <len> <crc> | sdata <hex> | xfer <id> | dump | tunnel");
        Serial.println("rf [show] | rf <freq|bw|sf|cr|power|sync|preamble> <val> | rf apply | rf revert | rf default");
        Serial.println("cad [on|off]   (CSMA listen-before-talk; counters in `info`)");
        Serial.println("register <idhex> | resolve <idhex> | dirdump | nbrdump | batt [cal <mV>] | net [beacon <s>|auto] | loc [<cell>|off] | trace [on|off] | status <id> | battdump | kiss [<id>|off] | pub | anndump | ctrlkey [<64hex>|clear] | ctrlsend <hex>");
#ifdef AGN_BLE
        Serial.println("ble [on|off|unbond] | blepin [random|<6 digits>] | bletest <size> [count]");
#endif
    } else {
        Serial.print("unknown cmd: "); Serial.println(cmd);
    }
}

// Run one console line, routing its output to `out` (the transport it came in on),
// then restore the default sink. Used by both the USB console and the BLE demux.
// ---- Firmware update: staging and install (boards with the update loader, loader/) ----
// A new image is written into slot B while this one runs. `install` checks it, writes a
// request into the status page and restarts; the loader swaps the slots. The new image
// then runs on trial: it confirms itself once it has been up for a minute and has
// verified a neighbour's signed announce. If it has not confirmed when the trial time
// runs out it restarts, and after FWS_MAX_ATTEMPTS trial boots the loader puts the old
// image back. A hang or crash ends in the watchdog and counts the same way.
#ifdef AGN_FW_LOADER
#include "flash/flash_nrf5x.h"
#include "../loader/layout.h"
#include "fwswap.h"
#ifndef AGN_FW_TRIAL_MS
#  define AGN_FW_TRIAL_MS (10UL * 60UL * 1000UL)
#endif
extern "C" { extern uint32_t __etext; extern uint32_t __data_start__; extern uint32_t __stop_fs_data; }
static bool     fw_trial = false, fw_hold = false;
static void fwx_status_line(char* l, size_t cap);
static uint32_t fw_trial_deadline = 0;

static uint32_t fw_own_size() {
    // code and constants, then the initial values of .data and of the two small sections
    // the linker script places after it (.svc_data, .fs_data)
    return ((uint32_t)&__etext - ALN_SLOT_A) + ((uint32_t)&__stop_fs_data - (uint32_t)&__data_start__);
}
static const uint32_t* fw_st() { return (const uint32_t*)ALN_STATUS; }
static bool fw_req_ok() {
    const uint32_t* w = fw_st();
    return w[FWS_W_MAGIC] == FWS_MAGIC && w[FWS_W_COMMIT] == FWS_COMMIT &&
           w[FWS_W_CHECK] == fws_req_check(w[FWS_W_SIZE], w[FWS_W_CRC], w[FWS_W_NPAGES]);
}
static const char* fw_state() {
    const uint32_t* w = fw_st();
    if (!fw_req_ok())                  return "none";
    if (w[FWS_W_ABORT] == FWS_MARK)    return "aborted";       // the staged image failed the loader's check
    if (w[FWS_W_ROLLED] == FWS_MARK)   return "rolled-back";
    if (w[FWS_W_CONFIRM] == FWS_MARK)  return "confirmed";
    if (w[FWS_W_TRIAL] == FWS_MARK)    return "trial";
    return "requested";
}
static uint32_t fw_crc(uint32_t addr, uint32_t size) { return fws_crc32_update(0, (const uint8_t*)addr, size); }

static void fw_confirm() {
    uint32_t v = FWS_MARK;
    flash_nrf5x_write(ALN_STATUS + 4u * FWS_W_CONFIRM, &v, 4);
    flash_nrf5x_flush();
    fw_trial = false;
    Serial.println(fw_st()[FWS_W_CONFIRM] == FWS_MARK ? "[fw] confirmed: this image stays" : "[fw] confirm FAILED to write");
}
static void fw_boot_check() {
    if (strcmp(fw_state(), "trial")) return;
    fw_trial = true; fw_trial_deadline = millis() + AGN_FW_TRIAL_MS;
    Serial.println("[fw] trial boot of a new image");
}
static void fw_tick() {
    if (!fw_trial) return;
    if (!fw_hold && fw_heard_ann && millis() > 60000UL) fw_confirm();
    else if ((int32_t)(millis() - fw_trial_deadline) >= 0) {
        Serial.println("[fw] trial not confirmed, restarting");
        Serial.flush(); node_reboot();
    }
}
// Write part of a new image into slot B. Whole pages are erased and written as they fill.
static bool fw_put(uint32_t off, const uint8_t* data, uint32_t n) {
    if (off + n > (uint32_t)ALN_SLOT_PAGES * FWS_PAGE || off + n < off) return false;
    return flash_nrf5x_write(ALN_SLOT_B + off, data, n) == (int)n;
}
static void fw_install(uint32_t size, uint32_t crc) {
    char l[112];
    flash_nrf5x_flush();
    if (size < 1024 || size > (uint32_t)ALN_SLOT_PAGES * FWS_PAGE) { Serial.println("[fw] install refused: size"); return; }
    uint32_t have = fw_crc(ALN_SLOT_B, size);
    const uint32_t* v = (const uint32_t*)ALN_SLOT_B;
    bool vec_ok = v[0] >= 0x20000000UL && v[0] <= 0x20040000UL && (v[1] & 1) && v[1] >= ALN_SLOT_A && v[1] < ALN_SLOT_B;
    if (have != crc || !vec_ok) {
        snprintf(l, sizeof(l), "[fw] install refused: staged crc=%08lX want=%08lX vectors=%s", (unsigned long)have, (unsigned long)crc, vec_ok ? "ok" : "bad");
        Serial.println(l); return;
    }
    uint32_t own = fw_own_size() + 256;          // a little over: the old image must come back whole
    uint32_t big = size > own ? size : own;
    uint32_t hdr[8]; memset(hdr, 0xFF, sizeof(hdr));
    fws_make_request(hdr, size, crc, (big + FWS_PAGE - 1) / FWS_PAGE);
    flash_nrf5x_erase(ALN_STATUS);
    flash_nrf5x_write(ALN_STATUS, hdr, sizeof(hdr));
    flash_nrf5x_flush();
    if (!fw_req_ok()) { Serial.println("[fw] install FAILED: could not write the request"); return; }
    snprintf(l, sizeof(l), "[fw] install requested: %lu bytes crc=%08lX, restarting", (unsigned long)size, (unsigned long)crc);
    Serial.println(l);
    reboot_at = millis() + 1500;
}
static void fw_console(char* a) {
    char l[128];
    if (!a) {
        uint32_t own = fw_own_size();
        snprintf(l, sizeof(l), "fw running=%lu bytes crc=%08lX  state=%s%s  slot=%lu bytes", (unsigned long)own,
                 (unsigned long)fw_crc(ALN_SLOT_A, own), fw_state(), fw_trial ? (fw_hold ? " (held)" : " (on trial)") : "",
                 (unsigned long)ALN_SLOT_PAGES * FWS_PAGE);
        Serial.println(l);
        fwx_status_line(l, sizeof(l)); Serial.println(l);
    } else if (!strcmp(a, "put")) {                 // fw put <offset> <hex>
        char* o = strtok(nullptr, " "); char* h = strtok(nullptr, " ");
        static uint8_t buf[112];
        uint16_t n = h ? hex_decode(h, buf, sizeof(buf)) : 0;
        uint32_t off = o ? strtoul(o, nullptr, 10) : 0;
        snprintf(l, sizeof(l), (n && fw_put(off, buf, n)) ? "ok %lu" : "err %lu", (unsigned long)off);
        Serial.println(l);
    } else if (!strcmp(a, "crc")) {                 // fw crc <size>: CRC-32 of what is staged
        char* z = strtok(nullptr, " "); uint32_t size = z ? strtoul(z, nullptr, 10) : 0;
        flash_nrf5x_flush();
        if (!size || size > (uint32_t)ALN_SLOT_PAGES * FWS_PAGE) { Serial.println("usage: fw crc <bytes>"); return; }
        snprintf(l, sizeof(l), "fw staged crc=%08lX", (unsigned long)fw_crc(ALN_SLOT_B, size)); Serial.println(l);
    } else if (!strcmp(a, "install")) {             // fw install <size> <crc32 hex>
        char* z = strtok(nullptr, " "); char* c = strtok(nullptr, " ");
        if (!z || !c) { Serial.println("usage: fw install <bytes> <crc32 hex>"); return; }
        fw_install(strtoul(z, nullptr, 10), strtoul(c, nullptr, 16));
    } else if (!strcmp(a, "confirm")) {
        if (fw_trial) fw_confirm(); else Serial.println("[fw] not on trial");
    } else if (!strcmp(a, "hold")) {                // bench: this boot does not confirm itself
        fw_hold = true; Serial.println("[fw] held: no automatic confirm this boot");
    } else Serial.println("usage: fw | fw put <offset> <hex> | fw crc <bytes> | fw install <bytes> <crc32> | fw confirm | fw hold");
}

// ---- Firmware update: receiving an image over the mesh ----
// A signed manifest (SET key CTRL_SET_FW: size and blake2b-224) starts it. Slot B is erased
// a page a loop pass, then DATA chunks are written as they arrive, each once. When all are
// in, the hash is checked over the whole image; only a match makes it installable, by the
// signed CTRL_SET_FWGO. The manifest is kept in a small file so a restart does not lose
// the transfer: what is already in flash is counted again at boot.
static mesh::FwxRx fwx;
static uint8_t     fwx_state = mesh::FWX_IDLE;
static uint8_t     fwx_hash[mesh::FWX_HASH_BYTES];
static uint16_t    fwx_page = 0;
static const char     FWX_PATH[] = "/agn_fwx.cfg";
static const uint32_t FWX_MAGIC  = 0x58464741;   // "AGFX"
struct __attribute__((packed)) FwxStore { uint32_t magic; uint32_t size; uint8_t hash[mesh::FWX_HASH_BYTES]; uint8_t erased; uint8_t pad[3]; };

static void fwx_save(bool erased) {
    FwxStore w; memset(&w, 0, sizeof(w));
    w.magic = FWX_MAGIC; w.size = fwx.size(); memcpy(w.hash, fwx_hash, sizeof(w.hash)); w.erased = erased ? 1 : 0;
    store_save(FWX_PATH, &w, sizeof(w));
}
static bool fwx_blank(uint32_t addr, uint32_t n) {
    const uint8_t* p = (const uint8_t*)addr;
    while (n--) if (*p++ != 0xFF) return false;
    return true;
}
static void fwx_verify() {
    uint8_t h[mesh::FWX_HASH_BYTES];
    flash_nrf5x_flush();
    crypto_blake2b(h, sizeof(h), (const uint8_t*)ALN_SLOT_B, fwx.size());
    fwx_state = memcmp(h, fwx_hash, sizeof(h)) ? mesh::FWX_BAD : mesh::FWX_STAGED;
    Serial.println(fwx_state == mesh::FWX_STAGED ? "[fwx] image complete, hash ok: staged" : "[fwx] image complete, hash MISMATCH");
}
// A chunk counts as present when flash holds something for it. One that crosses a page
// boundary needs both parts: the second part may have been lost with the page cache.
static bool fwx_chunk_in_flash(uint16_t idx) {
    uint32_t a = ALN_SLOT_B + (uint32_t)idx * mesh::FWX_CHUNK, n = fwx.chunk_len(idx);
    uint32_t split = FWS_PAGE - (a % FWS_PAGE);
    if (split >= n) return !fwx_blank(a, n);
    return !fwx_blank(a, split) && !fwx_blank(a + split, n - split);
}
static void fwx_boot() {
    FwxStore rec; File f(InternalFS);
    if (!f.open(FWX_PATH, FILE_O_READ)) return;
    int n = f.read((void*)&rec, sizeof(rec)); f.close();
    if (n != (int)sizeof(rec) || rec.magic != FWX_MAGIC || !fwx.begin(rec.size)) return;
    memcpy(fwx_hash, rec.hash, sizeof(fwx_hash));
    if (!rec.erased) { fwx_state = mesh::FWX_PREPARING; fwx_page = 0; return; }
    for (uint16_t i = 0; i < fwx.total(); i++) if (fwx_chunk_in_flash(i)) fwx.mark(i);
    fwx_state = mesh::FWX_RECEIVING;
    if (fwx.complete()) fwx_verify();
}
static bool fwx_manifest(const uint8_t* v) {
    uint32_t size = (uint32_t)v[0] | ((uint32_t)v[1] << 8) | ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24);
    if (size < 1024 || size > (uint32_t)ALN_SLOT_PAGES * FWS_PAGE) return false;
    bool same = size == fwx.size() && !memcmp(v + 4, fwx_hash, sizeof(fwx_hash));
    if (same && fwx_state != mesh::FWX_IDLE && fwx_state != mesh::FWX_BAD) return true;   // keep what has arrived
    flash_nrf5x_flush();
    fwx.begin(size); memcpy(fwx_hash, v + 4, sizeof(fwx_hash));
    fwx_state = mesh::FWX_PREPARING; fwx_page = 0;
    fwx_save(false);
    Serial.println("[fwx] manifest accepted, erasing the slot");
    return true;
}
static bool fwx_go(const uint8_t* v) {
    if (fwx_state != mesh::FWX_STAGED || memcmp(v, fwx_hash, sizeof(fwx_hash))) return false;
    uint32_t size = fwx.size();
    InternalFS.remove(FWX_PATH);                 // after the swap slot B holds the old image
    fwx_state = mesh::FWX_IDLE; fwx.clear();
    fw_install(size, fw_crc(ALN_SLOT_B, size));
    if (!reboot_at) return false;
    reboot_at = millis() + 3000;                 // let the acknowledgement go out first
    return true;
}
static void fwx_status_line(char* l, size_t cap) {
    snprintf(l, cap, "fwx state=%u have=%u/%u", (unsigned)fwx_state, (unsigned)fwx.have(), (unsigned)fwx.total());
}
static void fwx_tick() {
    if (fwx_state != mesh::FWX_PREPARING) return;
    uint16_t pages = (uint16_t)((fwx.size() + FWS_PAGE - 1) / FWS_PAGE);
    if (fwx_page < pages) {                       // one page a pass: an erase takes about 85 ms
        uint32_t a = ALN_SLOT_B + (uint32_t)fwx_page * FWS_PAGE;
        if (!fwx_blank(a, FWS_PAGE)) flash_nrf5x_erase(a);
        fwx_page++;
        return;
    }
    fwx_save(true);
    fwx_state = mesh::FWX_RECEIVING;
    Serial.println("[fwx] slot erased, receiving");
}
static void fwx_on_msg(node_id_t src, const uint8_t* pay, uint16_t plen) {
    uint16_t idx, n; const uint8_t* data;
    if (plen >= 1 && pay[0] == mesh::FWX_QUERY) {
        mesh::FwxStatus st; fwx.status(fwx_state, &st);
        uint8_t out[7 + 4 * mesh::FWX_MAX_RANGES];
        uint16_t len = mesh::fwx_build_status(st, out, sizeof(out));
        if (len) send_loc_unicast(src, out, len, PKT_FW);
    } else if (fwx_state == mesh::FWX_RECEIVING && mesh::fwx_parse_data(pay, plen, &idx, &data, &n) && fwx.wants(idx, n)) {
        if (fw_put((uint32_t)idx * mesh::FWX_CHUNK, data, n)) fwx.mark(idx);
        if (fwx.complete()) fwx_verify();
    }
}
#endif

static void console_exec(char* line, Print* out) {
    g_con = out;
    handle_command(line);
    g_con = &Serial;
}

// Does a program on the USB host have the port open? The ESP32-S3's USB serial unit does not
// report that (DTR): it only knows whether a cable with a host is there. But a port nobody has
// open is not read either, so what the console printed last stays in the output FIFO.
// Meaningful only while the console prints, i.e. not in RNode mode.
// With a separate serial chip there is nothing to see at all: the port counts as open for 30 s
// after the host last sent something. rlmctl asks every 3 s; the set-up page wakes the node again.
static uint32_t usb_rx_ms = 0;
static bool usb_port_open() {
#if defined(AGN_USB_UART)
    return millis() - usb_rx_ms < 30000;
#elif defined(ESP32) && ARDUINO_USB_MODE
    static uint32_t read_ms = 0;
    if ((bool)usb_serial && usb_serial_jtag_ll_txfifo_writable()) read_ms = millis();
    return millis() - read_ms < 1000;
#else
    return (bool)usb_serial;
#endif
}

static void poll_console() {
    // Text-line console until `tunnel` switches us to a binary HDLC pipe.
    static char    buf[720];
    static uint16_t len = 0;
    // HDLC decode state (tunnel mode) — sized for a full host frame (envelope+payload)
    static uint8_t  frame[2 + sizeof(node_id_t) + TUN_HOST_MAX];
    static uint16_t flen = 0;
    static bool     in_frame = false, esc = false;

    if (kiss_pause.active() && kiss_pause.resume(usb_port_open(), millis())) { kiss_mode = true; len = 0; }

    // Synced here, not where kiss_mode is set, so the `kiss <id>` command's own
    // confirmation still prints before the USB console goes silent.
    usb_serial.quiet = kiss_mode;

    while (Serial.available()) {
        uint8_t c = (uint8_t)Serial.read();
        usb_rx_ms = millis();

        if (kiss_mode) {
            // USB is a KISS TNC: data frames go to the pinned destination; the
            // standard 0xFF 'return' command drops back to the text console
            // until it closes the port (`kiss off` clears the persisted setting).
            if (kiss_rx.feed(c)) {
                uint8_t cmd = kiss_rx.frame()[0];
                if (cmd == 0xFE) {
                    // Bench aid: print `info` without leaving KISS mode, so a BLE host's
                    // session on this node is not disturbed.
                    char c2[] = "info";
                    usb_serial.quiet = false; console_exec(c2, &Serial); Serial.flush(); usb_serial.quiet = true;
                } else if (cmd == mesh::KISS_CMD_RETURN) {
                    kiss_mode = false; kiss_pause.begin(); usb_serial.quiet = false;
                    Serial.println("KISS: returned to console (persisted setting unchanged)");
                } else {
                    mesh::RNodeReply rr;
                    rnode.set_battery(batt_last_mv ? batt_pct(batt_last_mv) : 0);
                    mesh::RNodeResponder::Result res = rnode.handle(kiss_rx.frame(), kiss_rx.len(), &rr);
                    if (rr.len) {
                        uint8_t rf[16]; uint16_t rn = mesh::kiss_encode(rr.cmd, rr.data, rr.len, rf, sizeof(rf));
                        if (rn) usb_serial.write_raw(rf, rn);
                    }
                    // RNode data is cmd 0x00 only (0x30/0x40/0x50/0x90 are RNode commands, not
                    // KISS ports); other low-nibble-0 cmds keep the plain-KISS data meaning.
                    if (res == mesh::RNodeResponder::DATA ||
                        (res == mesh::RNodeResponder::UNKNOWN && (cmd & 0x0F) == mesh::KISS_CMD_DATA && kiss_rx.len() > 1))
                    {
                        const uint8_t* kp = kiss_rx.frame() + 1; uint16_t kn = (uint16_t)(kiss_rx.len() - 1);
                        if (kiss_dst.is_zero()) rns_host_send(kp, kn); else tunnel_send(kiss_dst, kp, kn);
                    }
                }   // other commands (TXDELAY etc.) accepted and ignored, per KISS
            }
            continue;
        }

        if (kiss_pause.detect(c)) {
            kiss_mode = true; usb_serial.quiet = true; len = 0;
            kiss_rx.feed(0xC0); kiss_rx.feed(0x08); kiss_rx.feed(0x73);
            continue;
        }

        if (!tunnel_mode) {
            if (line_end(c)) {
                if (len > 0) { buf[len] = 0; Serial.print("> "); Serial.println((char*)buf); console_exec((char*)buf, &Serial); len = 0; }
            } else if (len < sizeof(buf) - 1) {
                buf[len++] = (char)c;
            }
            continue;
        }

        // --- tunnel: demux HDLC data frames vs. text console lines (like ble_poll) ---
        // 0x7E-delimited bytes are tunnel frames; plain text lines are console commands
        // (so `register`/`resolve`/`rf`/… work over the USB tunnel, not just BLE).
        if (c == HDLC_FLAG) {
            if (in_frame) { in_frame = false; if (flen > 0) tunnel_rx_frame(frame, flen); }
            else          { in_frame = true; flen = 0; esc = false; }
            len = 0;                                 // a frame boundary is never part of a line
        } else if (in_frame) {
            if (flen < sizeof(frame)) {
                if (c == HDLC_ESC) esc = true;
                else { frame[flen++] = esc ? (c ^ HDLC_ESC_MASK) : c; esc = false; }
            }
        } else if (line_end(c)) {
            if (len > 0) { buf[len] = 0; console_exec((char*)buf, &Serial); len = 0; }
        } else if (len < sizeof(buf) - 1) {
            buf[len++] = (char)c;
        }
    }
}

// --- HardFault reporter (nRF52 / Cortex-M only; ESP32 has its own panic backtrace) ---------
// USB-CDC can't flush inside a fault handler, so we stash the faulting PC/LR/fault-status in
// noinit RAM (survives the reset), reboot, and print it at startup as a [FAULT] line. Cheap
// safety net: any future HardFault self-reports its address instead of just freezing.
#if !defined(ESP32)
struct FaultInfo { uint32_t magic, pc, lr, psr, cfsr, hfsr, sp; };
__attribute__((section(".noinit"))) static volatile FaultInfo g_fault;
static const uint32_t FAULT_MAGIC = 0xFA017ED5u;

extern "C" void hardfault_capture(uint32_t* sp) {
    g_fault.magic = FAULT_MAGIC;
    g_fault.lr   = sp[5];
    g_fault.pc   = sp[6];
    g_fault.psr  = sp[7];
    g_fault.cfsr = SCB->CFSR;
    g_fault.hfsr = SCB->HFSR;
    g_fault.sp   = (uint32_t)sp;
    NVIC_SystemReset();
    for (;;) {}
}
extern "C" __attribute__((naked)) void HardFault_Handler(void) {
    __asm volatile(
        "tst lr, #4            \n"
        "ite eq                \n"
        "mrseq r0, msp         \n"
        "mrsne r0, psp         \n"
        "b hardfault_capture   \n");
}
#endif

void setup() {
    boot_ms = millis();
    Serial.begin(115200);
#ifdef AGN_HIGH_PINS
    { static const uint8_t hi[] = AGN_HIGH_PINS;   // select lines of other chips on the radio's SPI wires
      for (uint8_t p : hi) { digitalWrite(p, HIGH); pinMode(p, OUTPUT); digitalWrite(p, HIGH); } }
#endif
#ifdef AGN_OFF_PINS
    { static const uint8_t off[] = AGN_OFF_PINS;   // lines the board leaves to us: held low (off)
      for (uint8_t p : off) { pinMode(p, OUTPUT); digitalWrite(p, LOW); } }
#endif
#ifdef LED_BUILTIN
    pinMode(LED_BUILTIN, OUTPUT); led_off();   // heartbeat / radio-fault indicator (see loop & below)
#endif
    // Brief wait for a USB host to attach, so the banner isn't lost — never spin
    // forever (headless nodes have no host).
    uint32_t t0 = millis();
    while (!Serial && (millis() - t0) < 2000) { /* wait for monitor, briefly */ }

#if defined(ESP32)
    { esp_reset_reason_t why = esp_reset_reason();
      if (why == ESP_RST_TASK_WDT || why == ESP_RST_INT_WDT || why == ESP_RST_WDT) Serial.println("[wdt] restarted after a hang");
      else if (why == ESP_RST_PANIC) Serial.println("[FAULT] restarted after a crash"); }
#else
    if (g_fault.magic == FAULT_MAGIC) {   // a HardFault was captured before the last reset
        g_fault.magic = 0;
        char fb[128];
        snprintf(fb, sizeof(fb),
                 "[FAULT] pc=%08lX lr=%08lX psr=%08lX cfsr=%08lX hfsr=%08lX sp=%08lX",
                 (unsigned long)g_fault.pc, (unsigned long)g_fault.lr, (unsigned long)g_fault.psr,
                 (unsigned long)g_fault.cfsr, (unsigned long)g_fault.hfsr, (unsigned long)g_fault.sp);
        Serial.println(fb);
        Serial.flush();
    }
#endif

    my_id = node_key_init();   // load or mint the node's Ed25519 keypair; id = blake2b(pubkey)
    randomSeed(nid_fold(my_id));
    static mesh::Router router_inst(my_id);   // static storage, no heap
    router = &router_inst;
    rns_edge.init(my_id);
    rns_fanout.init(millis(), RNS_FANOUT_SHARE_PERMILLE, RNS_FANOUT_BURST_MS, RNS_FANOUT_START_MS);
    sar_out.init(TQ_DRAIN_GRACE_MS, TQ_DONE_GAP_MS, 700);   // the gap is re-derived from the PHY in sar_tx_tick
    // Start data packet ids and transfer ids somewhere new on each boot. Peers remember
    // the last 64 (sender, packet id) pairs with no ageing, and finished transfers by
    // (sender, transfer id), to drop duplicates. A rebooted node that began at 0 again
    // had its first packets link-ACKed and then dropped as duplicates by every peer that
    // had heard it before. Drawn from the hardware RNG, like the node key just above
    // and still before the SoftDevice starts: random() is seeded from the node id and
    // boot timing repeats to the microsecond, so neither changes between boots.
    // loc_pktid numbers the control plane (command acks, status and firmware replies): from 0,
    // a restarted node applied commands but its acks and replies were dropped by its peers.
    { uint8_t r[6]; entropy_fill(r, sizeof(r));
      const mesh::BootIds b = mesh::boot_ids(r);
      sar_xfer_id = b.sar_xfer; data_seq = b.data_seq; loc_pktid = b.loc_pktid; }
    rns_replay.clear();
    static mesh::Forwarder fwd_inst(my_id, router_inst);
    forwarder = &fwd_inst;

    Serial.println();
    Serial.println("=== LoRa Mesh Backbone — Phase 0 link prober ===");
    char banner[96]; char myidhx[33]; nid_hex(my_id, myidhx);
    snprintf(banner, sizeof(banner), "fw=%s  built=%s  node=%s",
             AGN_FW_VERSION, FW_BUILD, myidhx);
    Serial.println(banner);
    // Security: a node with no keypair (built with -DAGN_NODE_ID=…) cannot sign its
    // announces, so peers can't verify its id↔key binding. That's bench/debug-only — make
    // it impossible to ship one by accident: warn loudly, every boot.
    if (!node_have_key) {
        Serial.println("*** WARNING: UNSIGNED NODE — no keypair (AGN_NODE_ID override).");
        Serial.println("*** Announces are NOT signed and the node id is unverifiable.");
        Serial.println("*** Bench/debug only — DO NOT deploy this build. See SECURITY.md.");
    }
    snprintf(banner, sizeof(banner), "PHY: %d.%03d MHz BW250 SF%d CR4/%d sync=0x%02X",
             (int)PHY_FREQ_MHZ, (int)((PHY_FREQ_MHZ - (int)PHY_FREQ_MHZ) * 1000 + 0.5f),
             (int)PHY_SF, (int)PHY_CODING_RATE, (unsigned)PHY_SYNC_WORD);
    Serial.println(banner);
    snprintf(banner, sizeof(banner), "header=%u bytes (link=%u net=%u)",
             (unsigned)HEADER_BYTES, (unsigned)sizeof(LinkHeader),
             (unsigned)sizeof(NetHeader));
    Serial.println(banner);

    batt_cfg_load();   // restore the battery calibration scale (LittleFS, like rf/ble)
    batt_refresh();
    loc_cfg_load();    // location, if one was set
    pwr_cfg_load();    // idle sleep and the low-battery cut-off
#ifdef AGN_FW_LOADER
    fw_boot_check();   // a new image runs on trial until it confirms itself
    fwx_boot();        // a transfer that was under way continues
#endif
    net_cfg_load();    // restore the beacon-period setting (0 = auto-by-SF)
    kiss_cfg_load();   // restore KISS TNC mode (the node can boot as a TNC appliance)
#ifdef AGN_APP
    kiss_mode = false; kiss_dst = node_id_t{};   // USB is the console: the app is not out there
#endif
    node_cfg_load();   // restore the node's name
    ctrl_cfg_load();   // restore the controller pubkey + replay counter

#ifdef AGN_BLE
    cfg_load();    // restore the persisted PIN + BLE-enabled state from flash (no SoftDevice needed)
    if (cfg_first_boot) cfg_save();          // persist the freshly-generated PIN (SD-safe write)
    if (cfg_ble_enabled) ble_start_adv();    // was on before reboot -> bring up the SoftDevice + advertise
    // If BLE was off, the SoftDevice is left disabled: zero runtime/power cost until `ble on`.
    { char m[72]; snprintf(m, sizeof(m), "BLE compiled in. PIN=%s advertising=%d stack=%s (persisted)",
                           ble_pin, (int)ble_advertising, ble_inited ? "up" : "lazy"); Serial.println(m); }
#endif

#ifdef AGN_SCREEN
    screen.begin();
    Serial.println(screen.present() ? "screen: found" : "screen: none");
    screen.message("RLM", AGN_FW_VERSION);
#endif
    Serial.println("initializing radio...");
    Serial.flush();
    RadioCfg rfcfg = rf_load();   // persisted PHY, or compile-time defaults on first boot
    rfcfg.power_dbm = radio_real_power(rfcfg.power_dbm);
    trim_load();
    rf_work = rfcfg;              // staging copy starts from what's actually applied
    rf_print(rfcfg, "active");
    int16_t st = radio.begin(on_rx, rfcfg);
    // LED semaphore (serial is unreliable over WSL/usbip):
    //   solid          -> radio.begin() HUNG (never returned)
    //   FAST blink ~5Hz -> radio.begin() returned an ERROR (code in serial if avail)
    //   slow blink (3s) -> success, main loop running (see heartbeat below)
    if (st != RADIOLIB_ERR_NONE) {
        // Try again from a restart after a minute: a node out of reach must not stay here.
        uint32_t lastp = 0, failed_at = millis();
        while (true) {
            if (millis() - failed_at > 60000UL) node_reboot();
#ifdef LED_BUILTIN
            led_on();  delay(100);
            led_off(); delay(100);
#endif
            if (millis() - lastp > 1500) {
                lastp = millis();
                char m[64];
                snprintf(m, sizeof(m), "RADIO INIT FAILED: %d", (int)st);
#ifdef AGN_SCREEN
                screen.message("RADIO FAILED", m + 19);
#endif
                Serial.println(m);
            }
        }
    }
    Serial.println("radio up, listening...");
    Serial.println("commands: send <hexid> <msg> | block <hexid> | unblock <hexid> | info | help");
    next_beacon_ms = millis() + 2000 + (uint32_t)random(0, 4000);   // say hello soon after boot
    next_tick_ms   = millis() + TICK_PERIOD_MS;
    next_arq_ms    = millis() + ARQ_TICK_MS;
#ifdef AGN_APP
    builtin_app::begin({ rns_host_send, AGN_FW_VERSION, rfcfg.freq_hz, rfcfg.bw_hz, rfcfg.sf, rfcfg.cr, rfcfg.power_dbm });
#endif
}

#if defined(NRF52_SERIES)
// Hardware watchdog — the self-recovery rail for nodes deployed out of physical
// reach (tower repeaters): any hang that stops the main loop (the v2 stack-overflow
// class, a wedged SPI transaction, SoftDevice deadlock) becomes a reboot instead of
// a truck roll. 60 s is ~15x the longest legitimate loop stall (the 1.2 s BLE
// notify-frame budget); the nRF52 WDT cannot be stopped once started, but any reset
// (including NVIC_SystemReset and the DFU/bootloader entry path) clears it, so
// scheduled reboots and reflashing are unaffected. SLEEP_Run keeps it counting
// through sd_app_evt_wait; PAUSE during debugger halt stays default (halted).
static void wdt_arm() {
    if (NRF_WDT->RUNSTATUS) return;                      // already running (warm start)
    NRF_WDT->CONFIG = WDT_CONFIG_SLEEP_Run << WDT_CONFIG_SLEEP_Pos;
    NRF_WDT->CRV    = 60ul * 32768ul;                    // 60 s @ 32.768 kHz
    NRF_WDT->RREN   = WDT_RREN_RR0_Msk;
    NRF_WDT->TASKS_START = 1;
}
static inline void wdt_feed() { NRF_WDT->RR[0] = WDT_RR_RR_Reload; }
#elif defined(ESP32)
// The same rail on the ESP32-S3: the task watchdog watches this loop and restarts the chip
// when it has not been fed for 60 s.
#  if ESP_IDF_VERSION_MAJOR >= 5
// Arduino core 3.x (the ESP32-C6 build) starts the task watchdog itself: reconfigure it.
static void wdt_arm() {
    esp_task_wdt_config_t c = { .timeout_ms = 60000, .idle_core_mask = 0, .trigger_panic = true };
    if (esp_task_wdt_reconfigure(&c) != ESP_OK) esp_task_wdt_init(&c);
    esp_task_wdt_add(NULL);
}
#  else
static void wdt_arm() { esp_task_wdt_init(60, true); esp_task_wdt_add(NULL); }
#  endif
static inline void wdt_feed() { esp_task_wdt_reset(); }
#endif

// Low-battery cut-off: stop the radio and BLE and sleep, looking at the battery once a
// minute. Never returns: the node reboots into normal service when the battery is back
// at the resume level (or someone types at the USB console).
static void lowbatt_cutoff() {
    char l[96];
    snprintf(l, sizeof(l), "[pwr] battery %u mV is under %u mV: radio off, sleeping until %u mV",
             (unsigned)batt_last_mv, (unsigned)pwr_cut_mv, (unsigned)pwr_resume_mv);
    Serial.println(l); Serial.flush();
#ifdef AGN_BLE
    if (ble_inited) {
        Bluefruit.Advertising.restartOnDisconnect(false);
        if (ble_connected) Bluefruit.disconnect(Bluefruit.connHandle());
        ble_stop_adv();
    }
#endif
    radio.sleep();
#ifdef AGN_SCREEN
    screen.on(false);
#endif
    for (;;) {
        for (uint8_t i = 0; i < 60; i++) {
            wdt_feed();
            delay(1000);                              // an RTOS delay: the MCU sleeps through it
            if (Serial.available()) node_reboot();    // someone is at the USB console
        }
        batt_refresh();
        if (batt_last_mv >= pwr_resume_mv || batt_last_mv < PWR_PLAUSIBLE_MV) node_reboot();
    }
}

#ifdef AGN_SCREEN
// Once a second while lit: a minute after a start (not on a node set to sleep) or a button press.
static void screen_tick() {
    static uint32_t next_ms = 3000;                  // the start-up message stays a moment
    static mesh::ScreenTimer timer; static uint32_t btn_ms = 0; static bool btn = false;
    if (millis() - btn_ms >= 20) { btn_ms = millis(); btn = screen_button(); }
    const bool was = screen.is_on();
    screen.on(timer.tick(btn, !pwr_sleep, millis()));
    if (!was && screen.is_on()) next_ms = millis();  // lit again: show the state of now
    screen.tick();
    if (!screen.is_on() || (int32_t)(millis() - next_ms) < 0) return;
    next_ms = millis() + 1000;
    mesh::NodeStatus s;
    char id[33], nm[16]; nid_hex(my_id, id); snprintf(nm, sizeof(nm), "RLM-%.8s", id);
    s.title = node_name[0] ? node_name : nm;
    s.nodes = router->routes().count() ? router->routes().count() - 1u : 0;
    for (uint8_t i = 0; i < mesh::MAX_NEIGHBORS; i++) {
        const mesh::Neighbor* n = router->neighbors().at(i);
        if (!n->used) continue;
        s.direct++;
        const AnnCache* c = ann_cache_find(n->id);
        if (!c) continue;
        const int r = (int)c->rssi;
        if (!s.rssi_best || r > s.rssi_best)   s.rssi_best = r;
        if (!s.rssi_worst || r < s.rssi_worst) s.rssi_worst = r;
    }
    s.sent = radio.tx_count(); s.heard = radio.rx_count();
    s.ble_on = ble_advertising; s.ble_connected = ble_connected; s.pin = ble_pin;
    s.batt_mv = batt_last_mv; s.batt_pct = batt_last_mv ? batt_pct(batt_last_mv) : 0;
    s.up_s = (millis() - boot_ms) / 1000u;
    static mesh::StatusLines l; l.format(s);
    screen.show(l, millis());
}
#endif

static void agn_loop_once() {
    static bool wdt_armed = false;
    if (!wdt_armed) { wdt_armed = true; wdt_arm(); Serial.println("[wdt] armed 60s"); }
    wdt_feed();
    // 0) Bring-up heartbeat: a line every ~3 s so a monitor opened at any moment
    //    sees the node is alive (and whether it has found neighbours), without
    //    waiting for the ~10 s beacon cadence.
    static uint32_t next_hb_ms = 0;
    static uint32_t next_batt_ms = 0;
    if ((int32_t)(millis() - next_batt_ms) >= 0) {   // ~60 s cached battery read
        batt_refresh();
        next_batt_ms = millis() + 60000;
        // Three low readings a minute apart, the first of them possibly at boot: a node
        // that browned out and restarted goes back to sleep before it has sent much.
        static uint8_t low_n = 0;
        low_n = pwr_batt_low() ? (uint8_t)(low_n + 1) : 0;
        if (low_n >= 3) lowbatt_cutoff();
    }
    if ((int32_t)(millis() - next_hb_ms) >= 0) {
        static char hb[140];  // static: keep the hot loop's stack frame minimal
        char myidhx[33]; nid_hex(my_id, myidhx);
        int hn = snprintf(hb, sizeof(hb), "[hb] up=%lus  node=%s  nbrs=%u routes=%u txq=%u stk=%u",
                 (unsigned long)((millis() - boot_ms) / 1000u), myidhx,
                 (unsigned)(router ? router->neighbors().count() : 0),
                 (unsigned)(router ? router->routes().count() : 0),
                 (unsigned)txq_count,
                 (unsigned)uxTaskGetStackHighWaterMark(NULL));  // words of stack never yet used
        if (batt_last_mv && hn > 0 && hn < (int)sizeof(hb))
            snprintf(hb + hn, sizeof(hb) - hn, " batt=%umV/%u%%",
                     (unsigned)batt_last_mv, (unsigned)batt_pct(batt_last_mv));
        Serial.println(hb);
#ifdef AGN_BLE
        static char bl[176];  // static: growing this on-stack was THE stack tipper
        // No PIN here: the pairing PIN appears ON DEMAND only (`ble`, `blepin`) —
        // a secret has no business in 3-second telemetry that lands in every log.
        // ci = granted connection interval in 1.25ms units (24 = 30ms); qfull/drop
        // are the notify back-pressure counters (BR-11) — drop should stay 0.
        snprintf(bl, sizeof(bl), "[ble] adv=%d connected=%d rx=%lu tx=%lu frames=%lu fmax=%u ci=%u qfull=%lu drop=%lu rxlost=%lu hostdrop=%lu",
                 (int)ble_advertising, (int)ble_connected,
                 (unsigned long)ble_rxb, (unsigned long)ble_txb,
                 (unsigned long)ble_frames, (unsigned)ble_open_max,
                 (unsigned)ble_ci_logged,
                 (unsigned long)ble_tx_qfull, (unsigned long)ble_tx_drops,
                 (unsigned long)ble_rx_lost, (unsigned long)tun_dropped);
        Serial.println(bl);   // watch this stay connected=1 through the LoRa beacons above
#endif
#ifdef LED_BUILTIN
        // A 15 ms wink per heartbeat, not a 50%-duty blink: the old toggle left the
        // LED lit half of all time (~30 mAh/day — as much as the SF9 beacon budget).
        // Solar nodes can't pay mA for decoration. Fault patterns stay loud.
        led_on();
        led_off_ms = millis() + 15;
#endif
        next_hb_ms = millis() + 3000;
    }
#ifdef LED_BUILTIN
    if (led_off_ms && (int32_t)(millis() - led_off_ms) >= 0) {
        led_off();
        led_off_ms = 0;
    }
#endif

    // 1) Service the radio (TX-done / RX-done). Cheap when nothing is pending; this
    //    is the only place SPI work happens, keeping the radio core non-blocking.
    radio.poll();
    trim_tick();
    { static uint32_t seen = 0;
      if (radio.recover_count() != seen) {
          seen = radio.recover_count();
          char l[80]; snprintf(l, sizeof(l), "[radio] stopped answering: set up again (%lu since boot)%s",
                               (unsigned long)seen, radio.recover_failed() ? ", FAILED" : "");
          Serial.println(l);
          if (radio.recover_failed() >= 6) node_reboot();     // half a minute without a radio
      } }
#ifdef AGN_EVLOG
    { static uint32_t seen = 0;          // 'S' = the frame handed over at the last 'T' is now on air
      if (radio.tx_starts() != seen) { seen = radio.tx_starts(); ev('S', nullptr, (uint16_t)(millis() - radio.tx_start_ms())); } }
#endif

    // 2) Drain the outbound queue to the radio whenever it's free.
    txq_pump();

    // 3) Time to beacon? Enqueue it — but stay quiet during an active file transfer
    //    (sending, or recently received a fragment): half-duplex means our beacon
    //    would clobber an in-flight fragment/ACK. Reschedule so we resume after.
    if ((int32_t)(millis() - next_beacon_ms) >= 0) {
        if (sar_tx_active || sar_resend_active || sar_out_airing() || (int32_t)(millis() - sar_quiet_until) < 0) {
            next_beacon_ms = millis() + 2000;   // defer; recheck shortly
        } else {
            send_beacon();
            next_beacon_ms = schedule_next_beacon();
            // More neighbours waiting for their first report than one beacon holds.
            if (router && router->neighbors().untold()) beacon_soon();
        }
    }

    // 4) Hop-by-hop ARQ: retransmit unacked frames / give up after the retry limit.
    if ((int32_t)(millis() - next_arq_ms) >= 0) {
        arq.tick(millis(), arq_resend, nullptr);
        next_arq_ms = millis() + ARQ_TICK_MS;
    }

    // 5) Age out neighbours/routes we've stopped hearing.
    if (router && (int32_t)(millis() - next_tick_ms) >= 0) {
        // Timeouts derive from the configured beacon period (see net_cfg).
        router->tick(millis(), neighbor_timeout_ms(), route_timeout_ms());
        next_tick_ms = millis() + TICK_PERIOD_MS;
    }

    // 6) Drive an in-progress SAR file transfer + the receiver's missing-frag requests,
    //    then start the next queued tunnel frame once the slot truly frees.
    sar_tx_tick();
    sar_rx_tick();
    rns_fanout_tick();
    rns_replay_tick();

    // 6b) Locator directory: expire timed-out resolutions, and re-register our own ids
    //     before their bindings lapse (keeps the distributed cache fresh).
    locres.tick(millis());
    if ((int32_t)(millis() - next_rereg_ms) >= 0) {
        for (auto& r : my_regs) if (r.used) loc_register(r.id, r.id_len);
        next_rereg_ms = millis() + LOC_REREG_MS;
    }
    // Sparse battery telemetry: first flood ~2 min after boot (fresh node reports
    // soon), then every ~6 h with jitter — 4 tiny floods/day (plan §6).
    if (next_batt_flood_ms == 0) next_batt_flood_ms = millis() + 120000;
    if (cell_changed) { cell_changed = false; cell_flood = true; next_batt_flood_ms = millis() + 3000; }
    if ((batt_last_mv || my_cell || cell_flood) && (int32_t)(millis() - next_batt_flood_ms) >= 0) {
        cell_flood = false;
        telem_flood_batt();
        next_batt_flood_ms = millis() + TELEM_BATT_PERIOD_MS + (uint32_t)random(0, 1800000);
    }

    // Dead-man: a provisional (lowered) power that was never CONFIRMed reverts —
    // a remote command must not be able to strand this node.
    if (ctrl_revert_ms && (int32_t)(millis() - ctrl_revert_ms) >= 0) {
        ctrl_revert_ms = 0;
        ctrl_apply_power(ctrl_revert_dbm, false);
        Serial.println("[ctrl] no CONFIRM — provisional power REVERTED");
    }
    ctrl_blk_sweep();        // expire TTL-bounded signed blocks (dead-man rail)
    ctrl_heartbeat_sweep();  // restore flash default power if the controller went silent (#3)

    // Fresh-registration burst (see reg_burst_left): re-flood early so a lost
    // broadcast costs seconds, not the LOC_REREG_MS refresh period.
    if (reg_burst_left && (int32_t)(millis() - reg_burst_ms) >= 0) {
        for (auto& r : my_regs) if (r.used) loc_register(r.id, r.id_len);
        reg_burst_left--;
        reg_burst_ms = millis() + 5000 + (uint32_t)random(0, 5000);
    }

    // Scheduled reboot: a remote BLE-ON or RETUNE staged its change to flash and asked for a
    // reboot; the boot path applies it cleanly. Delayed so the ack drains the TX queue first.
    if (reboot_at && (int32_t)(millis() - reboot_at) >= 0) node_reboot();
#ifdef AGN_FW_LOADER
    fw_tick();
    fwx_tick();
#endif

#ifdef AGN_SCREEN
    screen_tick();
#endif

#ifdef AGN_APP
    builtin_app::loop();
#endif

#ifdef AGN_BLE
    ble_poll();    // service the BLE UART (echo) — must stay non-blocking
#endif

    // 7) Service the runtime command console (USB serial). This is the local stand-in
    //    for the Tier-1 control plane — `block`/`unblock` here will later arrive as
    //    signed control packets from the RPi controller, driving the same Router API.
    poll_console();
}

#if defined(ESP32)
// The Arduino loopTask's DEFAULT 8 KB stack (CONFIG_ARDUINO_LOOP_STACK_SIZE) is NOT enough: v2's
// Ed25519 announce-verify is the deepest path and overflows it — the S3 hits "Stack canary
// watchpoint triggered (loopTask)" right after boot. Match the nRF path's 16 KB. The macro
// overrides the core's loopTask stack and must sit at global scope. RAM is ample (S3 has PSRAM).
SET_LOOP_TASK_STACK_SIZE(16 * 1024);
void loop() { agn_loop_once(); }
#else
// The Adafruit core hard-codes loop()'s stack at LOOP_STACK_SZ = 1024 words (4 KB,
// cores/nRF5/main.cpp) with no override. This firmware's deepest paths (radio service +
// SAR + console snprintf) ran that to within a few WORDS of the cliff: adding one 32-byte
// local to the heartbeat crashed the node at the first beat (bisected on hardware — K1
// fail vs K2 pass differed only in moving that buffer off the stack). So the real loop
// runs in our own task. v2 added Ed25519 sign (beacon TX) AND verify (announce RX) to the
// hot path; verify is the deepest path and at 2048 words (8 KB) it overflowed the stack when
// a peer's announce arrived (stk= had fallen to ~480 words from the TX path alone), hard-
// faulting the node ~20s after it first heard a peer. Bumped to 4096 words (16 KB) — RAM is
// ~26% used, so this is free — and the crypto view[] buffers are now static (off-stack).
// The heartbeat's stk= field reports this task's remaining headroom — watch it in the field.
// Idle power management (handoff plan Task 4).
//
// The main task never blocks, so it busy-spins the MCU through the scheduler at
// TASK_PRIO_LOW and the FreeRTOS idle task (where the Adafruit core parks the
// core in sd_app_evt_wait) almost never runs — the CPU burns several mA doing
// nothing between radio events. `agn_idle_wait()` lets the idle task run so the
// SoftDevice sleeps the MCU (never a raw __WFE/__WFI alongside s140).
//
// DEFAULT OFF: without -DAGN_IDLE_SLEEP the task yield()s exactly as before, so
// the shipped firmware's timing and on-air behaviour are UNCHANGED (ground rule:
// this task must not change on-air behaviour). Enable with -DAGN_IDLE_SLEEP=1
// and run the hardware soak in docs/idle-power.md (24 h multi-hop, zero
// reliability regression vs a non-sleeping control) BEFORE relying on it — that
// verification, not this glue, is the substance of the task.
//
// When enabled: an unattended node briefly blocks (one RTOS tick) instead of
// spinning, so the idle task sleeps the MCU; the radio's DIO1 IRQ and the tick
// both wake it, and polled work sees at most ~1 tick (~1 ms) of added latency —
// far inside the ARQ (5 s) and beacon (10 s) windows. A USB-attached (powered)
// node stays fully responsive and does not sleep (plan item 3). Sleep logic is
// firmware glue only; lib/mesh and `pio test -e native` are untouched.
static inline void agn_idle_wait() {
    // Runtime setting (`sleep on`, or the signed SET command); -DAGN_IDLE_SLEEP=1 forces it.
#if defined(AGN_IDLE_SLEEP) && AGN_IDLE_SLEEP
    const bool on = true;
#else
    const bool on = pwr_sleep;
#endif
    if (!on || (bool)Serial) { yield(); return; }   // a USB host has the port open -> stay hot
    pwr_slept++;
    vTaskDelay(1);                                   // ~1 tick: idle task runs -> MCU sleeps
}

static void agn_main_task(void*) {
    for (;;) { agn_loop_once(); agn_idle_wait(); }
}

void loop() {
    static bool started = false;   // vTaskDelay(portMAX_DELAY) is ~49 days, not forever:
    if (!started) {                // guard so a wrap can never spawn a second main task
        started = true;
        xTaskCreate(agn_main_task, "agn", 4096, NULL, TASK_PRIO_LOW, NULL);
    }
    vTaskDelay(portMAX_DELAY);     // park the core's thin-stacked loop task
}
#endif
