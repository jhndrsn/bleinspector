#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "boards/board_config.h"
#include "hal/font5x7.h"

namespace hal {

// RGB565 color helper (standard R5G6B5 in host byte order; swapped on SPI DMA blit)
constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

namespace color {
inline constexpr uint16_t kBlack      = rgb565(0, 0, 0);
inline constexpr uint16_t kWhite      = rgb565(255, 255, 255);
inline constexpr uint16_t kCyan       = rgb565(0, 212, 255);
inline constexpr uint16_t kGreen      = rgb565(34, 255, 102);
inline constexpr uint16_t kAmber      = rgb565(255, 170, 0);
inline constexpr uint16_t kRed        = rgb565(255, 68, 68);
inline constexpr uint16_t kPurple     = rgb565(190, 110, 255);
inline constexpr uint16_t kGray       = rgb565(120, 128, 140);
inline constexpr uint16_t kDarkGray   = rgb565(34, 38, 46);
inline constexpr uint16_t kHeaderBg   = rgb565(16, 36, 54);
inline constexpr uint16_t kSelectBg   = rgb565(22, 74, 112);
inline constexpr uint16_t kSoftkeyBg  = rgb565(20, 24, 32);
}  // namespace color

class Display {
public:
    static constexpr int kWidth  = board::kCanvasWidth;
    static constexpr int kHeight = board::kCanvasHeight;

    esp_err_t init();
    void set_backlight(uint8_t percent);  // 0..100

    // Canvas drawing (logical 128x128 coordinates, rotated -90° onto physical panel on flush)
    void clear(uint16_t bg = color::kBlack);
    void set_pixel(int x, int y, uint16_t col);
    void fill_rect(int x, int y, int w, int h, uint16_t col);
    void draw_rect(int x, int y, int w, int h, uint16_t col);
    void draw_hline(int x, int y, int w, uint16_t col);
    void draw_vline(int x, int y, int h, uint16_t col);

    // Text & UI Icons (5x7 base font, integer scale >= 1)
    void draw_char(int x, int y, char c, uint16_t fg, uint16_t bg, int scale = 1, bool transparent_bg = true);
    void draw_text(int x, int y, const char* text, uint16_t fg, int scale = 1);
    void draw_text_clipped(int x, int y, int clip_x0, int clip_x1, const char* text, uint16_t fg);
    void draw_text_centered(int cx, int y, const char* text, uint16_t fg, int scale = 1);
    void draw_icon(int x, int y, Icon icon, uint16_t fg, int scale = 1);

    // Draws the right-hand 16px softkey gutter aligned with GPIO48 (Top), GPIO47 (Mid), GPIO0 (Bot)
    void draw_softkey_gutter(const char* top_lbl, uint16_t top_col,
                             const char* mid_lbl, uint16_t mid_col,
                             const char* bot_lbl, uint16_t bot_col);

    // Rotate logical 128x128 framebuffer -90° and DMA-transfer full frame to TFT
    esp_err_t flush(uint16_t margin_fill = color::kBlack);

private:
    void send_cmd(uint8_t cmd);
    void send_cmd_data(uint8_t cmd, const uint8_t* data, size_t len);
    void send_cmd_u8(uint8_t cmd, uint8_t val);
    void init_gc9107();
    void init_st7789();
    void set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);

    spi_device_handle_t spi_ = nullptr;
    uint16_t fb_[kWidth * kHeight] = {};
    uint16_t* tx_buf_ = nullptr;  // DMA-capable buffer sized kPanelWidth * kPanelHeight
};

}  // namespace hal
