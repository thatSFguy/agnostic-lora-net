#pragma once
#include <stdint.h>

namespace mesh {

// Watches a transmission or channel scan whose end the radio reports by an interrupt. If that
// never comes the radio waits for ever: deaf and mute, while the rest of the node runs on and
// the hardware watchdog sees nothing wrong. Seen on hardware: the chip had lost its settings
// (it answered, but refused commands), as after a dip in its supply.
enum class RadioWatch : uint8_t {
    WAIT,      // not overdue
    SERVICE,   // overdue, but the radio's interrupt line is up: only the edge was missed
    RECOVER    // overdue and silent, or a command was refused: set the radio up again
};

inline RadioWatch radio_watch(bool waiting, uint32_t started_ms, uint32_t limit_ms,
                              uint32_t now_ms, bool irq_line, bool refused) {
    if (refused) return RadioWatch::RECOVER;
    if (!waiting || (uint32_t)(now_ms - started_ms) < limit_ms) return RadioWatch::WAIT;
    return irq_line ? RadioWatch::SERVICE : RadioWatch::RECOVER;
}

// Limits with room to spare: one that is too short would cut off a frame on the air.
inline uint32_t radio_tx_limit_ms(uint32_t airtime_ms) { return airtime_ms + airtime_ms / 2 + 200; }
inline uint32_t radio_cad_limit_ms(uint8_t sf, uint32_t bw_hz) {       // a scan takes 2 to 8 symbols
    return (uint32_t)((32ull * 1000u << sf) / bw_hz) + 100;
}

}  // namespace mesh
