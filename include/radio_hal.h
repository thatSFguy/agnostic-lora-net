// radio_hal.h — interrupt-driven, never-blocking SX1262 transport.
//
// Design principle: the radio core NEVER blocks. At SF11/BW250 a
// single TX/RX is hundreds of ms to >1 s; busy-waiting that long starves the BLE
// stack and drops the phone link (observed in a prior LoRaMesher attempt). So:
//
//   * all radio ops use RadioLib's async API (startTransmit / startReceive),
//   * the SX1262 DIO1 line fires an ISR that only sets a volatile flag,
//   * poll() — called from loop() — does the actual SPI work outside interrupt
//     context and re-arms RX, never spinning on airtime.
//
// This HAL owns exactly one responsibility: get bytes on and off the air and
// report RSSI/SNR. It knows nothing about packet structure or routing — those sit
// above it (and, in the real firmware, replace MeshCore's routing seam while this
// async radio model is borrowed from working firmware, §9).
#pragma once

#include <Arduino.h>
#include <RadioLib.h>
#include "packet.h"
#include "radio_watch.h"
#include "freq_trim.h"
#include "board_config.h"

// The radio chip is selected per-board in board_config.h. RadioLib's LR1110 and
// SX1262 expose the same LoRa begin()/config/CAD surface, so the HAL targets one
// `AgnRadio` type and branches only for chip-specific RF-switch setup (radio_hal.cpp).
#if defined(AGN_RADIO_LR1110)
typedef LR1110 AgnRadio;
#elif defined(AGN_RADIO_SX1276)
typedef SX1276 AgnRadio;   // T-LoRa V2.1-1.6
#else
#  if defined(LORA_SX1262_RX_PATCH)
// The register access RadioLib keeps protected, for the RAK3401's reception patch.
class AgnSX1262 : public SX1262 {
public:
    using SX1262::SX1262;
    using SX126x::readRegister;
    using SX126x::writeRegister;
};
typedef AgnSX1262 AgnRadio;
#  else
typedef SX1262 AgnRadio;   // default: RAK4631 / XIAO / Pro Micro / Heltec V4
#  endif
#endif

// ISR placement attribute: ESP32/ESP8266 want the handler in IRAM; nRF52 et al.
// have no such requirement, so this collapses to nothing there.
#if defined(ESP32) || defined(ESP8266)
#  define AGN_ISR_ATTR IRAM_ATTR
#else
#  define AGN_ISR_ATTR
#endif

// Callback invoked from poll() (NOT from interrupt context) when a frame arrives.
// `buf`/`len` are valid only for the duration of the call. rssi in dBm, snr in dB.
typedef void (*RadioRxCallback)(const uint8_t* buf, uint16_t len, float rssi, float snr);

// Runtime-configurable PHY parameters. Defaults come from board_config.h's PHY_*
// (see radio_default_config()); the management console (`rf …`) and web/manage.html
// can change them live and persist them in flash. ALL nodes MUST share these values
// or they can't hear each other, so a network-wide change is a coordinated "retune"
// (see docs/remote-config.md). Stored as integers so it round-trips through the
// console/flash with no float-formatting drift.
struct RadioCfg {
    uint32_t freq_hz;      // carrier, e.g. 904375000
    uint32_t bw_hz;        // bandwidth in Hz (250000 = 250 kHz; exact for 31250/41670/…)
    uint8_t  sf;           // spreading factor 5..12
    uint8_t  cr;           // coding-rate denominator 5..8  (= 4/5 .. 4/8)
    int8_t   power_dbm;    // TX power, -9..+22 dBm (clamped to LORA_MAX_TX_POWER_DBM)
    uint8_t  sync;         // sync word
    uint16_t preamble;     // preamble length in symbols
};

// The compile-time network defaults (board_config.h PHY_*). Used when no config has
// been persisted yet, and as the target of a `rf default` reset.
RadioCfg radio_default_config();

// The nearest power this board's radio can really send at. Applied to every configuration, so
// config(), telemetry and the controller see the real value.
int8_t radio_real_power(int8_t dbm);

class RadioHal {
public:
    RadioHal();

    // One-time init: SPI module, the given PHY params, DIO1 ISR, then arm RX.
    // Returns RADIOLIB_ERR_NONE (0) on success, else a RadioLib error code.
    int16_t begin(RadioRxCallback on_rx, const RadioCfg& cfg);

    // Re-apply PHY parameters to an already-running radio — the runtime `rf` console
    // and (future) authenticated remote-config control plane use this. Returns a
    // RadioLib status; on success the radio is reconfigured and back in RX, and
    // config() reflects the new values.
    int16_t apply_config(const RadioCfg& cfg);

    // The PHY parameters currently in force.
    const RadioCfg& config() const { return cfg_; }

    // Call every loop() iteration. Services a completed TX or RX (set by the ISR)
    // and keeps the radio armed for RX. Cheap and non-blocking when nothing is
    // pending. Returns true if it serviced an event this call.
    bool poll();

    // Queue a frame for transmission. Non-blocking: the frame is copied into a
    // pending slot and aired via CSMA — a hardware CAD scan (channel activity
    // detection: the SX1262 listens ~1 ms for LoRa chirps) runs first; if the
    // channel is busy the HAL re-scans after a randomized exponential backoff,
    // and after CAD_MAX_TRIES busy verdicts it transmits anyway so a hogged
    // channel can't starve us. Returns false if a send is already pending/in
    // flight (caller retries later — busy() covers the whole CSMA window) or
    // the frame doesn't fit. With CAD disabled this transmits immediately
    // (pre-0.5 behavior).
    bool send(const uint8_t* buf, uint16_t len);

    // True while a send is pending or in flight (radio can't accept another send()).
    bool busy() const { return state_ != RX || pend_len_ > 0; }

    // True while a frame is arriving. The transmit queue checks this before handing over
    // a frame, so it can still put a link ACK first once the arriving frame is in.
    bool receiving();

    // Runtime CSMA switch + visibility (console `cad on|off`, `info`).
    void set_cad(bool on)          { cad_enabled_ = on; }
    bool cad_enabled() const       { return cad_enabled_; }
    uint32_t cad_busy_count() const   { return cad_busy_count_; }    // scans that found the channel busy
    uint32_t cad_forced_count() const { return cad_forced_count_; }  // sends forced after CAD_MAX_TRIES
    // Put the radio chip to sleep (microamps). Nothing wakes it but a reboot: used only
    // by the low-battery cut-off.
    void sleep() { radio_.sleep(); }
    // Times the radio stopped answering and was set up again, finished work whose interrupt
    // was missed, and how many set-ups in a row have failed (0 = the radio works).
    uint32_t recover_count() const  { return recover_count_; }
    uint32_t late_irq_count() const { return late_irq_; }
    uint8_t  recover_failed() const { return recover_failed_; }
#ifdef AGN_EVLOG
    // Bench: provoke the faults. Lose the next interrupt; or reset the chip behind our back.
    void test_lose_irq()   { skip_irq_ = true; }
    void test_reset_chip() { radio_.reset(); }
#endif
    uint32_t tx_start_ms() const { return tx_start_ms_; }            // when the last frame went on air
    uint32_t tx_starts() const { return tx_starts_; }

    // Metrics of the most recently received frame.
    float last_rssi() const { return last_rssi_; }
    float last_snr()  const { return last_snr_; }

    // Diagnostics.
    uint32_t rx_count()      const { return rx_count_; }
    uint32_t tx_count()      const { return tx_count_; }
    uint32_t rx_err_count()  const { return rx_err_count_; }

    // Loss diagnostics (`info`). rx errors split by cause; the carrier offset the radio
    // measured on the last good frame and its range since boot; whether the module came
    // up on its TCXO or fell back to crystal mode; and how often a channel scan was put
    // off because a frame was arriving (header decoded / preamble detected), and how
    // often that wait ran out and the scan went ahead anyway.
    uint32_t rx_crc_err_count() const { return rx_crc_err_; }
    uint32_t rx_hdr_err_count() const { return rx_hdr_err_; }
    int32_t  last_ferr_hz() const { return ferr_last_; }
    int32_t  min_ferr_hz()  const { return ferr_min_; }
    int32_t  max_ferr_hz()  const { return ferr_max_; }
    bool     tcxo() const         { return tcxo_; }
    // Carrier correction of a radio on a plain crystal (freq_trim.h); 0 with a TCXO. The node
    // remembers it: set it before begin().
    int32_t  trim_hz() const      { return trim_.hz(); }
    int32_t  trim_known_hz() const { return trim_.known(); }
    void     set_trim_hz(int32_t hz) { trim_.set(hz); }
    uint32_t cad_count() const        { return cad_count_; }
    uint32_t cad_in_frame_count() const { return cad_in_frame_; }
    uint32_t cad_in_pre_count() const   { return cad_in_pre_; }
    uint32_t cad_defer_forced_count() const { return cad_defer_forced_; }

private:
    enum State : uint8_t { RX, TX, CAD };

    static const uint8_t CAD_MAX_TRIES = 4;   // busy verdicts before sending anyway

    int16_t configure();             // bring the chip up from scratch with cfg_
    void recover();                  // the chip stopped answering: configure() again
    void arm_rx();                   // (re)enter continuous receive
    void start_cad();                // kick a channel scan for the pending frame
    void start_pending_tx();         // air the pending frame now
    static void AGN_ISR_ATTR isr();  // DIO1 handler — sets the flag only

    AgnRadio        radio_;
    RadioRxCallback on_rx_;
    RadioCfg        cfg_;             // PHY parameters currently applied
    volatile State  state_;

    // CSMA pending slot: send() parks the frame here; CAD/backoff air it.
    uint8_t  pend_buf_[255];
    uint16_t pend_len_      = 0;
    uint8_t  cad_tries_     = 0;
    uint32_t next_cad_ms_   = 0;     // backoff deadline for the next scan
    bool     cad_enabled_   = true;
    uint32_t cad_busy_count_   = 0;
    uint32_t cad_forced_count_ = 0;

    float    last_rssi_;
    float    last_snr_;
    uint32_t rx_count_;
    uint32_t tx_count_;
    uint32_t rx_err_count_;
    uint32_t rx_crc_err_ = 0, rx_hdr_err_ = 0;
    int32_t  ferr_last_ = 0, ferr_min_ = 0, ferr_max_ = 0;
    bool     ferr_seen_ = false;
    bool     tcxo_ = true;
    mesh::FreqTrim trim_;
    uint32_t good_rx_ms_ = 0;        // last good frame, or last change of the correction for want of one
    float    carrier_mhz(uint32_t hz) const { return (float)((double)((int64_t)hz + trim_.hz()) / 1.0e6); }
    uint32_t cad_count_ = 0, cad_in_frame_ = 0, cad_in_pre_ = 0, cad_defer_forced_ = 0;
    uint32_t tx_start_ms_ = 0, tx_starts_ = 0;
    uint32_t op_start_ms_ = 0, op_limit_ms_ = 0;   // the running transmission or scan (radio_watch.h)
    bool     refused_ = false;                     // the chip rejected a command it must accept
    uint32_t recover_count_ = 0, late_irq_ = 0, recover_next_ms_ = 0;
    uint8_t  recover_failed_ = 0;
#ifdef AGN_EVLOG
    static volatile bool skip_irq_;
#endif
    bool     rx_defer_ = false;      // holding a scan because a frame is arriving
    uint32_t rx_defer_t0_ = 0;

    // Set by the ISR, cleared in poll(). volatile: written in interrupt context.
    static volatile bool dio1_flag_;
    static RadioHal*     instance_;  // ISR trampoline target (single radio per node)
};
