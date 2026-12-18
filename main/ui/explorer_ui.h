#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ble/peer_model.h"
#include "hal/buttons.h"
#include "hal/display.h"

namespace ui {

enum class ExplorerAction : uint8_t {
    NONE = 0,
    NEW_CAPTURE,
    DUMP_JSON,
};

struct QrOption {
    std::string label;    // e.g. "Base64-LE (HA)", "Base64-BE", "Hex", "String"
    std::string payload;  // Exact string encoded into the QR code
};

struct TreeNode {
    enum class Kind : uint8_t {
        FOLDER = 0,
        DATUM,
        ACTION,
    };

    Kind kind = Kind::DATUM;
    std::string label;     // Shown in parent menu row
    std::string title;     // Shown in header when open
    std::string subtitle;  // 1-line metadata on datum screen
    std::string body;      // Text shown on datum screen (auto-wrapped & scrollable)
    uint16_t label_color = hal::color::kWhite;
    uint16_t subtitle_color = hal::color::kCyan;

    std::vector<TreeNode> children;      // For FOLDER
    std::vector<QrOption> qr_options;    // For DATUM
    ExplorerAction action = ExplorerAction::NONE;  // For ACTION
};

class ExplorerUi {
public:
    // Build the hierarchical tree from a newly captured PeerSnapshot
    void load_snapshot(const ble::PeerSnapshot& snap);
    void clear();
    bool has_data() const { return loaded_; }

    // Handle a button event; returns an action if user triggered New Capture / Dump JSON
    ExplorerAction handle_button(const hal::ButtonEvent& ev);

    // Advance marquee animation for long selected menu labels; returns true if redraw needed
    bool tick(int64_t now_ms);

    // Render current view (menu, datum, export submenu, or fullscreen QR) to display
    void render(hal::Display& disp) const;

    // Optional transient toast message (e.g. "JSON sent!")
    void set_toast(const std::string& msg) { toast_ = msg; }

private:
    enum class ViewMode : uint8_t {
        MENU = 0,
        DATUM,
        EXPORT_MENU,
        FULLSCREEN_QR,
    };

    struct Frame {
        const TreeNode* node = nullptr;
        int selected = 0;  // Includes virtual "< Back" at 0 for non-root folders
        int scroll_top = 0;
    };

    void build_wrapped_lines(const std::string& text, int max_chars);
    void enter_datum(const TreeNode* node);
    void show_qr(const std::string& payload);
    void pop_frame();
    void reset_marquee();
    int selected_label_max_shift() const;

    void render_menu(hal::Display& disp) const;
    void render_datum(hal::Display& disp) const;
    void render_export_menu(hal::Display& disp) const;
    void render_fullscreen_qr(hal::Display& disp) const;

    bool loaded_ = false;
    TreeNode root_;
    std::vector<Frame> stack_;
    ViewMode mode_ = ViewMode::MENU;

    // Active datum state
    const TreeNode* active_datum_ = nullptr;
    std::vector<std::string> wrapped_lines_;
    int datum_scroll_ = 0;

    // Active export submenu state
    int export_selected_ = 0;  // 0 = "< Back", 1..N = qr_options[i-1]

    // Active fullscreen QR state
    std::string qr_payload_;
    bool qr_valid_ = false;
    int qr_size_ = 0;
    std::vector<uint8_t> qr_modules_;  // qrcodegen buffer

    // Smooth horizontal marquee state for the highlighted menu row
    int64_t marquee_start_ms_ = 0;
    int marquee_px_ = 0;

    std::string toast_;
};

}  // namespace ui
