// screen_st7789.h: the colour status screen of the Heltec T114 (ST7789, 240x135, on SPI1).
// Included by screen.h for boards that define AGN_SCREEN_ST7789; same interface as its OLED
// Screen class.
//
// U8g2 draws the lines of lib/mesh/status_lines.h in black and white into a 240x136 buffer in
// RAM (4 kB, and half a kB for one row in colour). The buffer goes to the screen in 17 stripes of 8 rows, one stripe per loop pass
// (about 4 ms each at 8 MHz), and only the stripes that changed. The title is drawn in cyan, the
// rest in white. An LCD does not burn in, so the picture does not move.
//
// Off, the screen's supply and backlight are switched off. Switched on again, it is set up step
// by step from tick() (about 0.2 s, the picture a stripe a pass, the backlight last), so the
// radio is not kept waiting. begin() and message() do
// the same at once, as they are used at start-up and when the node is stuck.
//
// Controller setup as in MeshCore's ST7789 driver: 16-bit colour, landscape (MADCTL MV|MX),
// inverted (an IPS panel), the 240x135 picture at column 40 and row 52 of the controller's
// 320x240 memory.
#pragma once
#include <Arduino.h>
#include <SPI.h>
#include <U8g2lib.h>
#include "status_lines.h"
#include "screen_timer.h"

class Screen {
public:
    static const uint16_t W = 240, H = 135;
    static const uint8_t STRIPES = 17;                 // of 8 rows: 136 rows, the last one unused
    static const uint16_t X0 = 40, Y0 = 52;            // the picture in the controller's memory
    static const uint16_t WHITE = 0xFFFF, TITLE = 0x07FF /* cyan */, BLACK = 0x0000;
    static const uint8_t TITLE_ROWS = 24;              // drawn in TITLE colour

    void begin() {
        pinMode(AGN_TFT_LEDA, OUTPUT); digitalWrite(AGN_TFT_LEDA, HIGH);   // backlight off
        pinMode(AGN_TFT_VDD, OUTPUT);  digitalWrite(AGN_TFT_VDD, HIGH);    // supply off
        pinMode(AGN_TFT_RST, OUTPUT);  digitalWrite(AGN_TFT_RST, LOW);
        pinMode(AGN_TFT_CS, OUTPUT);   digitalWrite(AGN_TFT_CS, HIGH);
        pinMode(AGN_TFT_DC, OUTPUT);   digitalWrite(AGN_TFT_DC, HIGH);
        u8x8_Setup(u8g2_GetU8x8(&g_), display_cb, u8x8_cad_empty, u8x8_byte_empty, u8x8_dummy_cb);
        u8g2_SetupBuffer(&g_, buf_, STRIPES, u8g2_ll_hvline_vertical_top_lsb, U8G2_R0);
        u8g2_ClearBuffer(&g_);
        on_ = true;
        power_up();
        finish_now();
    }
    // The controller cannot be read back without MISO: assume it is there.
    bool present() const { return true; }
    // Two lines at once, e.g. at start-up or when the radio fails.
    void message(const char* a, const char* b) {
        if (!on_) return;
        u8g2_ClearBuffer(&g_);
        u8g2_SetFont(&g_, u8g2_font_10x20_tr); u8g2_DrawStr(&g_, 4, 50, a);
        u8g2_SetFont(&g_, u8g2_font_9x15_tr);  u8g2_DrawStr(&g_, 4, 80, b);
        changed();
        finish_now();
    }
    void on(bool yes) {
        if (yes == on_) return;
        on_ = yes;
        if (yes) { power_up(); return; }
        digitalWrite(AGN_TFT_LEDA, HIGH);
        if (step_ > PWR) {                            // SPI1 is running
            command(0x28); command(0x10);             // display off, sleep in
            SPI1.end();
        }
        pinMode(PIN_SPI1_SCK, OUTPUT); digitalWrite(PIN_SPI1_SCK, LOW);  // no current into
        pinMode(PIN_SPI1_MOSI, OUTPUT); digitalWrite(PIN_SPI1_MOSI, LOW); // the unpowered chip
        digitalWrite(AGN_TFT_CS, LOW); digitalWrite(AGN_TFT_DC, LOW); digitalWrite(AGN_TFT_RST, LOW);
        digitalWrite(AGN_TFT_VDD, HIGH);
        step_ = OFF;
    }
    bool is_on() const { return on_; }
    // Draw; sent by the following tick()s.
    void show(const mesh::StatusLines& l, uint32_t /*now*/) {
        if (!on_) return;
        u8g2_ClearBuffer(&g_);
        u8g2_SetFont(&g_, u8g2_font_10x20_tr);
        u8g2_DrawStr(&g_, 4, 17, l.title);
        for (uint8_t i = 0; i < mesh::StatusLines::LINES; i++) u8g2_DrawStr(&g_, 4, 42 + 22 * i, l.line[i]);
        changed();
    }
    // One step of the setup, or one changed stripe out.
    void tick() {
        if (step_ == OFF || (int32_t)(millis() - wait_until_) < 0) return;
        if (step_ != RUN) advance(); else send_next();
    }

private:
    // Setup steps, each started by tick() once the wait of the one before is over.
    enum Step : uint8_t { OFF, PWR, RESET, WAKE, FILL, FIRST, RUN };

    void power_up() {
        digitalWrite(AGN_TFT_RST, HIGH);
        digitalWrite(AGN_TFT_CS, HIGH);
        digitalWrite(AGN_TFT_VDD, LOW);                // supply on
        step_ = PWR; wait(20);
        changed_all();
    }
    void advance() {
        switch (step_) {
        case PWR:                                     // reset pulse, then 120 ms before commands
            digitalWrite(AGN_TFT_RST, LOW); delayMicroseconds(20); digitalWrite(AGN_TFT_RST, HIGH);
            SPI1.begin();
            step_ = RESET; wait(120); break;
        case RESET:
            command(0x11);                            // sleep out
            step_ = WAKE; wait(10); break;
        case WAKE: {
            const uint8_t colmod = 0x55, madctl = 0x60;   // 16-bit colour; MV|MX, RGB order
            command(0x3A, &colmod, 1);
            command(0x36, &madctl, 1);
            command(0x21);                            // inversion on (IPS)
            command(0x13);                            // normal display mode
            step_ = FILL; wait(10); break;
        }
        case FILL:                                    // the whole picture, a stripe a pass
            if (send_next()) break;
            command(0x29);                            // then display on
            step_ = FIRST; wait(20); break;
        case FIRST:
            digitalWrite(AGN_TFT_LEDA, LOW);          // backlight on
            step_ = RUN; break;
        default: break;
        }
    }
    // One changed stripe out; false if none had changed.
    bool send_next() {
        for (uint8_t i = 0; i < STRIPES; i++) {
            const uint8_t s = (uint8_t)((next_ + i) % STRIPES);
            if (dirty_ & (1UL << s)) { send_stripe(s); dirty_ &= ~(1UL << s); next_ = (uint8_t)(s + 1); return true; }
        }
        return false;
    }
    // The rest of the setup and every changed stripe, now.
    void finish_now() {
        while (step_ != OFF && step_ != RUN) {
            const int32_t w = (int32_t)(wait_until_ - millis());
            if (w > 0) delay((uint32_t)w);
            advance();
        }
        while (step_ == RUN && send_next()) {}
    }
    void wait(uint32_t ms) { wait_until_ = millis() + ms; }

    // Mark the stripes whose bytes changed since they were last sent.
    void changed() {
        for (uint8_t s = 0; s < STRIPES; s++) {
            uint32_t h = 2166136261u;                 // FNV-1a of the stripe
            const uint8_t* p = buf_ + (size_t)s * W;
            for (uint16_t x = 0; x < W; x++) h = (h ^ p[x]) * 16777619u;
            if (h != hash_[s]) { hash_[s] = h; dirty_ |= 1UL << s; }
        }
    }
    void changed_all() { for (uint8_t s = 0; s < STRIPES; s++) hash_[s] ^= 1; changed(); }

    void send_stripe(uint8_t s) {
        const uint16_t y = (uint16_t)s * 8, rows = (uint16_t)min<int>(8, H - y);
        const uint8_t* p = buf_ + (size_t)s * W;
        window(0, y, W, rows);
        SPI1.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
        digitalWrite(AGN_TFT_CS, LOW);
        for (uint16_t r = 0; r < rows; r++) {          // a row at a time: 480 bytes of RAM
            const uint8_t bit = (uint8_t)(1u << r);
            const uint16_t fg = (y + r) < TITLE_ROWS ? TITLE : WHITE;
            for (uint16_t x = 0; x < W; x++) {
                const uint16_t c = (p[x] & bit) ? fg : BLACK;
                px_[2 * x] = (uint8_t)(c >> 8); px_[2 * x + 1] = (uint8_t)c;
            }
            SPI1.transfer(px_, nullptr, sizeof(px_));
        }
        digitalWrite(AGN_TFT_CS, HIGH);
        SPI1.endTransaction();
    }
    void window(uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
        const uint16_t xa = X0 + x, xb = X0 + x + w - 1, ya = Y0 + y, yb = Y0 + y + h - 1;
        const uint8_t ca[4] = {(uint8_t)(xa >> 8), (uint8_t)xa, (uint8_t)(xb >> 8), (uint8_t)xb};
        const uint8_t ra[4] = {(uint8_t)(ya >> 8), (uint8_t)ya, (uint8_t)(yb >> 8), (uint8_t)yb};
        command(0x2A, ca, 4);                         // columns
        command(0x2B, ra, 4);                         // rows
        command(0x2C);                                // write memory: the pixels follow
    }
    // A command byte (DC low), then its parameters (DC high).
    void command(uint8_t c, const uint8_t* d = nullptr, size_t n = 0) {
        SPI1.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
        digitalWrite(AGN_TFT_CS, LOW);
        digitalWrite(AGN_TFT_DC, LOW);
        SPI1.transfer(c);
        digitalWrite(AGN_TFT_DC, HIGH);
        if (n) SPI1.transfer(d, nullptr, n);
        digitalWrite(AGN_TFT_CS, HIGH);
        SPI1.endTransaction();
    }

    // U8g2 only draws into buf_: the display callback just gives it the size.
    static uint8_t display_cb(u8x8_t* u8x8, uint8_t msg, uint8_t, void*) {
        static const u8x8_display_info_t info = {
            /* chip_enable_level = */ 0, /* chip_disable_level = */ 1,
            /* post_chip_enable_wait_ns = */ 0, /* pre_chip_disable_wait_ns = */ 0,
            /* reset_pulse_width_ms = */ 0, /* post_reset_wait_ms = */ 0,
            /* sda_setup_time_ns = */ 0, /* sck_pulse_width_ns = */ 0,
            /* sck_clock_hz = */ 0, /* spi_mode = */ 0, /* i2c_bus_clock_100kHz = */ 0,
            /* data_setup_time_ns = */ 0, /* write_pulse_width_ns = */ 0,
            /* tile_width = */ W / 8, /* tile_height = */ STRIPES,
            /* default_x_offset = */ 0, /* flipmode_x_offset = */ 0,
            /* pixel_width = */ W, /* pixel_height = */ STRIPES * 8};
        if (msg == U8X8_MSG_DISPLAY_SETUP_MEMORY) u8x8_d_helper_display_setup_memory(u8x8, &info);
        return 1;
    }

    u8g2_t g_{};
    uint8_t buf_[(size_t)W * STRIPES];                // 1 bit a pixel, 8 rows a byte
    uint8_t px_[(size_t)W * 2];                       // one row in 16-bit colour
    uint32_t hash_[STRIPES] = {};
    uint32_t dirty_ = 0, wait_until_ = 0;
    uint8_t next_ = 0;
    Step step_ = OFF;
    bool on_ = false;
};
