#!/usr/bin/env bash
# The T-Deck's messenger against stock Reticulum and LXMF, on a PC (needs g++ and python3).
#   bash test_lxmf/run.sh
# PYTHON chooses a Python that has rns and lxmf; otherwise one is made in .pio/test_lxmf.
set -e
cd "$(dirname "$0")/.."
OUT=$PWD/.pio/test_lxmf; mkdir -p "$OUT"
if [ -z "$PYTHON" ]; then
  PYTHON=$OUT/venv/bin/python
  [ -x "$PYTHON" ] || { python3 -m venv "$OUT/venv"; "$PYTHON" -m pip install -q rns==1.6.2 lxmf==1.3.2; }
fi
INC="-Iinclude -Ilib/mesh -Ilib/monocypher"; FLAGS="-g -O2 -fsanitize=address,undefined -fno-sanitize-recover=undefined $INC"
gcc $FLAGS -w -c lib/monocypher/monocypher.c -o "$OUT/m1.o" & a=$!
gcc $FLAGS -w -c lib/monocypher/monocypher-ed25519.c -o "$OUT/m2.o" & b=$!
g++ -std=c++17 $FLAGS -Wall -Wextra -o "$OUT/objs.o" -r -nostdlib lib/lxmf/lxmf_*.cpp lib/mesh/rns_edge.cpp lib/mesh/sha256.cpp & c=$!
g++ -std=c++17 $FLAGS -Wall -c test_lxmf/client.cpp -o "$OUT/client.o" & d=$!
g++ -std=c++17 -O2 $INC -c lib/lxmf/rns_crypto.cpp -o "$OUT/crypto.o" & e=$!     # unchecked: it does millions of hashes
for j in $a $b $c $d $e; do wait $j; done
g++ -fsanitize=address,undefined "$OUT"/{m1,m2,objs,crypto,client}.o -o "$OUT/client"
rm -rf "$OUT/direct" "$OUT/relay"
"$PYTHON" test_lxmf/stock.py "$OUT/client" "$OUT/direct" direct & a=$!
"$PYTHON" test_lxmf/stock.py "$OUT/client" "$OUT/relay" relay & b=$!
r=0; wait $a || r=1; wait $b || r=1; exit $r
