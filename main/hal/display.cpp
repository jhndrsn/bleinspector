#include "hal/display.h"

#include <cstring>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "driver/ledc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace hal {

static const char* TAG = "display";

esp_err_t Display::init() {
    // 1. Configure DC and RST GPIOs
    gpio_config_t io_conf = {};
    io_conf.pin_bit_mask = (1ULL << board::kTftDcPin) | (1ULL << board::kTftRstPin);
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.intr_type = GPIO_INTR_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&io_conf));

    gpio_set_level(board::kTftDcPin, 1);
    gpio_set_level(board::kTftRstPin, 1);

    // 2. Configure backlight LEDC PWM (start OFF until first frame is ready)
    ledc_timer_config_t bl_timer = {};
    bl_timer.speed_mode = LEDC_LOW_SPEED_MODE;
    bl_timer.timer_num = LEDC_TIMER_0;
    bl_timer.duty_resolution = LEDC_TIMER_8_BIT;
    bl_timer.freq_hz = 5000;
    bl_timer.clk_cfg = LEDC_AUTO_CLK;
    ESP_ERROR_CHECK(ledc_timer_config(&bl_timer));

    ledc_channel_config_t bl_chan = {};
    bl_chan.gpio_num = board::kTftBlPin;
    bl_chan.speed_mode = LEDC_LOW_SPEED_MODE;
    bl_chan.channel = LEDC_CHANNEL_0;
    bl_chan.timer_sel = LEDC_TIMER_0;
    bl_chan.duty = 0;
    bl_chan.hpoint = 0;
    ESP_ERROR_CHECK(ledc_channel_config(&bl_chan));

    // 3. Allocate DMA-capable TX buffer for the physical panel dimensions
    const size_t tx_bytes = static_cast<size_t>(board::kPanelWidth) * board::kPanelHeight * sizeof(uint16_t);
    tx_buf_ = static_cast<uint16_t*>(heap_caps_malloc(tx_bytes, MALLOC_CAP_DMA));
    if (!tx_buf_) {
        ESP_LOGE(TAG, "Failed to allocate %u-byte DMA framebuffer", static_cast<unsigned>(tx_bytes));
        return ESP_ERR_NO_MEM;
    }
    std::memset(tx_buf_, 0, tx_bytes);

    // 4. Configure SPI bus & device (chunked DMA transfers <= 16 KB, well within S3 32 KB SPI limit)
    spi_bus_config_t buscfg = {};
    buscfg.mosi_io_num = board::kTftMosiPin;
    buscfg.miso_io_num = board::kTftMisoPin;
    buscfg.sclk_io_num = board::kTftSckPin;
    buscfg.quadwp_io_num = -1;
    buscfg.quadhd_io_num = -1;
    buscfg.max_transfer_sz = 16384;
    ESP_ERROR_CHECK(spi_bus_initialize(board::kSpiHost, &buscfg, SPI_DMA_CH_AUTO));

    spi_device_interface_config_t devcfg = {};
    devcfg.clock_speed_hz = board::kTftSpiClockHz;
    devcfg.mode = 0;
    devcfg.spics_io_num = board::kTftCsPin;
    devcfg.queue_size = 4;
    ESP_ERROR_CHECK(spi_bus_add_device(board::kSpiHost, &devcfg, &spi_));

    // 5. Hardware reset (matches proven mipi_spi reset pulse)
    gpio_set_level(board::kTftRstPin, 1);
    vTaskDelay(pdMS_TO_TICKS(5));
    gpio_set_level(board::kTftRstPin, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(board::kTftRstPin, 1);
    vTaskDelay(pdMS_TO_TICKS(10));

    // 6. Controller-specific init
    if constexpr (board::kDisplayController == board::DisplayController::GC9107) {
        ESP_LOGI(TAG, "Initializing GC9107 (%ux%u, offset %u,%u)",
                 board::kPanelWidth, board::kPanelHeight,
                 board::kPanelOffsetX, board::kPanelOffsetY);
        init_gc9107();
    } else {
        ESP_LOGI(TAG, "Initializing ST7789 (%ux%u, offset %u,%u)",
                 board::kPanelWidth, board::kPanelHeight,
                 board::kPanelOffsetX, board::kPanelOffsetY);
        init_st7789();
    }

    clear(color::kBlack);
    ESP_ERROR_CHECK(flush(color::kBlack));
    set_backlight(100);
    return ESP_OK;
}

void Display::set_backlight(uint8_t percent) {
    if (percent > 100) percent = 100;
    const uint32_t duty = (static_cast<uint32_t>(percent) * 255) / 100;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void Display::send_cmd(uint8_t cmd) {
    gpio_set_level(board::kTftDcPin, 0);
    spi_transaction_t t = {};
    t.flags = SPI_TRANS_USE_TXDATA;
    t.length = 8;
    t.tx_data[0] = cmd;
    ESP_ERROR_CHECK(spi_device_polling_transmit(spi_, &t));
}

void Display::send_cmd_data(uint8_t cmd, const uint8_t* data, size_t len) {
    send_cmd(cmd);
    if (len > 0 && data != nullptr) {
        gpio_set_level(board::kTftDcPin, 1);
        // Copy payload into DRAM stack buffer so DMA never reads from flash .rodata
        uint8_t dram_buf[32];
        size_t offset = 0;
        while (offset < len) {
            const size_t chunk = ((len - offset) > sizeof(dram_buf)) ? sizeof(dram_buf) : (len - offset);
            std::memcpy(dram_buf, data + offset, chunk);
            spi_transaction_t t = {};
            t.length = chunk * 8;
            t.tx_buffer = dram_buf;
            ESP_ERROR_CHECK(spi_device_polling_transmit(spi_, &t));
            offset += chunk;
        }
    }
}

void Display::send_cmd_u8(uint8_t cmd, uint8_t val) {
    send_cmd_data(cmd, &val, 1);
}

void Display::init_gc9107() {
    // Exact proven LovyanGFX Panel_GC9107 init sequence & ordering from LOLIN S3 Mini Pro v1.1.0
    send_cmd(0xFE);
    send_cmd(0xEF);
    send_cmd_u8(0xB0, 0xC0);
    send_cmd_u8(0xB2, 0x2F);
    send_cmd_u8(0xB3, 0x03);
    send_cmd_u8(0xB6, 0x19);
    send_cmd_u8(0xB7, 0x01);
    send_cmd_u8(0xAC, 0xCB);
    send_cmd_u8(0xAB, 0x0E);
    send_cmd_u8(0xB4, 0x04);
    send_cmd_u8(0xA8, 0x19);
    send_cmd_u8(0xB8, 0x08);
    send_cmd_u8(0xE8, 0x24);
    send_cmd_u8(0xE9, 0x48);
    send_cmd_u8(0xEA, 0x22);
    send_cmd_u8(0xC6, 0x30);
    send_cmd_u8(0xC7, 0x18);

    static constexpr uint8_t kGammaPos[] = {
        0x01, 0x2B, 0x23, 0x3C, 0xB7, 0x12, 0x17, 0x60, 0x00, 0x06, 0x0C, 0x17, 0x12, 0x1F
    };
    static constexpr uint8_t kGammaNeg[] = {
        0x05, 0x2E, 0x2D, 0x44, 0xD6, 0x15, 0x17, 0xA0, 0x02, 0x0D, 0x0D, 0x1A, 0x18, 0x1F
    };
    send_cmd_data(0xF0, kGammaPos, sizeof(kGammaPos));
    send_cmd_data(0xF1, kGammaNeg, sizeof(kGammaNeg));

    send_cmd_u8(0x3A, 0x55);  // 16-bit RGB565
    send_cmd(board::kPanelInvertColors ? 0x21 : 0x20);
    vTaskDelay(pdMS_TO_TICKS(120));
    send_cmd(0x11);  // SLPOUT
    vTaskDelay(pdMS_TO_TICKS(20));
    send_cmd(0x29);  // DISPON
    vTaskDelay(pdMS_TO_TICKS(20));
    send_cmd(board::kPanelInvertColors ? 0x21 : 0x20);
    send_cmd_u8(0x36, board::kPanelMadctl);
}

void Display::init_st7789() {
    send_cmd(0x01);  // SWRESET
    vTaskDelay(pdMS_TO_TICKS(120));
    send_cmd(0x11);  // SLPOUT
    vTaskDelay(pdMS_TO_TICKS(120));

    send_cmd_u8(0x3A, 0x55);  // 16-bit RGB565
    send_cmd_u8(0x36, board::kPanelMadctl);
    send_cmd(board::kPanelInvertColors ? 0x21 : 0x20);
    send_cmd(0x13);  // NORON
    vTaskDelay(pdMS_TO_TICKS(10));
    send_cmd(0x29);  // DISPON
    vTaskDelay(pdMS_TO_TICKS(20));
}

void Display::set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    const uint8_t caset[4] = {
        static_cast<uint8_t>(x0 >> 8), static_cast<uint8_t>(x0 & 0xFF),
        static_cast<uint8_t>(x1 >> 8), static_cast<uint8_t>(x1 & 0xFF),
    };
    const uint8_t raset[4] = {
        static_cast<uint8_t>(y0 >> 8), static_cast<uint8_t>(y0 & 0xFF),
        static_cast<uint8_t>(y1 >> 8), static_cast<uint8_t>(y1 & 0xFF),
    };
    send_cmd_data(0x2A, caset, 4);
    send_cmd_data(0x2B, raset, 4);
}

void Display::clear(uint16_t bg) {
    for (int i = 0; i < kWidth * kHeight; ++i) {
        fb_[i] = bg;
    }
}

void Display::set_pixel(int x, int y, uint16_t col) {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) return;
    fb_[y * kWidth + x] = col;
}

void Display::fill_rect(int x, int y, int w, int h, uint16_t col) {
    if (w <= 0 || h <= 0) return;
    int x0 = (x < 0) ? 0 : x;
    int y0 = (y < 0) ? 0 : y;
    int x1 = (x + w > kWidth) ? kWidth : (x + w);
    int y1 = (y + h > kHeight) ? kHeight : (y + h);
    for (int row = y0; row < y1; ++row) {
        uint16_t* dst = &fb_[row * kWidth + x0];
        for (int col_i = x0; col_i < x1; ++col_i) {
            *dst++ = col;
        }
    }
}

void Display::draw_rect(int x, int y, int w, int h, uint16_t col) {
    if (w <= 0 || h <= 0) return;
    draw_hline(x, y, w, col);
    draw_hline(x, y + h - 1, w, col);
    draw_vline(x, y, h, col);
    draw_vline(x + w - 1, y, h, col);
}

void Display::draw_hline(int x, int y, int w, uint16_t col) {
    fill_rect(x, y, w, 1, col);
}

void Display::draw_vline(int x, int y, int h, uint16_t col) {
    fill_rect(x, y, 1, h, col);
}

void Display::draw_char(int x, int y, char c, uint16_t fg, uint16_t bg, int scale, bool transparent_bg) {
    if (scale < 1) scale = 1;
    uint8_t uc = static_cast<uint8_t>(c);
    if (uc < 0x20 || uc > 0x7E) uc = '?';
    const uint8_t* glyph = kFont5x7[uc - 0x20];

    for (int col = 0; col < 5; ++col) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < 7; ++row) {
            const bool on = (bits & (1U << row)) != 0;
            if (on) {
                fill_rect(x + col * scale, y + row * scale, scale, scale, fg);
            } else if (!transparent_bg) {
                fill_rect(x + col * scale, y + row * scale, scale, scale, bg);
            }
        }
    }
}

void Display::draw_text(int x, int y, const char* text, uint16_t fg, int scale) {
    if (!text) return;
    const int step = 6 * scale;
    int cx = x;
    while (*text) {
        draw_char(cx, y, *text++, fg, color::kBlack, scale, true);
        cx += step;
        if (cx >= kWidth) break;
    }
}

void Display::draw_text_clipped(int x, int y, int clip_x0, int clip_x1, const char* text, uint16_t fg) {
    if (!text || clip_x0 >= clip_x1) return;
    int cx = x;
    while (*text) {
        uint8_t uc = static_cast<uint8_t>(*text++);
        if (uc < 0x20 || uc > 0x7E) uc = '?';
        if (cx + 5 > clip_x0 && cx < clip_x1) {
            const uint8_t* glyph = kFont5x7[uc - 0x20];
            for (int col = 0; col < 5; ++col) {
                const int px = cx + col;
                if (px < clip_x0 || px >= clip_x1) continue;
                const uint8_t bits = glyph[col];
                for (int row = 0; row < 7; ++row) {
                    if (bits & (1U << row)) {
                        set_pixel(px, y + row, fg);
                    }
                }
            }
        }
        cx += 6;
        if (cx >= clip_x1) break;
    }
}

void Display::draw_text_centered(int cx, int y, const char* text, uint16_t fg, int scale) {
    if (!text) return;
    const int len = static_cast<int>(std::strlen(text));
    if (len == 0) return;
    const int width = len * 6 * scale - scale;
    draw_text(cx - width / 2, y, text, fg, scale);
}

void Display::draw_icon(int x, int y, Icon icon, uint16_t fg, int scale) {
    if (scale < 1) scale = 1;
    const uint8_t* glyph = kIcons5x7[static_cast<uint8_t>(icon)];
    for (int col = 0; col < 5; ++col) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < 7; ++row) {
            if (bits & (1U << row)) {
                fill_rect(x + col * scale, y + row * scale, scale, scale, fg);
            }
        }
    }
}

void Display::draw_softkey_gutter(const char* top_lbl, uint16_t top_col,
                                  const char* mid_lbl, uint16_t mid_col,
                                  const char* bot_lbl, uint16_t bot_col) {
    // 18px vertical softkey bar on right edge (x = 110..127), aligned to GPIO48/47/0
    constexpr int gx = 110;
    constexpr int gw = 18;
    fill_rect(gx, 0, gw, kHeight, color::kSoftkeyBg);
    draw_vline(gx, 0, kHeight, color::kDarkGray);

    // Subtle dividers separating Top (0..41), Mid (42..85), Bot (86..127)
    draw_hline(gx + 1, 42, gw - 1, color::kDarkGray);
    draw_hline(gx + 1, 86, gw - 1, color::kDarkGray);

    auto draw_slot = [&](int cy, const char* lbl, uint16_t col) {
        if (!lbl || lbl[0] == '\0') return;
        const int cx = gx + 1 + (gw - 1) / 2;
        if (std::strcmp(lbl, "^") == 0) {
            draw_icon(cx - 2, cy - 3, Icon::UP, col, 1);
        } else if (std::strcmp(lbl, "v") == 0) {
            draw_icon(cx - 2, cy - 3, Icon::DOWN, col, 1);
        } else if (std::strcmp(lbl, "<") == 0) {
            draw_icon(cx - 2, cy - 3, Icon::LEFT, col, 1);
        } else if (std::strcmp(lbl, "o") == 0) {
            draw_icon(cx - 2, cy - 3, Icon::DOT, col, 1);
        } else {
            draw_text_centered(cx, cy - 3, lbl, col, 1);
        }
    };

    draw_slot(21,  top_lbl, top_col);  // Top    -> GPIO48
    draw_slot(64,  mid_lbl, mid_col);  // Middle -> GPIO47
    draw_slot(107, bot_lbl, bot_col);  // Bottom -> GPIO0
}

esp_err_t Display::flush(uint16_t margin_fill) {
    const uint16_t pw = board::kPanelWidth;
    const uint16_t ph = board::kPanelHeight;
    const uint16_t fill_be = __builtin_bswap16(margin_fill);

    // Clear any extra border margin (e.g. GC9107 130x129 -> cols 128..129, row 128)
    if (pw > kWidth || ph > kHeight) {
        const size_t total = static_cast<size_t>(pw) * ph;
        for (size_t i = 0; i < total; ++i) {
            tx_buf_[i] = fill_be;
        }
    }

    // Rotate logical 128x128 canvas -90 deg onto physical panel:
    //   Logical (lx, ly) -> Physical (px = kBlitOffsetX + (127 - ly), py = kBlitOffsetY + lx)
    // Places physical button edge (py=128: GPIO0..47..48) on the RIGHT edge
    // with GPIO48 at Top-Right (ly~20), GPIO47 at Mid-Right (ly~64), GPIO0 at Bot-Right (ly~108).
    for (int ly = 0; ly < kHeight; ++ly) {
        const int px = board::kBlitOffsetX + (kHeight - 1) - ly;
        const uint16_t* src_row = &fb_[ly * kWidth];
        for (int lx = 0; lx < kWidth; ++lx) {
            const int py = board::kBlitOffsetY + lx;
            tx_buf_[py * pw + px] = __builtin_bswap16(src_row[lx]);
        }
    }

    set_window(board::kPanelOffsetX,
               board::kPanelOffsetY,
               board::kPanelOffsetX + pw - 1,
               board::kPanelOffsetY + ph - 1);

    send_cmd(0x2C);  // RAMWR
    gpio_set_level(board::kTftDcPin, 1);

    // Send full frame in <= 16 KB chunks (ESP32-S3 single SPI DMA transfer max is 32,768 bytes,
    // whereas GC9107 130x129x2 = 33,540 bytes!) keeping CS active across chunks.
    const uint8_t* ptr = reinterpret_cast<const uint8_t*>(tx_buf_);
    const size_t total_bytes = static_cast<size_t>(pw) * ph * sizeof(uint16_t);
    constexpr size_t kChunkBytes = 16384;

    esp_err_t err = spi_device_acquire_bus(spi_, portMAX_DELAY);
    if (err != ESP_OK) return err;

    size_t offset = 0;
    while (offset < total_bytes) {
        const size_t chunk = ((total_bytes - offset) > kChunkBytes) ? kChunkBytes : (total_bytes - offset);
        const bool last = (offset + chunk) >= total_bytes;
        spi_transaction_t t = {};
        t.flags = last ? 0 : SPI_TRANS_CS_KEEP_ACTIVE;
        t.length = chunk * 8;
        t.tx_buffer = ptr + offset;
        err = spi_device_transmit(spi_, &t);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "SPI pixel flush failed at offset %u: %s",
                     static_cast<unsigned>(offset), esp_err_to_name(err));
            break;
        }
        offset += chunk;
    }

    spi_device_release_bus(spi_);
    return err;
}

}  // namespace hal
