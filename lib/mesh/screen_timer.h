// screen_timer.h: when a node's screen is lit. On for a minute after a start, off after that;
// a press of the button lights it for another minute. Unit-tested in test/test_status_lines.
#pragma once
#include <stdint.h>

namespace mesh {

class ScreenTimer {
public:
    static const uint32_t ON_MS = 60000;
    // `start_lit`: light it without a press, at the first call (not on a repeater set to sleep).
    // Call regularly; returns whether the screen is to be on.
    bool tick(bool pressed, bool start_lit, uint32_t now) {
        if (pressed || (!begun_ && start_lit)) { on_ = true; since_ = now; }
        begun_ = true;
        if (on_ && now - since_ >= ON_MS) on_ = false;
        return on_;
    }
private:
    bool on_ = false, begun_ = false;
    uint32_t since_ = 0;
};

}  // namespace mesh
