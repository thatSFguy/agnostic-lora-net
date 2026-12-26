#!/usr/bin/env bash
# The T-Deck's screens, built and tested on a PC (needs g++).
#   bash test_deck/run.sh [folder for screenshots, .ppm]
# Adafruit's drawing library comes from the T-Deck build if there is one, else from GitHub.
set -e
cd "$(dirname "$0")/.."
GFX=.pio/libdeps/lilygo-tdeck-messenger/"Adafruit GFX Library"
OUT=.pio/test_deck; mkdir -p "$OUT"
if [ ! -d "$GFX" ]; then
  GFX=$OUT/gfx
  [ -d "$GFX" ] || git -c advice.detachedHead=false clone -q --depth 1 --branch 1.12.1 https://github.com/adafruit/Adafruit-GFX-Library.git "$GFX"
fi
FLAGS="-std=c++17 -g -O2 -fsanitize=address,undefined -fno-sanitize-recover=undefined -DAGN_FW_VERSION=\"test\" -DARDUINO=200 -Itest_deck/stub"
g++ $FLAGS -w -I"$GFX" -c "$GFX/Adafruit_GFX.cpp" -o "$OUT/gfx.o" &
g++ $FLAGS -Wall -Wno-format-truncation -isystem "$GFX" -c deck/ui/DeckUi.cpp -o "$OUT/ui.o" &
g++ $FLAGS -Wall -Wextra -c deck/ui/DeckJpeg.cpp -o "$OUT/jpeg.o" &
g++ $FLAGS -Wall -Wno-format-truncation -isystem "$GFX" -c test_deck/test.cpp -o "$OUT/test.o" &
wait %1; wait %2; wait %3; wait %4
g++ -fsanitize=address,undefined "$OUT"/{gfx,ui,jpeg,test}.o -o "$OUT/test"
[ -z "$1" ] || mkdir -p "$1"
jobs=(); for p in 2 3 4; do "$OUT/test" $p & jobs+=($!); done
"$OUT/test" 1 "$@"
for j in "${jobs[@]}"; do wait $j; done
