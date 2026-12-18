#include <cstdio>
#include <cstring>
#include <string>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ble/ble_inspector.h"
#include "ble/peer_model.h"
#include "boards/board_config.h"
#include "hal/buttons.h"
#include "hal/display.h"
#include "hal/rgb_led.h"
#include "ui/explorer_ui.h"

static const char* TAG = "bleinspector";

namespace {

std::string truncate_str(const std::string& s, size_t max_len) {
    if (s.size() <= max_len) return s;
    if (max_len <= 2) return s.substr(0, max_len);
    return s.substr(0, max_len - 2) + "..";
}

void draw_header(hal::Display& disp, const char* title, const char* right_badge, uint16_t title_col) {
    disp.fill_rect(0, 0, 110, 17, hal::color::kHeaderBg);
    disp.draw_text(4, 5, title, title_col, 1);
    if (right_badge && right_badge[0] != '\0') {
        const int w = static_cast<int>(std::strlen(right_badge)) * 6;
        disp.draw_text(107 - w, 5, right_badge, hal::color::kGray, 1);
    }
    disp.draw_hline(0, 17, 110, hal::color::kDarkGray);
}

void render_status_screen(hal::Display& disp, const ble::UiStatus& st, bool unpair_modal) {
    disp.clear(hal::color::kBlack);

    // Modal unpair notice after "New Capture" — stays on screen until user taps OK (47)
    if (unpair_modal && st.state != ble::InspectorState::INSPECTING &&
        st.state != ble::InspectorState::CAPTURED) {
        draw_header(disp, "Unpair Device", "", hal::color::kAmber);
        disp.draw_text(4, 24, "Cancel pairing", hal::color::kWhite, 1);
        disp.draw_text(4, 36, "on old device", hal::color::kWhite, 1);
        disp.draw_text(4, 48, "to auto-forget.", hal::color::kAmber, 1);

        if (st.state == ble::InspectorState::PASSKEY_PROMPT && !st.passkey.empty()) {
            std::string pretty = st.passkey;
            if (pretty.size() == 6) pretty = pretty.substr(0, 3) + " " + pretty.substr(3, 3);
            disp.draw_hline(0, 64, 110, hal::color::kDarkGray);
            disp.draw_text(4, 70, "If new device:", hal::color::kGray, 1);
            disp.draw_text_centered(55, 84, pretty.c_str(), hal::color::kCyan, 2);
            disp.draw_text(4, 108, "Press OK when done", hal::color::kGreen, 1);
        } else {
            disp.draw_hline(0, 68, 110, hal::color::kDarkGray);
            disp.draw_text(4, 78, "Tap CANCEL on", hal::color::kGray, 1);
            disp.draw_text(4, 90, "re-pair popup,", hal::color::kGray, 1);
            disp.draw_text(4, 106, "then press OK.", hal::color::kGreen, 1);
        }
        disp.draw_softkey_gutter("", hal::color::kGray,
                                 "OK", hal::color::kGreen,
                                 "", hal::color::kGray);
        disp.flush(hal::color::kBlack);
        return;
    }

    switch (st.state) {
        case ble::InspectorState::BOOTING:
        case ble::InspectorState::READY_ADV: {
            draw_header(disp, "BLEInspector", board::kBoardRev, hal::color::kCyan);
            disp.draw_text(4, 28, "BLE: Ready", hal::color::kGreen, 1);
            disp.draw_text(4, 44, "Pair in Settings:", hal::color::kWhite, 1);
            disp.draw_text(4, 57, "Bluetooth ->", hal::color::kGray, 1);
            disp.draw_text(4, 70, "BLEInspector", hal::color::kCyan, 1);
            if (!st.local_mac.empty()) {
                disp.draw_text(4, 96, "Local MAC:", hal::color::kGray, 1);
                disp.draw_text(4, 108, st.local_mac.c_str(), hal::color::kDarkGray, 1);
            }
            disp.draw_softkey_gutter("", hal::color::kGray,
                                     "", hal::color::kGray,
                                     "", hal::color::kGray);
            break;
        }

        case ble::InspectorState::CONNECTING: {
            draw_header(disp, "BLEInspector", "LINK", hal::color::kPurple);
            disp.draw_text(4, 38, "Peer connected!", hal::color::kWhite, 1);
            disp.draw_text(4, 56, "Starting MITM", hal::color::kCyan, 1);
            disp.draw_text(4, 68, "pairing...", hal::color::kCyan, 1);
            disp.draw_softkey_gutter("", hal::color::kGray,
                                     "", hal::color::kGray,
                                     "", hal::color::kGray);
            break;
        }

        case ble::InspectorState::PASSKEY_PROMPT: {
            draw_header(disp, "Pair Code", "MITM", hal::color::kCyan);
            std::string pretty = st.passkey;
            if (pretty.size() == 6) {
                pretty = pretty.substr(0, 3) + " " + pretty.substr(3, 3);
            }
            disp.draw_text_centered(55, 42, pretty.c_str(), hal::color::kWhite, 2);
            disp.draw_text_centered(55, 76, st.status_detail.c_str(), hal::color::kGreen, 1);
            disp.draw_text_centered(55, 94, "BLEInspector", hal::color::kGray, 1);
            disp.draw_softkey_gutter("", hal::color::kGray,
                                     "", hal::color::kGray,
                                     "", hal::color::kGray);
            break;
        }

        case ble::InspectorState::INSPECTING: {
            draw_header(disp, "Inspecting", "BLE", hal::color::kPurple);
            disp.draw_text(4, 34, "Pairing OK!", hal::color::kGreen, 1);
            disp.draw_text(4, 52, "Reading:", hal::color::kWhite, 1);
            disp.draw_text(8, 66, "- SMP keys", hal::color::kCyan, 1);
            disp.draw_text(8, 78, "- Link Layer", hal::color::kCyan, 1);
            disp.draw_text(8, 90, "- GATT tree", hal::color::kCyan, 1);
            disp.draw_softkey_gutter("", hal::color::kGray,
                                     "", hal::color::kGray,
                                     "", hal::color::kGray);
            break;
        }

        case ble::InspectorState::PAIR_FAILED: {
            draw_header(disp, "Pair Canceled", "", hal::color::kAmber);
            disp.draw_text(4, 40, truncate_str(st.status_detail, 17).c_str(), hal::color::kAmber, 1);
            disp.draw_text(4, 62, "Ready to pair", hal::color::kWhite, 1);
            disp.draw_text(4, 74, "next device...", hal::color::kGray, 1);
            disp.draw_softkey_gutter("", hal::color::kGray,
                                     "OK", hal::color::kGreen,
                                     "", hal::color::kGray);
            break;
        }

        case ble::InspectorState::CAPTURED:
            break;
    }

    disp.flush(hal::color::kBlack);
}

void update_led(hal::RgbLed& led, ble::InspectorState st, bool unpair_hint_active) {
    if (unpair_hint_active && st != ble::InspectorState::CAPTURED &&
        st != ble::InspectorState::INSPECTING) {
        led.set_rgb(52, 26, 0);  // Amber during 5s unpair prompt
        return;
    }
    switch (st) {
        case ble::InspectorState::BOOTING:
            led.set_rgb(24, 24, 24);
            break;
        case ble::InspectorState::READY_ADV:
            led.set_rgb(0, 48, 8);     // Green
            break;
        case ble::InspectorState::CONNECTING:
        case ble::InspectorState::PASSKEY_PROMPT:
        case ble::InspectorState::INSPECTING:
            led.set_rgb(40, 0, 56);    // Purple
            break;
        case ble::InspectorState::CAPTURED:
            led.set_rgb(0, 36, 56);    // Cyan
            break;
        case ble::InspectorState::PAIR_FAILED:
            led.set_rgb(52, 26, 0);    // Amber
            break;
    }
}

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "BLEInspector starting (%s %s)", board::kBoardName, board::kBoardRev);

    static hal::Display display;
    static hal::Buttons buttons;
    static hal::RgbLed  led;
    static ble::BleInspector inspector;
    static ui::ExplorerUi explorer;

    ESP_ERROR_CHECK(led.init());
    ESP_ERROR_CHECK(buttons.init());
    ESP_ERROR_CHECK(display.init());

    ble::UiStatus last_status{};
    static ble::PeerSnapshot snap;
    snap.clear();
    update_led(led, ble::InspectorState::BOOTING, false);
    render_status_screen(display, last_status, false);

    ESP_ERROR_CHECK(inspector.init());

    int64_t fail_shown_ms = 0;
    bool unpair_modal = false;
    bool last_unpair_modal = false;

    while (true) {
        const int64_t now_ms = esp_timer_get_time() / 1000;
        ble::UiStatus cur = inspector.get_ui_status();

        bool need_redraw = (cur.state_seq != last_status.state_seq) ||
                           (unpair_modal != last_unpair_modal);

        if (cur.state_seq != last_status.state_seq) {
            if (cur.state == ble::InspectorState::CAPTURED) {
                unpair_modal = false;
                if (inspector.copy_snapshot(snap)) {
                    explorer.load_snapshot(snap);
                }
            } else if (cur.state == ble::InspectorState::INSPECTING) {
                unpair_modal = false;
            } else if (cur.state == ble::InspectorState::READY_ADV) {
                snap.clear();
                explorer.clear();
            } else if (cur.state == ble::InspectorState::PAIR_FAILED) {
                fail_shown_ms = now_ms;
            }
            last_status = cur;
        }

        if (need_redraw) {
            last_unpair_modal = unpair_modal;
            update_led(led, cur.state, unpair_modal);
            if (cur.state == ble::InspectorState::CAPTURED && explorer.has_data()) {
                explorer.render(display);
            } else {
                render_status_screen(display, cur, unpair_modal);
            }
        } else if (cur.state == ble::InspectorState::CAPTURED && explorer.has_data()) {
            if (explorer.tick(now_ms)) {
                explorer.render(display);
            }
        }

        // Auto-recover from PAIR_FAILED after 1.5 s (keeping unpair modal up until user hits OK)
        if (cur.state == ble::InspectorState::PAIR_FAILED &&
            (now_ms - fail_shown_ms) >= 1500) {
            inspector.start_new_capture();
        }

        hal::ButtonEvent ev;
        if (buttons.poll(ev)) {
            if (cur.state == ble::InspectorState::CAPTURED && explorer.has_data()) {
                ui::ExplorerAction act = explorer.handle_button(ev);
                if (act == ui::ExplorerAction::NEW_CAPTURE) {
                    ESP_LOGI(TAG, "New Capture requested -> showing unpair modal until OK");
                    unpair_modal = true;
                    explorer.clear();
                    snap.clear();
                    inspector.start_new_capture();
                } else if (act == ui::ExplorerAction::DUMP_JSON && snap.valid) {
                    ESP_LOGI(TAG, "Dumping JSON report over USB-C serial");
                    ble::print_json_report(snap);
                    explorer.set_toast("SENT!");
                    explorer.render(display);
                } else {
                    explorer.render(display);
                }
            } else if (ev.action == hal::ButtonAction::SHORT_PRESS && ev.id == hal::ButtonId::MID) {
                if (unpair_modal) {
                    unpair_modal = false;
                } else if (cur.state == ble::InspectorState::PAIR_FAILED) {
                    inspector.start_new_capture();
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
