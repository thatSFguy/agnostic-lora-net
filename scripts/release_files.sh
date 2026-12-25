#!/usr/bin/env bash
# Copy the packaged firmware to a folder under names that end in the release version:
#   heltec-v4-esp32s3.bin -> heltec-v4-esp32s3-v0.19.0.bin
# People keep these files, so the name says which release each one is. The ESP32 manifests name
# their parts; those names get the version too. The web flasher's own copies stay unversioned.
# Usage: bash scripts/release_files.sh <version, e.g. v0.19.0> <indir> <outdir>
set -euo pipefail
V=$1 IN=$2 OUT=$3
mkdir -p "$OUT"
shopt -s nullglob
n=0
for f in "$IN"/*; do
  b=$(basename "$f")
  case $b in
    version.txt) continue ;;
    *.manifest.json) ext=.manifest.json ;;
    *.dfu.json)      ext=.dfu.json ;;
    *.app.bin)       ext=.app.bin ;;
    *.uf2)           ext=.uf2 ;;
    *.bin)           ext=.bin ;;
    *) echo "release_files.sh: unknown kind of file: $b" >&2; exit 1 ;;
  esac
  o="$OUT/${b%"$ext"}-$V$ext"
  if [ "$ext" = .manifest.json ]; then
    sed -E 's/("path":"[^"]*)\.bin"/\1-'"$V"'.bin"/g' "$f" > "$o"
  else
    cp "$f" "$o"
  fi
  n=$((n+1))
done
[ "$n" -gt 0 ] || { echo "release_files.sh: no firmware files in $IN" >&2; exit 1; }
cp "$IN/version.txt" "$OUT/"
ls -la "$OUT"
