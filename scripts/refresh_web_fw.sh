#!/usr/bin/env bash
# Build firmware for all boards and stage UF2 + .dfu.json into web/fw/ so the
# local commissioning hub (web/index.html) can flash without a public release.
# Run from the repo root:  bash scripts/refresh_web_fw.sh
set -e
PIO=~/.platformio/penv/bin/pio
$PIO run -e rak-4631-nrf52840 -e seeed-xiaowio-nrf52840 -e generic-promicro-nrf52840 -e seeed-t1000e-nrf52840 -e seeed-wiotrackerl1-nrf52840 -e seeed-solar-nrf52840 -e heltec-t114-nrf52840 -e rak-3401-nrf52840 -e heltec-v3-esp32s3 -e heltec-v4-esp32s3 -e seeed-xiaowio-esp32s3 -e lilygo-tlorav21-esp32 -e lilygo-tdeck-esp32s3 -e why-2025badge-esp32c6
UF2CONV=$(find ~/.platformio/packages -name uf2conv.py | head -1)
mkdir -p web/fw

# nRF52 boards: UF2 (double-tap-reset bootloader) + .dfu.json (in-browser serial DFU).
for env in rak-4631-nrf52840 seeed-xiaowio-nrf52840 generic-promicro-nrf52840 seeed-t1000e-nrf52840 seeed-wiotrackerl1-nrf52840 seeed-solar-nrf52840 heltec-t114-nrf52840 rak-3401-nrf52840; do
  name=agn-$env
  python3 "$UF2CONV" .pio/build/$env/firmware.hex -c -f 0xADA52840 -o web/fw/$name.uf2
  python3 scripts/mk_dfu_json.py .pio/build/$env/firmware.zip web/fw/$name.dfu.json
  cp .pio/build/$env/app.bin web/fw/$name.app.bin      # application alone: sent over LoRa
done

# ESP32 boards (XIAO ESP32-S3, Heltec V3 and V4, T-LoRa V2.1, T-Deck, WHY2025 badge): in-browser flashing via ESP Web Tools.
# Same packaging the CI uses (parts at the standard offsets + manifest).
bash scripts/pkg_esp32_webtools.sh web/fw

# Stamp the version the flasher badge reads (same source as AGN_FW_VERSION / the CI deploy).
V=$(git describe --tags --match 'v[0-9]*' --always --dirty 2>/dev/null || echo dev); V=${V#v}   # firmware tags only
printf '%s' "$V" > web/fw/version.txt
echo "web/fw/version.txt = $V"

echo "web/fw/ refreshed — open http://localhost:8000/web/ and set firmware source to ./fw/"
echo "note: ESP32 boards flash in-browser via ESP Web Tools."
