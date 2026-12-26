// Fuzz target: the T-Deck's JPEG decoder (deck/ui/DeckJpeg). Pictures come from anyone.
#include <stdlib.h>
#include <vector>

#include "../deck/ui/DeckJpeg.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    int w, h; const bool can = jpegSize(data, size, w, h);
    static DeckJpeg j;
    if (!j.start(data, size, 60, 40)) return 0;
    if (!can || j.width() > 60 || j.height() > 40) abort();
    int left = 3000;                                    // enough of a very large one
    while (left-- && !j.step(10)) {}
    if (j.ok()) { std::vector<uint16_t> p(j.width() * j.height()); j.pixels(p.data()); }
    j.stop();
    return 0;
}
