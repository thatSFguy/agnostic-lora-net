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
    void begin()        { on_ = true; closed_ = false; }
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
private:
    bool on_ = false, closed_ = false;
    uint32_t since_ = 0;
};

}  // namespace mesh
