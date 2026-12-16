// kiss_pause.h: RNode (KISS) mode paused by a USB host, for as long as that host has the port open.
// KISS command 0xFF hands USB back to the text console, e.g. for the set-up page. The pause
// also stops delivery to a Bluetooth host, so it must end by itself: a node with a battery
// is not restarted by unplugging the cable.
#pragma once
#include <stdint.h>

namespace mesh {

class KissPause {
public:
    static const uint32_t CLOSED_MS = 1500;      // port closed this long: the host is gone, not reopening
    void begin()        { on_ = true; closed_ = false; seen_ = 0; }
    void cancel()       { on_ = false; }         // RNode mode was set or cleared by command
    bool active() const { return on_; }
    // Call regularly; true once, when RNode mode must resume.
    bool resume(bool port_open, uint32_t now) {
        if (!on_) return false;
        if (port_open) { closed_ = false; return false; }
        if (!closed_)  { closed_ = true; since_ = now; return false; }
        if ((uint32_t)(now - since_) < CLOSED_MS) return false;
        on_ = false; return true;
    }
    // A byte that arrived on the paused console. Every RNode program opens with the detection
    // request FEND 08 73: when it is complete, a new host is there and RNode mode must resume at
    // once. True then; hand those three bytes to the KISS decoder.
    bool detect(uint8_t c) {
        if (!on_) return false;
        const uint8_t want = seen_ == 0 ? 0xC0 : seen_ == 1 ? 0x08 : 0x73;
        seen_ = c == want ? (uint8_t)(seen_ + 1) : c == 0xC0 ? 1 : 0;
        if (seen_ < 3) return false;
        on_ = false; seen_ = 0; return true;
    }
private:
    uint8_t seen_ = 0;
    bool on_ = false, closed_ = false;
    uint32_t since_ = 0;
};

}  // namespace mesh
