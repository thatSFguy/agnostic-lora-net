// freq_trim.h: corrects the carrier of a radio that runs on a plain crystal.
//
// A crystal may be 10 to 20 ppm off: at 906 MHz up to 18 kHz, while a 62.5 kHz LoRa channel
// tolerates about 15. Boards with a TCXO are within 2 kHz, so the average offset of the frames
// a crystal radio hears is its own error. This averages good frames and says when the carrier
// should move. The first correction comes after a few frames; later ones need more frames and
// a real offset and go half the way: two crystal radios that both moved the whole way would
// swap places forever. Unit-tested in
// test/test_freq_trim.
#pragma once
#include <stdint.h>

namespace mesh {

class FreqTrim {
public:
    static const int32_t LIMIT_HZ = 30000;     // further off is a fault, not a crystal
    static const int32_t STEP_HZ  = 1000;      // smaller offsets do not matter
    static const uint8_t FIRST_N  = 4, LATER_N = 32;

    // Start from a remembered correction (0 = none known).
    void set(int32_t hz) { hz_ = known_ = (hz > LIMIT_HZ || hz < -LIMIT_HZ) ? 0 : hz; n_ = 0; sum_ = 0; settled_ = hz_ != 0; }
    int32_t hz() const { return hz_; }           // in force
    int32_t known() const { return known_; }     // worth remembering

    // Nothing was received for a long time. If the remembered value is wrong the radio is deaf
    // because of it: go without, and back again the next time. True: hz() changed, retune.
    bool silent() {
        if (!known_) return false;
        hz_ = hz_ ? 0 : known_;
        n_ = 0; sum_ = 0; settled_ = hz_ != 0;
        return true;
    }

    // A good frame arrived `err` Hz above (negative: below) where this radio listens.
    // True: hz() changed, retune.
    bool heard(int32_t err) {
        sum_ += err;
        if (++n_ < (settled_ ? LATER_N : FIRST_N)) return false;
        const int32_t avg = sum_ / n_;
        const bool later = settled_;
        n_ = 0; sum_ = 0; settled_ = true;
        if (avg < STEP_HZ && avg > -STEP_HZ) return false;
        int32_t to = hz_ + (later ? avg / 2 : avg);
        if (to > LIMIT_HZ) to = LIMIT_HZ;
        if (to < -LIMIT_HZ) to = -LIMIT_HZ;
        if (to == hz_) return false;
        hz_ = known_ = to;
        return true;
    }
private:
    int32_t hz_ = 0, known_ = 0, sum_ = 0;
    uint8_t n_ = 0;
    bool settled_ = false;
};

}  // namespace mesh
