// rf_input.h — radio settings as a person types them (`rf freq`, `rf bw`).
//
// The console shows both in Hz, and people know them in MHz and kHz. The ranges do not overlap,
// so either is accepted: the radios here do 150 to 2500 MHz, and 7.8 to 500 kHz of bandwidth.
#pragma once

#include <stdint.h>
#include <stdlib.h>

namespace mesh {

// "906625000" or "906.625" -> 906625000. 0 if it is not a number.
inline uint32_t rf_freq_hz(const char* text) {
    const double v = strtod(text, nullptr);
    if (!(v > 0 && v < 4.0e9)) return 0;
    return (uint32_t)((v < 10000 ? v * 1.0e6 : v) + 0.5);
}

// "62500" or "62.5" -> 62500. 0 if it is not a number.
inline uint32_t rf_bw_hz(const char* text) {
    const double v = strtod(text, nullptr);
    if (!(v > 0 && v < 4.0e9)) return 0;
    return (uint32_t)((v < 1000 ? v * 1.0e3 : v) + 0.5);
}

}  // namespace mesh
