#!/usr/bin/env bash
# Package the ESP32 firmware (XIAO ESP32-S3, Heltec V3 and V4, T-LoRa V2.1, T-Deck, WHY2025 badge) as ESP Web Tools parts + a
# manifest, so the in-browser flasher (web/index.html) can flash them over Web Serial.
# Parts go at the standard Arduino-ESP32 flash offsets:
#   bootloader 0x0 (0) on the S3 and C6 and 0x1000 (4096) on the classic ESP32, partition table 0x8000 (32768), boot_app0 0xe000 (57344), app 0x10000 (65536).
# Run AFTER `pio run -e seeed-xiaowio-esp32s3 -e heltec-v3-esp32s3 -e heltec-v4-esp32s3 -e lilygo-tlorav21-esp32 -e lilygo-tdeck-esp32s3 -e why-2025badge-esp32c6`.
# Usage: bash scripts/pkg_esp32_webtools.sh [outdir]   (default outdir = current dir)
set -e
OUT=${1:-.}
mkdir -p "$OUT"
BOOT_APP0=$(find ~/.platformio/packages -name boot_app0.bin | head -1)
echo "boot_app0: $BOOT_APP0"
for b in seeed-xiaowio-esp32s3:ESP32-S3:0 heltec-v3-esp32s3:ESP32-S3:0 heltec-v4-esp32s3:ESP32-S3:0 lilygo-tlorav21-esp32:ESP32:4096 lilygo-tdeck-esp32s3:ESP32-S3:0 why-2025badge-esp32c6:ESP32-C6:0; do
  IFS=: read -r env chip boot <<< "$b"; name=agn-$env
  cp ".pio/build/$env/bootloader.bin" "$OUT/$name-bootloader.bin"
  cp ".pio/build/$env/partitions.bin" "$OUT/$name-partitions.bin"
  cp "$BOOT_APP0"                      "$OUT/$name-bootapp0.bin"
  cp ".pio/build/$env/firmware.bin"    "$OUT/$name.bin"
  cat > "$OUT/$name.manifest.json" <<EOF
{"name":"agnostic-LoRa-Net $name","new_install_prompt_erase":true,"builds":[{"chipFamily":"$chip","parts":[{"path":"$name-bootloader.bin","offset":$boot},{"path":"$name-partitions.bin","offset":32768},{"path":"$name-bootapp0.bin","offset":57344},{"path":"$name.bin","offset":65536}]}]}
EOF
done
ls -la "$OUT"/agn-*-esp32*
