#include <cstdio>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "boards/board_config.h"
#include "hal/buttons.h"
#include "hal/display.h"
#include "hal/rgb_led.h"

static const char* TAG = "bleinspector";

namespace {

struct LedPreset {
    const char* name;
    uint8_t r, g, b;
    uint16_t ui_col;
};

constexpr LedPreset kLedPresets[] = {
    {"GREEN",  0,  48,  8, hal::color::kGreen},
    {"PURPLE", 40,  0, 56, hal::color::kPurple},
    {"CYAN",   0,  36, 56, hal::color::kCyan},
    {"AMBER",  52, 26,  0, hal::color::kAmber},
    {"RED",    52,  0,  0, hal::color::kRed},
};

constexpr int kNumLedPresets = sizeof(kLedPresets) / sizeof(kLedPresets[0]);

constexpr const char* kDemoItems[] = {
    "* Quick Access",
    "Security (SMP)",
    "Link Layer (LL)",
    "GATT Services",
    "New Capture",
};
constexpr int kNumDemoItems = sizeof(kDemoItems) / sizeof(kDemoItems[0]);

void render_bringup_screen(hal::Display& disp, int selected_idx, int led_idx,
                           const char* last_ev_text) {
    disp.clear(hal::color::kBlack);

    // Header bar (x=1..109)
    disp.fill_rect(1, 1, 109, 17, hal::color::kHeaderBg);
    disp.draw_text(4, 6, "BLEInspector", hal::color::kCyan, 1);
    disp.draw_text(80, 6, "v1.1", hal::color::kGray, 1);

    // Mock root tree (verifies -90° rotation, typography, and Top/Bot selection)
    for (int i = 0; i < kNumDemoItems; ++i) {
        const int y = 22 + i * 14;
        const bool sel = (i == selected_idx);
        if (sel) {
            disp.fill_rect(2, y - 2, 106, 12, hal::color::kSelectBg);
        }
        const uint16_t fg = sel ? hal::color::kWhite
                                : (i == 0 ? hal::color::kAmber : hal::color::kGray);
        disp.draw_text(6, y, kDemoItems[i], fg, 1);
    }

    // Bottom status area: LED color + last button event
    disp.draw_hline(1, 95, 109, hal::color::kDarkGray);
    char led_line[32];
    std::snprintf(led_line, sizeof(led_line), "LED: %s", kLedPresets[led_idx].name);
    disp.draw_text(5, 100, led_line, kLedPresets[led_idx].ui_col, 1);
    disp.draw_text(5, 113, last_ev_text, hal::color::kWhite, 1);

    // Right-hand softkey bar aligned physically with GPIO48 (Top), GPIO47 (Mid), GPIO0 (Bot)
    disp.draw_softkey_gutter("^", hal::color::kCyan,
                             "o", hal::color::kGreen,
                             "v", hal::color::kCyan);

    // Crisp 1px border around all 4 outer edges of the full 128x128 display
    disp.draw_rect(0, 0, hal::Display::kWidth, hal::Display::kHeight, hal::color::kGray);

    disp.flush(hal::color::kBlack);
}

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "BLEInspector Phase 1 Hardware Bring-Up (%s %s)",
             board::kBoardName, board::kBoardRev);

    static hal::Display display;
    static hal::Buttons buttons;
    static hal::RgbLed  led;

    ESP_ERROR_CHECK(led.init());
    ESP_ERROR_CHECK(buttons.init());
    ESP_ERROR_CHECK(display.init());

    int selected = 0;
    int led_idx = 0;
    char last_ev[32] = "Press 48/47/0";

    const auto& preset0 = kLedPresets[led_idx];
    led.set_rgb(preset0.r, preset0.g, preset0.b);
    render_bringup_screen(display, selected, led_idx, last_ev);

    while (true) {
        hal::ButtonEvent ev;
        if (buttons.poll(ev)) {
            const char* btn_name = (ev.id == hal::ButtonId::TOP) ? "TOP 48"
                                 : (ev.id == hal::ButtonId::MID) ? "MID 47"
                                                                 : "BOT 0";
            const char* act_name = (ev.action == hal::ButtonAction::LONG_PRESS) ? "LONG" : "SHORT";
            std::snprintf(last_ev, sizeof(last_ev), "%s: %s", btn_name, act_name);
            ESP_LOGI(TAG, "Button event: %s", last_ev);

            if (ev.id == hal::ButtonId::TOP && ev.action == hal::ButtonAction::SHORT_PRESS) {
                selected = (selected + kNumDemoItems - 1) % kNumDemoItems;
            } else if (ev.id == hal::ButtonId::BOT && ev.action == hal::ButtonAction::SHORT_PRESS) {
                selected = (selected + 1) % kNumDemoItems;
            } else if (ev.id == hal::ButtonId::MID && ev.action == hal::ButtonAction::SHORT_PRESS) {
                led_idx = (led_idx + 1) % kNumLedPresets;
                const auto& p = kLedPresets[led_idx];
                led.set_rgb(p.r, p.g, p.b);
            }

            render_bringup_screen(display, selected, led_idx, last_ev);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
