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

void render_screen(hal::Display& disp, const ble::UiStatus& st, const ble::PeerSnapshot& snap) {
    disp.clear(hal::color::kBlack);

    switch (st.state) {
        case ble::InspectorState::BOOTING:
        case ble::InspectorState::READY_ADV: {
            draw_header(disp, "BLEInspector", board::kBoardRev, hal::color::kCyan);
            disp.draw_text(4, 28, "BLE: Ready", hal::color::kGreen, 1);
            disp.draw_text(4, 44, "Pair in Settings:", hal::color::kWhite, 1);
            disp.draw_text(4, 57, "Bluetooth ->", hal::color::kGray, 1);
            disp.draw_text(4, 70, "BLEInspector", hal::color::kCyan, 1);
            if (!st.ignored_peer.empty()) {
                disp.draw_text(4, 86, "Skip last peer:", hal::color::kAmber, 1);
                disp.draw_text(4, 98, truncate_str(st.ignored_peer, 17).c_str(), hal::color::kGray, 1);
                disp.draw_text(4, 112, "Mid: allow same", hal::color::kDarkGray, 1);
            } else if (!st.local_mac.empty()) {
                disp.draw_text(4, 96, "Local MAC:", hal::color::kGray, 1);
                disp.draw_text(4, 108, st.local_mac.c_str(), hal::color::kDarkGray, 1);
            }
            disp.draw_softkey_gutter("", hal::color::kGray,
                                     st.ignored_peer.empty() ? "" : "ALL", hal::color::kAmber,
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
            draw_header(disp, "Pair Failed", "ERR", hal::color::kRed);
            disp.draw_text(4, 42, truncate_str(st.status_detail, 17).c_str(), hal::color::kRed, 1);
            disp.draw_text(4, 62, "Check passkey &", hal::color::kWhite, 1);
            disp.draw_text(4, 74, "try again.", hal::color::kWhite, 1);
            disp.draw_softkey_gutter("", hal::color::kGray,
                                     "NEW", hal::color::kAmber,
                                     "", hal::color::kGray);
            break;
        }

        case ble::InspectorState::CAPTURED: {
            draw_header(disp, "Captured!", "JSON", hal::color::kGreen);

            int y = 23;
            std::string name = snap.device_name.empty() ? "(no GAP name)" : snap.device_name;
            disp.draw_text(4, y, truncate_str(name, 17).c_str(), hal::color::kWhite, 1);
            y += 13;

            // Identity MAC
            disp.draw_text(4, y, snap.smp.id_addr.to_mac_string().c_str(), hal::color::kCyan, 1);
            y += 12;

            // IRK summary
            if (snap.smp.irk_present) {
                std::string b64 = ble::bytes_to_b64_le(snap.smp.irk, 16);
                char line[24];
                std::snprintf(line, sizeof(line), "IRK:%s..", b64.substr(0, 9).c_str());
                disp.draw_text(4, y, line, hal::color::kGreen, 1);
                y += 11;
                disp.draw_text(4, y, snap.smp.irk_verified ? "RPA: Verified" : "RPA: Unchecked",
                               snap.smp.irk_verified ? hal::color::kGreen : hal::color::kAmber, 1);
            } else {
                disp.draw_text(4, y, "IRK: None", hal::color::kAmber, 1);
                y += 11;
            }
            y += 12;

            // Link Layer summary
            char ll_line[24];
            if (snap.ll.ll_ver_valid) {
                std::snprintf(ll_line, sizeof(ll_line), "BT%s ID:%04X",
                              ble::bt_version_str(snap.ll.ll_version), snap.ll.ll_company_id);
            } else {
                std::snprintf(ll_line, sizeof(ll_line), "MTU:%u PHY:%s",
                              snap.ll.mtu, ble::phy_str(snap.ll.tx_phy));
            }
            disp.draw_text(4, y, ll_line, hal::color::kWhite, 1);
            y += 12;

            char rssi_line[24];
            std::snprintf(rssi_line, sizeof(rssi_line), "%ddBm  MTU:%u",
                          snap.ll.rssi_valid ? snap.ll.rssi_dbm : 0, snap.ll.mtu);
            disp.draw_text(4, y, rssi_line, hal::color::kGray, 1);
            y += 12;

            // GATT summary
            char gatt_line[24];
            std::snprintf(gatt_line, sizeof(gatt_line), "GATT: %u svcs%s",
                          static_cast<unsigned>(snap.services.size()),
                          snap.has_ancs ? " iOS" : "");
            disp.draw_text(4, y, gatt_line, hal::color::kPurple, 1);

            disp.draw_softkey_gutter("", hal::color::kGray,
                                     "NEW", hal::color::kAmber,
                                     "LOG", hal::color::kCyan);
            break;
        }
    }

    disp.flush(hal::color::kBlack);
}

void update_led_for_state(hal::RgbLed& led, ble::InspectorState st) {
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
            led.set_rgb(56, 0, 0);     // Red
            break;
    }
}

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "BLEInspector Phase 2 starting (%s %s)", board::kBoardName, board::kBoardRev);

    static hal::Display display;
    static hal::Buttons buttons;
    static hal::RgbLed  led;
    static ble::BleInspector inspector;

    ESP_ERROR_CHECK(led.init());
    ESP_ERROR_CHECK(buttons.init());
    ESP_ERROR_CHECK(display.init());

    ble::UiStatus last_status{};
    ble::PeerSnapshot snap{};
    update_led_for_state(led, ble::InspectorState::BOOTING);
    render_screen(display, last_status, snap);

    ESP_ERROR_CHECK(inspector.init());

    int64_t fail_shown_ms = 0;

    while (true) {
        ble::UiStatus cur = inspector.get_ui_status();
        bool need_redraw = (cur.state_seq != last_status.state_seq);

        if (need_redraw) {
            if (cur.state == ble::InspectorState::CAPTURED) {
                inspector.copy_snapshot(snap);
            } else if (cur.state == ble::InspectorState::READY_ADV) {
                snap.clear();
            } else if (cur.state == ble::InspectorState::PAIR_FAILED) {
                fail_shown_ms = esp_timer_get_time() / 1000;
            }
            update_led_for_state(led, cur.state);
            render_screen(display, cur, snap);
            last_status = cur;
        }

        // Auto-recover from PAIR_FAILED after 2.5 s
        if (cur.state == ble::InspectorState::PAIR_FAILED &&
            ((esp_timer_get_time() / 1000) - fail_shown_ms) >= 2500) {
            inspector.start_new_capture();
        }

        hal::ButtonEvent ev;
        if (buttons.poll(ev)) {
            if (ev.action == hal::ButtonAction::SHORT_PRESS) {
                if (cur.state == ble::InspectorState::CAPTURED) {
                    if (ev.id == hal::ButtonId::MID) {
                        ESP_LOGI(TAG, "User pressed NEW -> restarting capture");
                        inspector.start_new_capture();
                    } else if (ev.id == hal::ButtonId::BOT && snap.valid) {
                        ESP_LOGI(TAG, "User pressed LOG -> re-emitting JSON report");
                        ble::print_json_report(snap);
                    }
                } else if (cur.state == ble::InspectorState::READY_ADV &&
                           ev.id == hal::ButtonId::MID && !cur.ignored_peer.empty()) {
                    inspector.clear_ignore_filter();
                } else if (cur.state == ble::InspectorState::PAIR_FAILED &&
                           ev.id == hal::ButtonId::MID) {
                    inspector.start_new_capture();
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
