// ble_compat.h: the Bluetooth UART (Nordic UART Service), abstracted across MCU families.
//
// main.cpp is written against the Adafruit Bluefruit API. The ESP32-S3 has no such API, so
// this header provides the part of it that main.cpp uses, on top of NimBLE-Arduino, the way
// fs_compat.h does for the file system. The security is the same on both: a static 6-digit
// PIN, bonding, and every characteristic (the notify switch included) refuses a peer that has
// not paired with the PIN.
//
// NimBLE calls back from its own task: the callbacks only latch state and fill the receive
// FIFO, and main.cpp reads both from its loop.
#pragma once

#if !defined(ESP32)

#include <bluefruit.h>     // nRF52 SoftDevice

#else

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <freertos/stream_buffer.h>
extern "C" void ble_gatts_set_clt_cfg_perm_flags(uint8_t flags);   // who may switch notify on

enum { BANDWIDTH_MAX, SECMODE_ENC_WITH_MITM };
#ifndef BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE
#  define BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE 0x06
#endif

struct ble_gap_conn_params_t { uint16_t min_conn_interval, max_conn_interval, slave_latency, conn_sup_timeout; };

namespace ble_compat {

constexpr const char* NUS_SERVICE = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E";
constexpr const char* NUS_RX      = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E";   // central writes
constexpr const char* NUS_TX      = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E";   // node notifies
constexpr uint16_t    NO_CONN     = BLE_HS_CONN_HANDLE_NONE;

struct State {
    volatile uint16_t conn = BLE_HS_CONN_HANDLE_NONE;
    volatile bool secured = false;             // encrypted, by a peer that knew the PIN
    volatile bool subscribed = false;
    volatile bool adv_wanted = false;          // advertise whenever nobody is connected
    uint32_t pin = 0;
    void (*on_connect)(uint16_t) = nullptr;
    void (*on_disconnect)(uint16_t, uint8_t) = nullptr;
    void (*on_pair)(uint16_t, uint8_t) = nullptr;
    void (*on_secured)(uint16_t) = nullptr;
    void (*on_overflow)(uint16_t, uint16_t) = nullptr;
    StreamBufferHandle_t rx = nullptr;         // one writer (NimBLE task), one reader (loop)
    NimBLECharacteristic* tx = nullptr;
};
static State st;                               // included by main.cpp only

struct ServerCb : NimBLEServerCallbacks {
    void onConnect(NimBLEServer*, NimBLEConnInfo& c) override {
        // Nothing is reset here: a paired peer that encrypts at once is reported as encrypted and
        // subscribed BEFORE it is reported as connected. onDisconnect() clears the state.
        st.conn = c.getConnHandle();
        if (st.on_connect) st.on_connect(st.conn);
    }
    void onDisconnect(NimBLEServer*, NimBLEConnInfo& c, int reason) override {
        st.conn = NO_CONN; st.secured = st.subscribed = false;
        if (st.on_disconnect) st.on_disconnect(c.getConnHandle(), (uint8_t)reason);   // low byte = HCI error
        if (st.adv_wanted) NimBLEDevice::getAdvertising()->start();
    }
    uint32_t onPassKeyDisplay() override { return st.pin; }    // asked when the PIN is NimBLE's default
    void onAuthenticationComplete(NimBLEConnInfo& c) override {
        const bool ok = c.isEncrypted() && c.isAuthenticated();
        st.secured = ok;
        if (st.on_pair) st.on_pair(c.getConnHandle(), ok ? 0 : 1);
        if (ok && st.on_secured) st.on_secured(c.getConnHandle());
        // Paired without the PIN: it can reach nothing, but its bond would take a slot from a
        // phone that did enter the PIN.
        if (!ok) { NimBLEDevice::deleteBond(c.getIdAddress()); NimBLEDevice::getServer()->disconnect(c.getConnHandle()); }
    }
};
struct RxCb : NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* ch, NimBLEConnInfo& c) override {
        const NimBLEAttValue v = ch->getValue();
        const size_t k = st.rx ? xStreamBufferSend(st.rx, v.data(), v.size(), 0) : 0;
        if (k < v.size() && st.on_overflow) st.on_overflow(c.getConnHandle(), (uint16_t)(v.size() - k));
    }
};
struct TxCb : NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo&, uint16_t v) override { st.subscribed = (v & 1) != 0; }
};

}  // namespace ble_compat

class BLEConnection {
public:
    uint16_t handle() const { return ble_compat::st.conn; }
    uint16_t getMtu() const { uint16_t m = ble_att_mtu(handle()); return m ? m : 23; }
    uint16_t getConnectionInterval() const {                                   // 1.25 ms units
        ble_gap_conn_desc d; return ble_gap_conn_find(handle(), &d) == 0 ? d.conn_itvl : 0;
    }
};

inline void sd_ble_gap_conn_param_update(uint16_t conn, const ble_gap_conn_params_t* p) {
    if (NimBLEServer* s = NimBLEDevice::getServer())
        s->updateConnParams(conn, p->min_conn_interval, p->max_conn_interval, p->slave_latency, p->conn_sup_timeout);
}

// The UART itself.
class BLEUart : public Stream {
public:
    explicit BLEUart(uint16_t fifo) : fifo_(fifo) {}
    void setPermission(int, int) {}                                            // always PIN-paired, see begin()
    void setRxOverflowCallback(void (*cb)(uint16_t, uint16_t)) { ble_compat::st.on_overflow = cb; }
    void begin() {
        using namespace ble_compat;
        static RxCb rx_cb; static TxCb tx_cb;
        st.rx = xStreamBufferCreate(fifo_, 1);
        ble_gatts_set_clt_cfg_perm_flags(BLE_ATT_F_READ | BLE_ATT_F_WRITE | BLE_ATT_F_WRITE_ENC | BLE_ATT_F_WRITE_AUTHEN);
        NimBLEService* s = NimBLEDevice::getServer()->createService(NUS_SERVICE);
        st.tx = s->createCharacteristic(NUS_TX, NIMBLE_PROPERTY::NOTIFY | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::READ_AUTHEN);
        st.tx->setCallbacks(&tx_cb);
        s->createCharacteristic(NUS_RX, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::WRITE_ENC
                                        | NIMBLE_PROPERTY::WRITE_AUTHEN)->setCallbacks(&rx_cb);
        NimBLEDevice::getServer()->start();
    }
    bool notifyEnabled() const { const auto& s = ble_compat::st; return s.conn != ble_compat::NO_CONN && s.subscribed && s.secured; }

    int available() override { return ble_compat::st.rx ? (int)xStreamBufferBytesAvailable(ble_compat::st.rx) + (peeked_ >= 0) : 0; }
    int read() override {
        if (peeked_ >= 0) { int c = peeked_; peeked_ = -1; return c; }
        uint8_t c; return ble_compat::st.rx && xStreamBufferReceive(ble_compat::st.rx, &c, 1, 0) == 1 ? c : -1;
    }
    int  peek() override { if (peeked_ < 0) peeked_ = read(); return peeked_; }
    void flush() override {}
    size_t write(uint8_t c) override { return write(&c, 1); }
    // One notification per MTU-3 bytes, each all or nothing. With the stack out of buffers it
    // waits up to 100 ms, as Bluefruit does, and returns what went out.
    size_t write(const uint8_t* d, size_t n) override {
        size_t off = 0; const uint32_t t0 = millis();
        while (off < n && notifyEnabled()) {
            const size_t room = BLEConnection().getMtu() - 3u, k = n - off < room ? n - off : room;
            if (ble_compat::st.tx->notify(d + off, k, ble_compat::st.conn)) off += k;
            else if (millis() - t0 > 100) break;
            else delay(2);
        }
        return off;
    }
    using Print::write;
private:
    uint16_t fifo_;
    int      peeked_ = -1;
};

class BluefruitCompat {
public:
    struct Adv {
        void addFlags(uint8_t) {}  void addTxPower() {}  void addService(BLEUart&) {}   // all in start()
        void restartOnDisconnect(bool on) { restart_ = on; if (!on) ble_compat::st.adv_wanted = false; }
        void setInterval(uint16_t fast, uint16_t slow) { fast_ = fast; slow_ = slow; }  // 0.625 ms units
        void setFastTimeout(uint16_t) {}
        bool start(uint32_t) {
            using namespace ble_compat;
            NimBLEAdvertising* a = NimBLEDevice::getAdvertising();
            if (!NimBLEDevice::isInitialized() || !a) return false;
            NimBLEAdvertisementData ad, sr;
            ad.setFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
            ad.addTxPower();
            ad.addServiceUUID(NUS_SERVICE);
            sr.setName(name);
            a->setMinInterval(fast_); a->setMaxInterval(slow_);
            if (!a->setAdvertisementData(ad) || !a->setScanResponseData(sr)) return false;
            st.adv_wanted = restart_;
            if (st.conn != NO_CONN) return true;            // resumes when the peer leaves
            return a->isAdvertising() || a->start();
        }
        void stop() { ble_compat::st.adv_wanted = false; if (NimBLEDevice::isInitialized()) NimBLEDevice::getAdvertising()->stop(); }
        // From the loop. A peer that goes away while it is still connecting (a phone with an old
        // pairing does) stops the advertising without a disconnect event: the node became
        // invisible until its next restart. True when it had to be started again.
        bool tick(uint32_t now) {
            using namespace ble_compat;
            if (!st.adv_wanted || now - tick_ms_ < 2000) return false;
            tick_ms_ = now;
            if (NimBLEDevice::getServer()->getConnectedCount() || NimBLEDevice::getAdvertising()->isAdvertising()) { off_ = 0; return false; }
            if (++off_ < 2) return false;                   // between two events: look again
            off_ = 0;
            return NimBLEDevice::getAdvertising()->start();
        }
        char name[32] = "ALN";
    private:
        uint32_t tick_ms_ = 0; uint8_t off_ = 0;
        bool restart_ = true; uint16_t fast_ = 32, slow_ = 244;
    } Advertising;
    struct Scan { void clearData() {} void addName() {} } ScanResponse;                 // the name, in start()
    struct Sec {
        void setPIN(const char* p) { ble_compat::st.pin = strtoul(p, nullptr, 10); NimBLEDevice::setSecurityPasskey(ble_compat::st.pin); }
        void setPairCompleteCallback(void (*cb)(uint16_t, uint8_t)) { ble_compat::st.on_pair = cb; }
        void setSecuredCallback(void (*cb)(uint16_t)) { ble_compat::st.on_secured = cb; }
    } Security;
    struct Per {
        void setConnIntervalMS(uint16_t, uint16_t) {}                                   // ble_conn_param_tick() asks
        void setConnectCallback(void (*cb)(uint16_t)) { ble_compat::st.on_connect = cb; }
        void setDisconnectCallback(void (*cb)(uint16_t, uint8_t)) { ble_compat::st.on_disconnect = cb; }
        void clearBonds() { NimBLEDevice::deleteAllBonds(); }
    } Periph;

    void configPrphBandwidth(int) {}
    void autoConnLed(bool) {}
    bool begin() {
        if (!NimBLEDevice::init("ALN")) return false;
        NimBLEDevice::setMTU(247);                                                      // as on the nRF52
        NimBLEDevice::setSecurityAuth(/*bonding*/ true, /*PIN*/ true, /*secure connections*/ true);
        NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);
        static ble_compat::ServerCb cb;
        NimBLEServer* s = NimBLEDevice::createServer();
        s->setCallbacks(&cb, false);
        s->advertiseOnDisconnect(false);                                                // ServerCb decides
        return true;
    }
    void setTxPower(int8_t dbm) { NimBLEDevice::setPower(dbm); }
    void setName(const char* n) { strlcpy(Advertising.name, n, sizeof(Advertising.name)); NimBLEDevice::setDeviceName(n); }
    uint16_t connHandle() const { return ble_compat::st.conn; }
    BLEConnection* Connection(uint16_t h) { return h == ble_compat::NO_CONN ? nullptr : &conn_; }
    void disconnect(uint16_t h) { if (NimBLEServer* s = NimBLEDevice::getServer()) if (h != ble_compat::NO_CONN) s->disconnect(h); }
private:
    BLEConnection conn_;
};
static BluefruitCompat Bluefruit;

#endif
