// board_id.h — the board a firmware was built for, as one byte in a status reply.
//
// The names are the PlatformIO envs (CONTRIBUTING.md, "Board names"), so they also name the
// firmware file that fits: agn-<name>. It is the build, not the hardware: which radio module
// is wired to a generic board, for one, it does not say.
//
// The numbers go over the air: add new ones at the end, never change or reuse one.
#pragma once

#include <stdint.h>

namespace mesh {

enum BoardId : uint8_t {
    BOARD_UNKNOWN = 0,
    BOARD_RAK_4631_NRF52840 = 1,
    BOARD_GENERIC_PROMICRO_NRF52840 = 2,
    BOARD_SEEED_XIAOWIO_NRF52840 = 3,
    BOARD_SEEED_T1000E_NRF52840 = 4,
    BOARD_SEEED_WIOTRACKERL1_NRF52840 = 5,
    BOARD_SEEED_SOLAR_NRF52840 = 6,
    BOARD_HELTEC_T114_NRF52840 = 7,
    BOARD_RAK_3401_NRF52840 = 8,
    BOARD_HELTEC_V4_ESP32S3 = 9,
    BOARD_HELTEC_V3_ESP32S3 = 10,
    BOARD_SEEED_XIAOWIO_ESP32S3 = 11,
    BOARD_LILYGO_TLORAV21_ESP32 = 12,
    BOARD_WHY_2025BADGE_ESP32C6 = 13,
    BOARD_LILYGO_TDECK_ESP32S3 = 14,
    BOARD_COUNT
};

// The board's name; nullptr for 0 and for numbers newer than this firmware.
inline const char* board_name(uint8_t id) {
    static const char* const NAMES[BOARD_COUNT] = {
        nullptr,
        "rak-4631-nrf52840",
        "generic-promicro-nrf52840",
        "seeed-xiaowio-nrf52840",
        "seeed-t1000e-nrf52840",
        "seeed-wiotrackerl1-nrf52840",
        "seeed-solar-nrf52840",
        "heltec-t114-nrf52840",
        "rak-3401-nrf52840",
        "heltec-v4-esp32s3",
        "heltec-v3-esp32s3",
        "seeed-xiaowio-esp32s3",
        "lilygo-tlorav21-esp32",
        "why-2025badge-esp32c6",
        "lilygo-tdeck-esp32s3",
    };
    return id < BOARD_COUNT ? NAMES[id] : nullptr;
}

} // namespace mesh
