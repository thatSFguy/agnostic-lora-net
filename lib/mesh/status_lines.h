// status_lines.h: the text a node shows on its screen. Pure formatting, no display code.
// A title of up to 18 characters and five lines of up to 21 (128 pixels wide).
// Unit-tested in test/test_status_lines.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace mesh {

struct NodeStatus {
    const char* title = "";          // friendly name, or RLM-<id>
    unsigned nodes = 0, direct = 0;  // other nodes reachable / heard directly
    int      rssi_best = 0, rssi_worst = 0;   // of the nodes heard directly, dBm
    uint32_t sent = 0, heard = 0;    // radio frames
    bool     ble_on = false, ble_connected = false;
    const char* pin = "";            // shown only while a phone could pair
    unsigned batt_mv = 0, batt_pct = 0;       // 0 mV = unknown
    uint32_t up_s = 0;
};

class StatusLines {
public:
    static const uint8_t LINES = 5, COLS = 21, TITLE_COLS = 18;
    char title[TITLE_COLS + 1], line[LINES][COLS + 1];

    void format(const NodeStatus& s) {
        snprintf(title, sizeof(title), "%s", s.title);
        put(0, "Nodes %u  direct %u", s.nodes, s.direct);
        if (!s.direct)                          put(1, "No other node heard");
        else if (!s.rssi_best)                  put(1, "Signal unknown");
        else if (s.rssi_best == s.rssi_worst)   put(1, "Signal %d dBm", s.rssi_best);
        else                                    put(1, "Signal %d..%d dBm", s.rssi_best, s.rssi_worst);
        char a[8], b[8]; count(a, s.sent); count(b, s.heard);
        put(2, strlen(a) + strlen(b) > 8 ? "Tx %s  Rx %s" : "Sent %s  heard %s", a, b);
        if (s.ble_connected)  put(3, "Bluetooth connected");
        else if (s.ble_on)    put(3, "Bluetooth PIN %s", s.pin);
        else                  put(3, "Bluetooth off");
        char up[10]; uptime(up, s.up_s);
        if (s.batt_mv) put(4, "Bat %u.%02uV %u%% %s", s.batt_mv / 1000, s.batt_mv % 1000 / 10, s.batt_pct, up);
        else           put(4, "Up %s", up);
    }
    // Five characters at most: 99999, 1234k, 12M.
    template <size_t N> static void count(char (&o)[N], uint32_t v) {
        if (v < 100000) snprintf(o, N, "%lu", (unsigned long)v);
        else if (v < 10000000) snprintf(o, N, "%luk", (unsigned long)(v / 1000));
        else snprintf(o, N, "%luM", (unsigned long)(v / 1000000));
    }
    template <size_t N> static void uptime(char (&o)[N], uint32_t s) {
        const unsigned long d = s / 86400, h = s / 3600 % 24, m = s / 60 % 60;
        if (d)      snprintf(o, N, "%lud%luh", d, h);
        else if (h) snprintf(o, N, "%luh%lum", h, m);
        else        snprintf(o, N, "%lum", m);
    }
private:
    template <class... A> void put(uint8_t i, const char* f, A... a) { snprintf(line[i], sizeof(line[i]), f, a...); }
    void put(uint8_t i, const char* t) { snprintf(line[i], sizeof(line[i]), "%s", t); }
};

}  // namespace mesh
