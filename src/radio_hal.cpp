#include "radio_hal.h"
#include "board_config.h"
#include <SPI.h>
#include <math.h>   // lroundf

// SX1262 max single-frame size. Stack buffer in poll() is sized to this.
static const uint16_t RADIO_MAX_FRAME = 255;

// The SX1262 sits on the default global `SPI`, whose pins are remapped to the LoRa
// pins in begin() (the MeshCore approach — reuse SPI, don't spin up a second SPIM
// instance, which hangs on nRF52).
static Module* lora_mod = nullptr;
static Module* make_lora_module() {
    return lora_mod = new Module(LORA_SPI_NSS, LORA_DIO1, LORA_NRST, LORA_BUSY);
}

// ---- Board power rails: VEXT + front-end module (Heltec V4) -----------------
// On most boards these are no-ops. The Heltec V4 gates the LoRa antenna boost on
// an active-low VEXT line, and feeds the SX1262 through an external PA/LNA (FEM)
// that must be powered and switched between full-PA (TX) and bypass/LNA (RX).
// *** The FEM control is board-revision-specific — verify on first flash (see the
// note in board_config.h). ***
#if defined(LORA_VEXT_EN)
static inline void board_vext_power_up() {
    pinMode(LORA_VEXT_EN, OUTPUT);
    digitalWrite(LORA_VEXT_EN, LORA_VEXT_ON_LEVEL);
}
#else
static inline void board_vext_power_up() {}
#endif

#if defined(LORA_FEM_EN)
static inline void fem_power_up() {
#  if defined(LORA_FEM_POWER)
    pinMode(LORA_FEM_POWER, OUTPUT);
    digitalWrite(LORA_FEM_POWER, HIGH);   // power the FEM LDO
#  endif
    pinMode(LORA_FEM_EN, OUTPUT);
    digitalWrite(LORA_FEM_EN, HIGH);      // chip-enable (CSD)
    pinMode(LORA_FEM_TX_EN, OUTPUT);
    digitalWrite(LORA_FEM_TX_EN, LOW);    // idle in RX/bypass
}
static inline void fem_set_tx(bool tx) { digitalWrite(LORA_FEM_TX_EN, tx ? HIGH : LOW); }
#else
static inline void fem_power_up() {}
static inline void fem_set_tx(bool) {}
#endif

// The compile-time network defaults (board_config.h §"Network-wide PHY").
RadioCfg radio_default_config() {
    RadioCfg c;
    c.freq_hz    = (uint32_t)lroundf(PHY_FREQ_MHZ * 1.0e6f);
    c.bw_hz      = (uint32_t)lroundf(PHY_BW_KHZ * 1000.0f);
    c.sf         = PHY_SF;
    c.cr         = PHY_CODING_RATE;
    c.power_dbm  = LORA_DEFAULT_TX_POWER_DBM;
    c.sync       = PHY_SYNC_WORD;
    c.preamble   = PHY_PREAMBLE_SYMS;
    return c;
}

int8_t radio_real_power(int8_t p) {
    if (p > LORA_MAX_TX_POWER_DBM) p = LORA_MAX_TX_POWER_DBM;
#if defined(AGN_RADIO_SX1276)
    // The antenna is on PA_BOOST, which does 2..17 and 20 dBm. Below 2 RadioLib would switch to
    // the other output, which is not connected.
    if (p < 2) p = 2;
    if (p == 18 || p == 19) p = 17;
#endif
    return p;
}

// Static members.
volatile bool RadioHal::dio1_flag_ = false;
#ifdef AGN_EVLOG
volatile bool RadioHal::skip_irq_ = false;
#endif
RadioHal*     RadioHal::instance_  = nullptr;

RadioHal::RadioHal()
    // Module(NSS, DIO1, NRST, BUSY) — the SX1262's control lines (board_config.h).
    : radio_(make_lora_module()),
      on_rx_(nullptr),
      state_(RX),
      last_rssi_(0.0f),
      last_snr_(0.0f),
      rx_count_(0),
      tx_count_(0),
      rx_err_count_(0) {}

// DIO1 ISR. Keep this to the absolute minimum — just record that the radio raised
// an interrupt. ALL SPI work (which is slow and must not run in interrupt context)
// happens later in poll(). This is what keeps the radio core non-blocking (§2.6).
void AGN_ISR_ATTR RadioHal::isr() {
#ifdef AGN_EVLOG
    if (skip_irq_) { skip_irq_ = false; return; }
#endif
    dio1_flag_ = true;
}

int16_t RadioHal::begin(RadioRxCallback on_rx, const RadioCfg& cfg) {
    instance_ = this;
    on_rx_    = on_rx;
    cfg_      = cfg;

    // Bring up board power rails before talking to the radio. No-ops on boards that
    // don't gate the radio supply / antenna boost / FEM (RAK, XIAO, T1000).
    board_vext_power_up();
    fem_power_up();
#if defined(LORA_VEXT_EN) || defined(LORA_FEM_EN) || defined(LORA_POWER_EN)
#  if defined(LORA_POWER_EN)
    // Some modules (Pro Micro) gate the radio's supply on a GPIO — drive it high.
    pinMode(LORA_POWER_EN, OUTPUT);
    digitalWrite(LORA_POWER_EN, HIGH);
#  endif
    delay(10);   // let the rail(s) settle before the first SPI command
#endif

    // Remap the default SPI bus to the radio's LoRa pins, then start it. On nRF52
    // this is the MeshCore approach (SPI.setPins + SPI.begin) — reuse the global SPI
    // rather than spin up a second SPIM instance (which wedges begin()). ESP32's
    // SPIClass has no setPins(), so pass the pins straight to begin().
#if defined(ESP32)
    SPI.begin(LORA_SPI_SCK, LORA_SPI_MISO, LORA_SPI_MOSI, LORA_SPI_NSS);
#else
    SPI.setPins(LORA_SPI_MISO, LORA_SPI_SCK, LORA_SPI_MOSI);
    SPI.begin();
#endif

    int16_t st = configure();
    if (st == RADIOLIB_ERR_NONE) arm_rx();
    return st;
}

// Everything the chip forgets when it resets. Called at boot and again if it stops answering.
int16_t RadioHal::configure() {
    const int8_t power = cfg_.power_dbm = radio_real_power(cfg_.power_dbm);

    const float freq_mhz = carrier_mhz(cfg_.freq_hz);
    const float bw_khz   = (float)cfg_.bw_hz / 1000.0f;

    // Apply the full network-wide PHY in one shot. All nodes share
    // these exact values or they can't hear each other.
#if defined(AGN_RADIO_SX1276)
    tcxo_ = false;
    int16_t st = radio_.begin(freq_mhz, bw_khz, cfg_.sf, cfg_.cr, cfg_.sync, power, cfg_.preamble, 0 /* auto gain */);
    if (st == RADIOLIB_ERR_NONE) st = radio_.setCurrentLimit(140);   // begin() leaves 60 mA, too little above ~13 dBm
#else
    tcxo_ = LORA_TCXO_VOLTAGE > 0.0f;   // a board set to 0 V runs on a crystal (WHY2025 badge)
    int16_t st = radio_.begin(
        freq_mhz,              // carrier (default 904.375 MHz)
        bw_khz,                // bandwidth (default 250 kHz)
        cfg_.sf,               // spreading factor (default SF11)
        cfg_.cr,               // coding rate (default 4/5)
        cfg_.sync,             // sync word (default 0x4D)
        power,                 // dBm
        cfg_.preamble,         // preamble symbols (default 16)
        LORA_TCXO_VOLTAGE);    // board TCXO voltage on DIO3

    // Some modules drive the XOSC from a crystal, not a TCXO; if the configured
    // TCXO voltage makes the SPI command fail, retry in crystal mode (tcxo = 0).
    // (MeshCore does exactly this fallback.)
    if (st == RADIOLIB_ERR_SPI_CMD_FAILED || st == RADIOLIB_ERR_SPI_CMD_INVALID) {
        tcxo_ = false;
        st = radio_.begin(freq_mhz, bw_khz, cfg_.sf, cfg_.cr,
                          cfg_.sync, power, cfg_.preamble, 0.0f);
    }
#endif
    if (st != RADIOLIB_ERR_NONE) return st;

    // CRC on, explicit header (RadioLib default) — matches the LongFast preset (§3).
    st = radio_.setCRC(true);
    if (st != RADIOLIB_ERR_NONE) return st;

#if defined(AGN_RADIO_LR1110)
    // LR1110 (T1000-E): the RX/TX path is switched internally by the radio. Tell
    // RadioLib that no external GPIOs drive the switch (matches Meshtastic's
    // tracker-t1000-e config), then enable the boosted-RX LNA gain. Both are
    // non-fatal — a setup hiccup must not block the radio coming up.
    static const uint32_t rfsw_pins[] = {
        RADIOLIB_NC, RADIOLIB_NC, RADIOLIB_NC, RADIOLIB_NC, RADIOLIB_NC };
    static const Module::RfSwitchMode_t rfsw_table[] = {
        { LR11x0::MODE_STBY,  {} }, { LR11x0::MODE_RX,    {} },
        { LR11x0::MODE_TX,    {} }, { LR11x0::MODE_TX_HP, {} },
        { LR11x0::MODE_TX_HF, {} }, { LR11x0::MODE_GNSS,  {} },
        { LR11x0::MODE_WIFI,  {} }, END_OF_MODE_TABLE };
    radio_.setRfSwitchTable(rfsw_pins, rfsw_table);
    (void)radio_.setRxBoostedGainMode(true);
#elif defined(LORA_TXEN)
    // A TX-enable line drives the antenna switch, not DIO2 (WHY2025 badge, as MeshCore has it).
    radio_.setRfSwitchPins(RADIOLIB_NC, LORA_TXEN);
#elif !defined(AGN_RADIO_SX1276)      // the SX1276 board switches its antenna by itself
    // SX1262 boards route the antenna switch through DIO2.
    st = radio_.setDio2AsRfSwitch(true);
    if (st != RADIOLIB_ERR_NONE) return st;
#endif

#if defined(LORA_RXEN)
    // Boards with an external RXEN line (XIAO Wio-SX1262, Pro Micro) have RadioLib
    // drive it for the RX path; TX side is handled by DIO2 above. (Returns void.)
    // NOTE: verify on first flash — if the board reaches "radio up" but never hears
    // traffic, this RF-switch wiring is the first thing to revisit.
    radio_.setRfSwitchPins(LORA_RXEN, RADIOLIB_NC);
#endif
#if defined(LORA_SX1262_RX_PATCH)
    // MeshCore sets bit 0 of register 0x8B5 on the RAK3401 for better reception with its
    // amplifier. Undocumented, so a failure here is not fatal.
    { uint8_t r = 0;
      if (radio_.readRegister(0x8B5, &r, 1) == RADIOLIB_ERR_NONE) { r |= 0x01; radio_.writeRegister(0x8B5, &r, 1); } }
#endif

    // Wire the radio's IRQ line -> our ISR, then arm continuous receive. (SX126x
    // raises it on DIO1; the LR1110 names the same hook setIrqAction.)
#if defined(AGN_RADIO_LR1110)
    radio_.setIrqAction(RadioHal::isr);
#elif defined(AGN_RADIO_SX1276)
    radio_.setDio0Action(RadioHal::isr, RISING);
#else
    radio_.setDio1Action(RadioHal::isr);
#endif
    return RADIOLIB_ERR_NONE;
}

// The radio stopped answering. A frame that was on the air is lost (its sender's retries cover
// it); one still waiting for a clear channel stays parked and goes out afterwards.
void RadioHal::recover() {
    uint32_t now = millis();
    if (recover_failed_ && (int32_t)(now - recover_next_ms_) < 0) return;
    recover_count_++;
#if defined(LORA_POWER_EN)
    // The supply is ours to switch: start from a chip that has really been off.
    digitalWrite(LORA_POWER_EN, LOW);  delay(20);
    digitalWrite(LORA_POWER_EN, HIGH); delay(10);
#endif
    refused_   = false;
    dio1_flag_ = false;
    if (configure() == RADIOLIB_ERR_NONE) arm_rx(); else refused_ = true;
    if (refused_) { if (recover_failed_ < 255) recover_failed_++; recover_next_ms_ = millis() + 5000; }
    else          { recover_failed_ = 0; next_cad_ms_ = millis() + (uint32_t)random(0, 50); }
}

// Re-apply PHY parameters to a running radio. Each setter is checked; on the first
// failure we bail WITHOUT updating cfg_ (so config() still reflects what's actually
// on the air) and the caller can report the error. On success the new values stick
// and we drop back into RX. NOTE: changing freq/SF/BW takes the node off-air from
// any peer still on the old PHY — a network-wide change must be coordinated (a
// "retune"; see docs/remote-config.md).
int16_t RadioHal::apply_config(const RadioCfg& c) {
    const int8_t power = radio_real_power(c.power_dbm);

    int16_t st;
    if ((st = radio_.setFrequency(carrier_mhz(c.freq_hz)))      != RADIOLIB_ERR_NONE) return st;
    if ((st = radio_.setBandwidth((float)c.bw_hz / 1000.0f))       != RADIOLIB_ERR_NONE) return st;
    if ((st = radio_.setSpreadingFactor(c.sf))                     != RADIOLIB_ERR_NONE) return st;
    if ((st = radio_.setCodingRate(c.cr))                          != RADIOLIB_ERR_NONE) return st;
    if ((st = radio_.setSyncWord(c.sync))                          != RADIOLIB_ERR_NONE) return st;
    if ((st = radio_.setOutputPower(power))                        != RADIOLIB_ERR_NONE) return st;
    if ((st = radio_.setPreambleLength(c.preamble))               != RADIOLIB_ERR_NONE) return st;

    cfg_ = c; cfg_.power_dbm = power;
    arm_rx();   // re-enter RX with the new PHY in force
    return RADIOLIB_ERR_NONE;
}

void RadioHal::arm_rx() {
    state_ = RX;
    fem_set_tx(false);   // FEM to RX/bypass (no-op without a FEM)
    rx_defer_ = false;
#if defined(AGN_RADIO_LR1110) || defined(AGN_RADIO_SX1276)
    if (radio_.startReceive() != RADIOLIB_ERR_NONE) refused_ = true;
#else
    // Also latch "preamble detected" in the IRQ status (not on DIO1) so start_cad()
    // can tell that a frame is arriving.
    if (radio_.startReceive(RADIOLIB_SX126X_RX_TIMEOUT_INF,
                            RADIOLIB_IRQ_RX_DEFAULT_FLAGS | (1UL << RADIOLIB_IRQ_PREAMBLE_DETECTED),
                            RADIOLIB_IRQ_RX_DEFAULT_MASK, 0) != RADIOLIB_ERR_NONE) refused_ = true;
#endif
}

bool RadioHal::send(const uint8_t* buf, uint16_t len) {
    if (state_ != RX || pend_len_ > 0) return false;  // a send is pending or in flight
    if (len == 0 || len > RADIO_MAX_FRAME) return false;
    // A DIO1 event is pending but unserviced (an RX completed since the last poll).
    // Starting a scan/transmit NOW would desync the state machine: the next poll()
    // would consume that stale flag as if it were OUR event — read a garbage CAD
    // verdict, or "finish" a transmission still in the air and truncate it mid-frame.
    // Observed under image load as the radio going deaf+mute for ~60-90 s. Let
    // poll() service the event first; the caller retries next loop.
    if (dio1_flag_) return false;

    // Park the frame; CSMA airs it. With CAD off this degenerates to the
    // pre-0.5 immediate transmit.
    memcpy(pend_buf_, buf, len);
    pend_len_  = len;
    cad_tries_ = 0;
    if (cad_enabled_) start_cad();
    else              start_pending_tx();
    return true;
}

// True while a frame is arriving (header decoded, or preamble just detected). A scan or a
// transmit now would take the radio out of receive and destroy that frame: it was the
// cause of about one unicast in nine being lost on its first try. The answer is bounded —
// a full frame's airtime after a header, preamble + header after a bare preamble detect
// (which can be a false alarm) — after which it reports false so nothing waits forever.
bool RadioHal::receiving() {
#if defined(AGN_RADIO_LR1110)
    return false;
#else
    if (state_ != RX) return false;
#  if defined(AGN_RADIO_SX1276)
    // Live modem status instead of interrupt flags: bit 3 header valid, bit 1 synchronised.
    const uint8_t f = lora_mod->SPIreadRegister(RADIOLIB_SX127X_REG_MODEM_STAT);
    bool hdr = (f & 0x08) != 0;
    bool pre = (f & 0x02) != 0;
#  else
    uint32_t f = radio_.getIrqFlags();
    bool hdr = (f & (1UL << RADIOLIB_IRQ_HEADER_VALID)) != 0;
    bool pre = (f & (1UL << RADIOLIB_IRQ_PREAMBLE_DETECTED)) != 0;
#  endif
    if (!hdr && !pre) { rx_defer_ = false; return false; }
    uint32_t now = millis();
    if (!rx_defer_) { rx_defer_ = true; rx_defer_t0_ = now; }
    float tsym = (float)(1UL << cfg_.sf) * 1000.0f / (float)cfg_.bw_hz;      // ms
    uint32_t pre_ms = (uint32_t)(((float)cfg_.preamble + 16.0f) * tsym) + 1;
    // Longest payload: 255 bytes -> ceil(bits / (4*SF)) blocks of CR symbols, plus 8.
    uint32_t pay_sym = (uint32_t)((8 * 255 + 44) / (4 * (int)cfg_.sf) + 1) * cfg_.cr + 8;
    uint32_t limit   = hdr ? pre_ms + (uint32_t)((float)pay_sym * tsym) + 50 : pre_ms;
    if ((uint32_t)(now - rx_defer_t0_) < limit) {
        if (hdr) cad_in_frame_++; else cad_in_pre_++;
        return true;
    }
    cad_defer_forced_++;
    return false;
#endif
}

// Listen-before-talk: ask the SX1262 to scan for LoRa activity. DIO1 fires on
// CAD_DONE and poll() reads the verdict. If the scan can't even start, fall
// through to transmitting — a send must never be lost to a scan hiccup.
void RadioHal::start_cad() {
    // Never scan over an arriving frame: stay in receive and look again shortly.
    if (receiving()) {
        next_cad_ms_ = millis() + 10 + (uint32_t)random(0, 20);
        state_ = RX;                     // still listening; poll() calls back here
        return;
    }
    cad_count_++;
    state_ = CAD;
    op_start_ms_ = millis(); op_limit_ms_ = mesh::radio_cad_limit_ms(cfg_.sf, cfg_.bw_hz);
    if (radio_.startChannelScan() != RADIOLIB_ERR_NONE) start_pending_tx();
}

void RadioHal::start_pending_tx() {
    // FEM to full-PA before keying up (no-op without a FEM). arm_rx() returns it to
    // RX once the transmission completes (or on the failure path below).
    fem_set_tx(true);
    // startTransmit copies the frame into the radio FIFO synchronously, so the
    // pending slot frees as soon as the call returns.
    int16_t st = radio_.startTransmit(pend_buf_, pend_len_);
    op_limit_ms_ = mesh::radio_tx_limit_ms((uint32_t)(radio_.getTimeOnAir(pend_len_) / 1000u));
    pend_len_ = 0;
    if (st != RADIOLIB_ERR_NONE) {
        // Mirror the old send() failure path: recover into RX and drop the frame
        // (per-hop ARQ re-sends data; beacons have the next period).
        arm_rx();
        refused_ = true;
        return;
    }
    state_ = TX;
    op_start_ms_ = tx_start_ms_ = millis(); tx_starts_++;
}

bool RadioHal::poll() {
    // An interrupt that is already flagged is handled below, however late we got here.
    if (refused_ || !dio1_flag_) {
        switch (mesh::radio_watch(state_ != RX, op_start_ms_, op_limit_ms_, millis(),
                                  digitalRead(LORA_DIO1) == HIGH, refused_)) {
            case mesh::RadioWatch::SERVICE: late_irq_++; dio1_flag_ = true; break;
            case mesh::RadioWatch::RECOVER: recover(); return true;
            case mesh::RadioWatch::WAIT:    break;
        }
    }

    // Backoff expired while the channel was busy? Re-scan for the parked frame —
    // but never while a DIO1 event is pending (same stale-flag race as send()).
    if (state_ == RX && pend_len_ > 0 && !dio1_flag_ &&
        (int32_t)(millis() - next_cad_ms_) >= 0)
        start_cad();

    if (!tcxo_ && state_ == RX && pend_len_ == 0 && !dio1_flag_ && millis() - good_rx_ms_ > 600000) {
        good_rx_ms_ = millis();
        if (trim_.silent()) { if (radio_.setFrequency(carrier_mhz(cfg_.freq_hz)) != RADIOLIB_ERR_NONE) refused_ = true; arm_rx(); }
    }

    if (!dio1_flag_) return false;
    dio1_flag_ = false;

    if (state_ == TX) {
        // Transmission finished — release the radio and go back to listening.
        radio_.finishTransmit();
        tx_count_++;
        arm_rx();
        return true;
    }

    if (state_ == CAD) {
        // Scan verdict for the parked frame.
        int16_t res = radio_.getChannelScanResult();
        if (res == RADIOLIB_PREAMBLE_DETECTED) res = RADIOLIB_LORA_DETECTED;   // the SX1276's word for it
        if (res == RADIOLIB_LORA_DETECTED && cad_tries_ + 1 < CAD_MAX_TRIES) {
            // Channel busy: hold off and listen. Randomized exponential backoff
            // (~20-100 ms doubling per round) so two waiting senders don't fire
            // in lock-step when the channel frees — the failure the fixed NACK
            // timer had before 0.4.7.
            cad_busy_count_++;
            cad_tries_++;
            next_cad_ms_ = millis() + ((20 + (uint32_t)random(0, 80)) << (cad_tries_ - 1));
            arm_rx();   // hear the traffic we detected while we wait
        } else {
            // Channel free — or busy too many rounds (send anyway rather than
            // starve; the collision risk is now the lesser evil).
            if (res == RADIOLIB_LORA_DETECTED) { cad_busy_count_++; cad_forced_count_++; }
            start_pending_tx();
        }
        return true;
    }

    // RX-done: pull the frame out, capture link metrics, hand it up, re-arm.
    uint16_t len = radio_.getPacketLength();
    uint8_t  buf[RADIO_MAX_FRAME];
    if (len > RADIO_MAX_FRAME) len = RADIO_MAX_FRAME;

    int16_t st = radio_.readData(buf, len);
    if (st == RADIOLIB_ERR_NONE) {
        last_rssi_ = radio_.getRSSI();
        last_snr_  = radio_.getSNR();
        ferr_last_ = (int32_t)radio_.getFrequencyError();
        if (!ferr_seen_ || ferr_last_ < ferr_min_) ferr_min_ = ferr_last_;
        if (!ferr_seen_ || ferr_last_ > ferr_max_) ferr_max_ = ferr_last_;
        ferr_seen_ = true;
        // arm_rx() below puts the radio back into receive on the corrected carrier.
        // Both chip families report how far this radio is above the sender, hence the minus.
        good_rx_ms_ = millis();
        if (!tcxo_ && trim_.heard(-ferr_last_) &&
            radio_.setFrequency(carrier_mhz(cfg_.freq_hz)) != RADIOLIB_ERR_NONE) refused_ = true;
        rx_count_++;
        if (on_rx_) on_rx_(buf, len, last_rssi_, last_snr_);
    } else {
        // CRC failure / header error / etc. Count it and keep listening — a bad
        // frame is normal on a lossy link and must never wedge the receiver.
        rx_err_count_++;
        if (st == RADIOLIB_ERR_CRC_MISMATCH) rx_crc_err_++;
        else if (st == RADIOLIB_ERR_LORA_HEADER_DAMAGED) rx_hdr_err_++;
    }

    arm_rx();
    return true;
}
