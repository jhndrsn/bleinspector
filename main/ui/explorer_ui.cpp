#include "ui/explorer_ui.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "esp_timer.h"
#include "ui/qrcodegen.h"

namespace ui {

static const char* TAG = "explorer_ui";

namespace {

std::string clip_text(const std::string& s, size_t max_len) {
    if (s.size() <= max_len) return s;
    if (max_len <= 2) return s.substr(0, max_len);
    return s.substr(0, max_len - 2) + "..";
}

void draw_header_bar(hal::Display& disp, const std::string& title, const std::string& right,
                     uint16_t title_col) {
    disp.fill_rect(0, 0, 110, 17, hal::color::kHeaderBg);
    const size_t right_w = right.empty() ? 0 : (right.size() * 6 + 4);
    const size_t max_title_chars = (right_w < 104) ? ((104 - right_w) / 6) : 10;
    disp.draw_text(3, 5, clip_text(title, max_title_chars).c_str(), title_col, 1);
    if (!right.empty()) {
        const int rx = 107 - static_cast<int>(right.size()) * 6;
        disp.draw_text(rx, 5, right.c_str(), hal::color::kGray, 1);
    }
    disp.draw_hline(0, 17, 110, hal::color::kDarkGray);
}

TreeNode make_text_datum(const std::string& label, const std::string& title,
                         const std::string& subtitle, const std::string& body,
                         const std::string& qr_string,
                         uint16_t label_col = hal::color::kWhite,
                         uint16_t sub_col = hal::color::kCyan) {
    TreeNode n;
    n.kind = TreeNode::Kind::DATUM;
    n.label = label;
    n.title = title;
    n.subtitle = subtitle;
    n.body = body;
    n.label_color = label_col;
    n.subtitle_color = sub_col;
    if (!qr_string.empty()) {
        n.qr_options.push_back({"String", qr_string});
    }
    return n;
}

TreeNode make_key_datum(const std::string& label, const std::string& title,
                        const std::string& subtitle, const uint8_t key_le[16],
                        uint16_t label_col = hal::color::kGreen,
                        uint16_t sub_col = hal::color::kGreen) {
    const std::string b64_le = ble::bytes_to_b64_le(key_le, 16);
    const std::string b64_be = ble::bytes_to_b64_be(key_le, 16);
    const std::string hex_be = ble::bytes_to_hex_be(key_le, 16);

    TreeNode n;
    n.kind = TreeNode::Kind::DATUM;
    n.label = label;
    n.title = title;
    n.subtitle = subtitle;
    n.body = "B64-LE (HA):\n" + b64_le + "\n\nHex (BE):\n" + hex_be + "\n\nB64-BE:\n" + b64_be;
    n.label_color = label_col;
    n.subtitle_color = sub_col;
    n.qr_options.push_back({"Base64-LE (HA)", b64_le});
    n.qr_options.push_back({"Base64-BE", b64_be});
    n.qr_options.push_back({"Hex (BE)", hex_be});
    return n;
}

std::string short_uuid_label(const std::string& uuid_str, uint16_t uuid16) {
    if (uuid16 != 0) return uuid_str;
    if (uuid_str.size() >= 8) return uuid_str.substr(0, 8) + "..";
    return uuid_str;
}

}  // namespace

void ExplorerUi::clear() {
    loaded_ = false;
    root_ = TreeNode{};
    stack_.clear();
    mode_ = ViewMode::MENU;
    active_datum_ = nullptr;
    wrapped_lines_.clear();
    datum_scroll_ = 0;
    export_selected_ = 0;
    qr_payload_.clear();
    qr_valid_ = false;
    qr_size_ = 0;
    qr_modules_.clear();
    marquee_start_ms_ = 0;
    marquee_px_ = 0;
    toast_.clear();
}

void ExplorerUi::reset_marquee() {
    marquee_start_ms_ = esp_timer_get_time() / 1000;
    marquee_px_ = 0;
}

int ExplorerUi::selected_label_max_shift() const {
    if (!loaded_ || stack_.empty()) return 0;

    std::string text;
    int avail_px = 102;  // x=4..106

    if (mode_ == ViewMode::MENU) {
        const Frame& f = stack_.back();
        const bool has_back = (stack_.size() > 1);
        if (has_back && f.selected == 0) return 0;
        const int child_idx = has_back ? (f.selected - 1) : f.selected;
        if (child_idx < 0 || child_idx >= static_cast<int>(f.node->children.size())) return 0;
        const TreeNode& child = f.node->children[child_idx];
        text = child.label;
        if (child.kind == TreeNode::Kind::FOLDER) {
            avail_px = 96;  // Leave clean space for right chevron icon at x=102
        }
    } else if (mode_ == ViewMode::EXPORT_MENU) {
        if (!active_datum_ || export_selected_ <= 0) return 0;
        const int opt_idx = export_selected_ - 1;
        if (opt_idx >= static_cast<int>(active_datum_->qr_options.size())) return 0;
        text = active_datum_->qr_options[opt_idx].label;
    } else {
        return 0;
    }

    const int text_px = static_cast<int>(text.size()) * 6 - 1;
    if (text_px <= avail_px) return 0;
    return (text_px - avail_px) + 6;
}

bool ExplorerUi::tick(int64_t now_ms) {
    const int max_shift = selected_label_max_shift();
    if (max_shift <= 0) {
        if (marquee_px_ != 0) {
            marquee_px_ = 0;
            return true;
        }
        return false;
    }

    if (marquee_start_ms_ == 0) marquee_start_ms_ = now_ms;
    constexpr int64_t kStartHoldMs = 750;
    constexpr int64_t kEndHoldMs   = 950;
    constexpr int64_t kMsPer2Px    = 70;  // ~28 px/sec smooth scroll

    const int steps = (max_shift + 1) / 2;
    const int64_t scroll_ms = static_cast<int64_t>(steps) * kMsPer2Px;
    const int64_t cycle_ms = kStartHoldMs + scroll_ms + kEndHoldMs;
    const int64_t elapsed = (now_ms >= marquee_start_ms_) ? ((now_ms - marquee_start_ms_) % cycle_ms) : 0;

    int target_px = 0;
    if (elapsed < kStartHoldMs) {
        target_px = 0;
    } else if (elapsed < kStartHoldMs + scroll_ms) {
        const int step = static_cast<int>((elapsed - kStartHoldMs) / kMsPer2Px);
        target_px = std::min(max_shift, step * 2);
    } else {
        target_px = max_shift;
    }

    if (target_px != marquee_px_) {
        marquee_px_ = target_px;
        return true;
    }
    return false;
}

void ExplorerUi::load_snapshot(const ble::PeerSnapshot& snap) {
    clear();

    const std::string peer_title = snap.device_name.empty()
                                       ? snap.smp.id_addr.to_mac_string()
                                       : snap.device_name;
    root_.kind = TreeNode::Kind::FOLDER;
    root_.label = "Root";
    root_.title = peer_title;

    // Pre-build reusable key/identity datums so Quick Access & protocol layers stay consistent
    const std::string id_mac = snap.smp.id_addr.to_mac_string();
    const std::string ota_mac = snap.smp.ota_addr.to_mac_string();

    TreeNode irk_node;
    if (snap.smp.irk_present) {
        irk_node = make_key_datum("Identity Resolving Key (IRK)", "IRK (128-bit)",
                                  snap.smp.irk_verified ? "RPA: Verified OK" : "RPA: Not checked",
                                  snap.smp.irk,
                                  hal::color::kGreen,
                                  snap.smp.irk_verified ? hal::color::kGreen : hal::color::kAmber);
    } else {
        irk_node = make_text_datum("Identity Resolving Key (IRK)", "IRK", "Not distributed",
                                   "Peer did not send an IRK during pairing.", "",
                                   hal::color::kAmber, hal::color::kAmber);
    }

    TreeNode id_mac_node = make_text_datum(
        "Identity Address (MAC)", "Identity Address",
        snap.smp.id_addr.type_string(),
        id_mac + "\n\nType:\n" + snap.smp.id_addr.type_string(),
        id_mac, hal::color::kCyan, hal::color::kCyan);

    TreeNode name_node = make_text_datum(
        "Device Name (GAP)", "GAP Device Name",
        "UUID 0x2A00",
        snap.device_name.empty() ? "(not exposed by peer)" : snap.device_name,
        snap.device_name, hal::color::kWhite, hal::color::kCyan);

    char ver_buf[64];
    if (snap.ll.ll_ver_valid) {
        std::snprintf(ver_buf, sizeof(ver_buf), "BT %s (0x%02X)\nCompany: 0x%04X\nSubver: 0x%04X",
                      ble::bt_version_str(snap.ll.ll_version), snap.ll.ll_version,
                      snap.ll.ll_company_id, snap.ll.ll_subversion);
    } else {
        std::snprintf(ver_buf, sizeof(ver_buf), "Unavailable");
    }
    char ver_qr[48];
    std::snprintf(ver_qr, sizeof(ver_qr), "BT %s Company=0x%04X Subver=0x%04X",
                  snap.ll.ll_ver_valid ? ble::bt_version_str(snap.ll.ll_version) : "?",
                  snap.ll.ll_company_id, snap.ll.ll_subversion);
    TreeNode ll_ver_node = make_text_datum(
        "Bluetooth Version (LL)", "LL Version Info",
        snap.ll.ll_ver_valid ? (std::string("BT ") + ble::bt_version_str(snap.ll.ll_version)) : "N/A",
        ver_buf, ver_qr, hal::color::kWhite, hal::color::kCyan);

    char sec_summary[96];
    std::snprintf(sec_summary, sizeof(sec_summary),
                  "RSSI: %d dBm\nMTU: %u | PHY: %s\n%s | %s\nKey: %u-bit",
                  snap.ll.rssi_valid ? snap.ll.rssi_dbm : 0,
                  snap.ll.mtu,
                  snap.ll.phy_valid ? ble::phy_str(snap.ll.tx_phy) : "?",
                  snap.smp.secure_connections ? "Secure Conn" : "Legacy",
                  snap.smp.authenticated ? "MITM OK" : "No MITM",
                  static_cast<unsigned>(snap.smp.key_size) * 8);
    TreeNode rssi_sec_node = make_text_datum(
        "Radio & Security Summary", "Radio & Security",
        snap.smp.authenticated ? "MITM Verified" : "Unauthenticated",
        sec_summary, sec_summary, hal::color::kWhite,
        snap.smp.authenticated ? hal::color::kGreen : hal::color::kAmber);

    // ------------------------------------------------------------------------
    // 1. Quick Access (MVPs right at top of tree)
    // ------------------------------------------------------------------------
    {
        TreeNode quick;
        quick.kind = TreeNode::Kind::FOLDER;
        quick.label = "* Quick Access";
        quick.title = "Quick Access";
        quick.label_color = hal::color::kAmber;
        quick.children.push_back(name_node);
        quick.children.push_back(irk_node);
        quick.children.push_back(id_mac_node);
        quick.children.push_back(ll_ver_node);
        quick.children.push_back(rssi_sec_node);
        if (!snap.current_time.empty()) {
            quick.children.push_back(make_text_datum(
                "Peer Time", "Current Time", "UUID 0x2A2B",
                snap.current_time, snap.current_time, hal::color::kCyan, hal::color::kCyan));
        }
        if (snap.battery_pct != 0xFF) {
            char bbuf[16];
            std::snprintf(bbuf, sizeof(bbuf), "%u%%", snap.battery_pct);
            quick.children.push_back(make_text_datum(
                "Battery", "Battery Level", "UUID 0x2A19",
                bbuf, bbuf, hal::color::kGreen, hal::color::kGreen));
        }
        root_.children.push_back(std::move(quick));
    }

    // ------------------------------------------------------------------------
    // 2. Security (SMP) — Bluetooth Core Spec Vol 3, Part H
    // ------------------------------------------------------------------------
    {
        TreeNode smp_folder;
        smp_folder.kind = TreeNode::Kind::FOLDER;
        smp_folder.label = "Security (SMP)";
        smp_folder.title = "Security (SMP)";
        smp_folder.label_color = hal::color::kGreen;

        smp_folder.children.push_back(std::move(irk_node));
        smp_folder.children.push_back(std::move(id_mac_node));
        smp_folder.children.push_back(make_text_datum(
            "Over-the-Air Address (RPA)", "Over-the-Air MAC",
            snap.smp.ota_addr.type_string(),
            ota_mac + "\n\nType:\n" + snap.smp.ota_addr.type_string(),
            ota_mac, hal::color::kWhite, hal::color::kCyan));

        {
            std::string rpa_body = std::string("OTA: ") + ota_mac + "\n";
            if (!snap.smp.ota_addr.is_rpa()) {
                rpa_body += "OTA addr is not an RPA.";
            } else if (!snap.smp.irk_present) {
                rpa_body += "No IRK to verify.";
            } else if (snap.smp.irk_verified) {
                rpa_body += "AES-128 ah(IRK,prand)\nMATCHES OTA hash!";
            } else {
                rpa_body += "AES-128 ah(IRK,prand)\nMISMATCH!";
            }
            smp_folder.children.push_back(make_text_datum(
                "RPA Resolution Check", "RPA Resolution",
                snap.smp.irk_verified ? "Verified OK" : "Not Verified",
                rpa_body, snap.smp.irk_verified ? "VERIFIED" : "UNVERIFIED",
                snap.smp.irk_verified ? hal::color::kGreen : hal::color::kAmber,
                snap.smp.irk_verified ? hal::color::kGreen : hal::color::kAmber));
        }

        if (snap.smp.ltk_present) {
            smp_folder.children.push_back(make_key_datum(
                "Long Term Key (LTK)", "LTK (128-bit)", "Long Term Key",
                snap.smp.ltk, hal::color::kWhite, hal::color::kCyan));
        }
        if (snap.smp.csrk_present) {
            smp_folder.children.push_back(make_key_datum(
                "Signature Key (CSRK)", "CSRK (128-bit)", "Signing Key",
                snap.smp.csrk, hal::color::kWhite, hal::color::kCyan));
        } else {
            smp_folder.children.push_back(make_text_datum(
                "Signature Key (CSRK)", "CSRK", "Not distributed",
                "Peer did not send a CSRK.", "", hal::color::kGray, hal::color::kGray));
        }

        {
            char pbuf[128];
            std::snprintf(pbuf, sizeof(pbuf),
                          "Encrypted: %s\nMITM Auth: %s\nSecure Conn: %s\nBonded: %s\nKey Size: %u bytes",
                          snap.smp.encrypted ? "Yes" : "No",
                          snap.smp.authenticated ? "Yes" : "No",
                          snap.smp.secure_connections ? "Yes (P-256)" : "Legacy",
                          snap.smp.bonded ? "Yes" : "No",
                          snap.smp.key_size);
            smp_folder.children.push_back(make_text_datum(
                "Pairing Security Info", "SMP Security",
                snap.smp.secure_connections ? "LE Secure Conn" : "Legacy Pairing",
                pbuf, pbuf, hal::color::kWhite, hal::color::kCyan));
        }
        root_.children.push_back(std::move(smp_folder));
    }

    // ------------------------------------------------------------------------
    // 3. Link Layer (LL) — Bluetooth Core Spec Vol 6, Part B & Vol 4, Part E
    // ------------------------------------------------------------------------
    {
        TreeNode ll_folder;
        ll_folder.kind = TreeNode::Kind::FOLDER;
        ll_folder.label = "Link Layer (LL)";
        ll_folder.title = "Link Layer";
        ll_folder.label_color = hal::color::kCyan;

        ll_folder.children.push_back(std::move(ll_ver_node));

        {
            char cbuf[32];
            std::snprintf(cbuf, sizeof(cbuf), "0x%04X", snap.ll.ll_company_id);
            std::string body = std::string("SIG Company ID:\n") + cbuf + "\n\n(Vendor lookup\ncoming next!)";
            ll_folder.children.push_back(make_text_datum(
                "Company Identifier (SIG)", "LL Company ID", cbuf, body, cbuf, hal::color::kWhite, hal::color::kCyan));
        }
        {
            char rbuf[32];
            std::snprintf(rbuf, sizeof(rbuf), "%d dBm", snap.ll.rssi_valid ? snap.ll.rssi_dbm : 0);
            ll_folder.children.push_back(make_text_datum(
                "Signal Strength (RSSI)", "Signal Strength", rbuf,
                std::string("Measured RSSI:\n") + rbuf, rbuf, hal::color::kWhite, hal::color::kGreen));
        }
        {
            char mbuf[96];
            std::snprintf(mbuf, sizeof(mbuf),
                          "ATT MTU: %u bytes\n\nDLE TX: %u B (%uus)\nDLE RX: %u B (%uus)",
                          snap.ll.mtu,
                          snap.ll.dle_tx_octets, snap.ll.dle_tx_time,
                          snap.ll.dle_rx_octets, snap.ll.dle_rx_time);
            char mqr[48];
            std::snprintf(mqr, sizeof(mqr), "MTU=%u DLE=%u/%u",
                          snap.ll.mtu, snap.ll.dle_tx_octets, snap.ll.dle_rx_octets);
            ll_folder.children.push_back(make_text_datum(
                "Packet Size (MTU / DLE)", "ATT MTU / DLE",
                snap.ll.dle_valid ? "DLE Active" : "Default",
                mbuf, mqr, hal::color::kWhite, hal::color::kCyan));
        }
        {
            char pbuf[64];
            std::snprintf(pbuf, sizeof(pbuf), "TX PHY: %s\nRX PHY: %s",
                          snap.ll.phy_valid ? ble::phy_str(snap.ll.tx_phy) : "?",
                          snap.ll.phy_valid ? ble::phy_str(snap.ll.rx_phy) : "?");
            ll_folder.children.push_back(make_text_datum(
                "Radio Physical Layer (PHY)", "LE PHY",
                snap.ll.phy_valid ? ble::phy_str(snap.ll.tx_phy) : "?",
                pbuf, pbuf, hal::color::kWhite, hal::color::kCyan));
        }
        {
            char cpbuf[96];
            std::snprintf(cpbuf, sizeof(cpbuf),
                          "Interval: %.2f ms\nLatency: %u\nTimeout: %u ms\nInspect: %lu ms",
                          snap.ll.conn_itvl * 1.25,
                          snap.ll.conn_latency,
                          static_cast<unsigned>(snap.ll.supervision_timeout) * 10,
                          static_cast<unsigned long>(snap.inspect_duration_ms));
            ll_folder.children.push_back(make_text_datum(
                "Connection Parameters", "Connection Params", "GAP Link",
                cpbuf, cpbuf, hal::color::kWhite, hal::color::kCyan));
        }
        root_.children.push_back(std::move(ll_folder));
    }

    // ------------------------------------------------------------------------
    // 4. GATT Services — Bluetooth Core Spec Vol 3, Parts F & G
    // ------------------------------------------------------------------------
    {
        TreeNode gatt_folder;
        gatt_folder.kind = TreeNode::Kind::FOLDER;
        char gatt_lbl[32];
        std::snprintf(gatt_lbl, sizeof(gatt_lbl), "GATT Services (%u)",
                      static_cast<unsigned>(snap.services.size()));
        gatt_folder.label = gatt_lbl;
        gatt_folder.title = "GATT Services";
        gatt_folder.label_color = hal::color::kPurple;

        for (const auto& svc : snap.services) {
            TreeNode snode;
            snode.kind = TreeNode::Kind::FOLDER;
            char slbl[28];
            std::snprintf(slbl, sizeof(slbl), "%s (%u)",
                          short_uuid_label(svc.uuid_str, svc.uuid16).c_str(),
                          static_cast<unsigned>(svc.chars.size()));
            snode.label = slbl;
            snode.title = short_uuid_label(svc.uuid_str, svc.uuid16);
            snode.label_color = (svc.uuid16 != 0) ? hal::color::kWhite : hal::color::kPurple;

            // First entry inside each service: Service UUID & handle range datum
            {
                char shdr[48];
                std::snprintf(shdr, sizeof(shdr), "0x%04X..0x%04X", svc.start_handle, svc.end_handle);
                std::string sbody = "Service UUID:\n" + svc.uuid_str + "\n\nHandles:\n" + shdr;
                snode.children.push_back(make_text_datum(
                    "Service UUID", "GATT Service", shdr, sbody, svc.uuid_str,
                    hal::color::kCyan, hal::color::kGray));
            }

            for (const auto& ch : svc.chars) {
                TreeNode cnode;
                cnode.kind = TreeNode::Kind::DATUM;
                cnode.label = short_uuid_label(ch.uuid_str, ch.uuid16);
                cnode.title = short_uuid_label(ch.uuid_str, ch.uuid16);
                cnode.label_color = (ch.read_attempted && ch.read_status == 0 && !ch.value.empty())
                                        ? hal::color::kGreen
                                        : hal::color::kWhite;

                char sub[48];
                if (ch.read_attempted && ch.read_status == 0) {
                    std::snprintf(sub, sizeof(sub), "%s | %uB",
                                  ble::format_gatt_props(ch.properties).c_str(),
                                  static_cast<unsigned>(ch.value.size()));
                    cnode.subtitle_color = hal::color::kGreen;
                } else if (ch.read_attempted) {
                    std::snprintf(sub, sizeof(sub), "%s | err %d",
                                  ble::format_gatt_props(ch.properties).c_str(), ch.read_status);
                    cnode.subtitle_color = hal::color::kAmber;
                } else {
                    std::snprintf(sub, sizeof(sub), "Props: %s",
                                  ble::format_gatt_props(ch.properties).c_str());
                    cnode.subtitle_color = hal::color::kGray;
                }
                cnode.subtitle = sub;

                std::string body = "UUID:\n" + ch.uuid_str + "\n";
                if (ch.read_attempted && ch.read_status == 0) {
                    if (ch.value.empty()) {
                        body += "\nValue: (empty)";
                    } else {
                        const std::string hex = ble::bytes_to_hex_raw(ch.value.data(), ch.value.size());
                        const bool printable = ble::is_printable_ascii(ch.value.data(), ch.value.size());
                        if (printable) {
                            std::string txt(reinterpret_cast<const char*>(ch.value.data()), ch.value.size());
                            body += "\nText:\n" + txt + "\n\nHex:\n" + hex;
                            cnode.qr_options.push_back({"String", txt});
                        } else {
                            body += "\nHex:\n" + hex;
                        }
                        cnode.qr_options.push_back({"Hex", hex});
                        cnode.qr_options.push_back({"Base64-LE", ble::bytes_to_b64_le(ch.value.data(), ch.value.size())});
                        if (ch.value.size() <= 32) {
                            cnode.qr_options.push_back({"Base64-BE", ble::bytes_to_b64_be(ch.value.data(), ch.value.size())});
                        }
                    }
                }
                cnode.qr_options.push_back({"UUID", ch.uuid_str});
                cnode.body = std::move(body);
                snode.children.push_back(std::move(cnode));
            }

            gatt_folder.children.push_back(std::move(snode));
        }
        root_.children.push_back(std::move(gatt_folder));
    }

    // ------------------------------------------------------------------------
    // 5. Actions at bottom of root menu
    // ------------------------------------------------------------------------
    {
        TreeNode act;
        act.kind = TreeNode::Kind::ACTION;
        act.label = "New Capture";
        act.label_color = hal::color::kAmber;
        act.action = ExplorerAction::NEW_CAPTURE;
        root_.children.push_back(std::move(act));
    }
    {
        TreeNode act;
        act.kind = TreeNode::Kind::ACTION;
        act.label = "Dump JSON";
        act.label_color = hal::color::kGray;
        act.action = ExplorerAction::DUMP_JSON;
        root_.children.push_back(std::move(act));
    }

    stack_.push_back(Frame{&root_, 0, 0});
    mode_ = ViewMode::MENU;
    reset_marquee();
    loaded_ = true;
}

void ExplorerUi::build_wrapped_lines(const std::string& text, int max_chars) {
    wrapped_lines_.clear();
    if (max_chars < 1) max_chars = 1;
    std::string cur;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\n') {
            wrapped_lines_.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
            if (static_cast<int>(cur.size()) >= max_chars) {
                wrapped_lines_.push_back(cur);
                cur.clear();
            }
        }
    }
    if (!cur.empty() || wrapped_lines_.empty()) {
        wrapped_lines_.push_back(cur);
    }
}

void ExplorerUi::enter_datum(const TreeNode* node) {
    active_datum_ = node;
    datum_scroll_ = 0;
    build_wrapped_lines(node->body, 17);  // 17 chars * 6px = 102px inside 0..109 pane
    mode_ = ViewMode::DATUM;
}

void ExplorerUi::show_qr(const std::string& payload) {
    qr_payload_ = payload;
    qr_valid_ = false;
    qr_size_ = 0;

    // Max version 10 (57x57 modules -> 2px/module = 114x114 inside 128x128 with quiet zone)
    static constexpr int kMaxVer = 10;
    std::vector<uint8_t> temp_buf(qrcodegen_BUFFER_LEN_FOR_VERSION(kMaxVer));
    qr_modules_.assign(qrcodegen_BUFFER_LEN_FOR_VERSION(kMaxVer), 0);

    bool ok = qrcodegen_encodeText(payload.c_str(), temp_buf.data(), qr_modules_.data(),
                                   qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN, kMaxVer,
                                   qrcodegen_Mask_AUTO, true);
    if (ok) {
        qr_size_ = qrcodegen_getSize(qr_modules_.data());
        qr_valid_ = true;
        ESP_LOGI(TAG, "Generated QR (%dx%d) for %u-byte payload",
                 qr_size_, qr_size_, static_cast<unsigned>(payload.size()));
    } else {
        ESP_LOGW(TAG, "QR encode failed for %u-byte payload", static_cast<unsigned>(payload.size()));
    }
    mode_ = ViewMode::FULLSCREEN_QR;
}

void ExplorerUi::pop_frame() {
    if (stack_.size() > 1) {
        stack_.pop_back();
    }
    mode_ = ViewMode::MENU;
    reset_marquee();
}

ExplorerAction ExplorerUi::handle_button(const hal::ButtonEvent& ev) {
    if (!loaded_ || stack_.empty()) return ExplorerAction::NONE;
    toast_.clear();

    // 1. Fullscreen QR: ANY button press escapes cleanly back to the datum text screen
    if (mode_ == ViewMode::FULLSCREEN_QR) {
        mode_ = ViewMode::DATUM;
        return ExplorerAction::NONE;
    }

    // 2. QR Export Format Submenu
    if (mode_ == ViewMode::EXPORT_MENU) {
        if (!active_datum_) {
            mode_ = ViewMode::MENU;
            reset_marquee();
            return ExplorerAction::NONE;
        }
        const int count = 1 + static_cast<int>(active_datum_->qr_options.size());  // 0 = "< Back"
        if (ev.id == hal::ButtonId::MID && ev.action == hal::ButtonAction::LONG_PRESS) {
            mode_ = ViewMode::DATUM;
            return ExplorerAction::NONE;
        }
        if (ev.action != hal::ButtonAction::SHORT_PRESS) return ExplorerAction::NONE;

        if (ev.id == hal::ButtonId::TOP) {
            export_selected_ = (export_selected_ + count - 1) % count;
            reset_marquee();
        } else if (ev.id == hal::ButtonId::BOT) {
            export_selected_ = (export_selected_ + 1) % count;
            reset_marquee();
        } else if (ev.id == hal::ButtonId::MID) {
            if (export_selected_ == 0) {
                mode_ = ViewMode::DATUM;
            } else {
                show_qr(active_datum_->qr_options[export_selected_ - 1].payload);
            }
        }
        return ExplorerAction::NONE;
    }

    // 3. Leaf Datum Screen (Text-First: Top = < Back, Mid = QR, Bot = Scroll)
    if (mode_ == ViewMode::DATUM) {
        if (!active_datum_) {
            mode_ = ViewMode::MENU;
            reset_marquee();
            return ExplorerAction::NONE;
        }
        if (ev.id == hal::ButtonId::MID && ev.action == hal::ButtonAction::LONG_PRESS) {
            mode_ = ViewMode::MENU;
            active_datum_ = nullptr;
            reset_marquee();
            return ExplorerAction::NONE;
        }
        if (ev.action != hal::ButtonAction::SHORT_PRESS) return ExplorerAction::NONE;

        if (ev.id == hal::ButtonId::TOP) {
            mode_ = ViewMode::MENU;
            active_datum_ = nullptr;
            reset_marquee();
        } else if (ev.id == hal::ButtonId::MID) {
            if (active_datum_->qr_options.size() == 1) {
                show_qr(active_datum_->qr_options[0].payload);
            } else if (active_datum_->qr_options.size() > 1) {
                export_selected_ = 1;  // Default highlight on first format (e.g. Base64-LE (HA))
                mode_ = ViewMode::EXPORT_MENU;
                reset_marquee();
            }
        } else if (ev.id == hal::ButtonId::BOT) {
            constexpr int kVisibleLines = 8;
            const int max_scroll = std::max(0, static_cast<int>(wrapped_lines_.size()) - kVisibleLines);
            if (max_scroll > 0) {
                datum_scroll_ = (datum_scroll_ >= max_scroll) ? 0 : (datum_scroll_ + 1);
            }
        }
        return ExplorerAction::NONE;
    }

    // 4. Folder Menu Screen (Top = Up, Mid = Enter / Long = Back, Bot = Down)
    Frame& f = stack_.back();
    const bool has_back = (stack_.size() > 1);
    const int total = static_cast<int>(f.node->children.size()) + (has_back ? 1 : 0);
    if (total <= 0) return ExplorerAction::NONE;

    if (ev.id == hal::ButtonId::MID && ev.action == hal::ButtonAction::LONG_PRESS) {
        if (has_back) pop_frame();
        return ExplorerAction::NONE;
    }
    if (ev.action != hal::ButtonAction::SHORT_PRESS) return ExplorerAction::NONE;

    constexpr int kVisibleRows = 7;
    auto clamp_scroll = [&]() {
        if (f.selected < f.scroll_top) f.scroll_top = f.selected;
        if (f.selected >= f.scroll_top + kVisibleRows) f.scroll_top = f.selected - kVisibleRows + 1;
        if (f.scroll_top < 0) f.scroll_top = 0;
    };

    if (ev.id == hal::ButtonId::TOP) {
        f.selected = (f.selected + total - 1) % total;
        clamp_scroll();
        reset_marquee();
    } else if (ev.id == hal::ButtonId::BOT) {
        f.selected = (f.selected + 1) % total;
        clamp_scroll();
        reset_marquee();
    } else if (ev.id == hal::ButtonId::MID) {
        if (has_back && f.selected == 0) {
            pop_frame();
            return ExplorerAction::NONE;
        }
        const int child_idx = has_back ? (f.selected - 1) : f.selected;
        const TreeNode& child = f.node->children[child_idx];
        if (child.kind == TreeNode::Kind::FOLDER) {
            stack_.push_back(Frame{&child, 0, 0});
            mode_ = ViewMode::MENU;
            reset_marquee();
        } else if (child.kind == TreeNode::Kind::DATUM) {
            enter_datum(&child);
        } else if (child.kind == TreeNode::Kind::ACTION) {
            return child.action;
        }
    }
    return ExplorerAction::NONE;
}

void ExplorerUi::render(hal::Display& disp) const {
    if (!loaded_ || stack_.empty()) return;

    switch (mode_) {
        case ViewMode::MENU:
            render_menu(disp);
            break;
        case ViewMode::DATUM:
            render_datum(disp);
            break;
        case ViewMode::EXPORT_MENU:
            render_export_menu(disp);
            break;
        case ViewMode::FULLSCREEN_QR:
            render_fullscreen_qr(disp);
            break;
    }
}

void ExplorerUi::render_menu(hal::Display& disp) const {
    disp.clear(hal::color::kBlack);
    const Frame& f = stack_.back();
    const bool has_back = (stack_.size() > 1);
    const int total = static_cast<int>(f.node->children.size()) + (has_back ? 1 : 0);

    char pos_badge[32];
    if (!toast_.empty()) {
        std::snprintf(pos_badge, sizeof(pos_badge), "%s", toast_.c_str());
    } else {
        std::snprintf(pos_badge, sizeof(pos_badge), "%d/%d", f.selected + 1, total);
    }
    draw_header_bar(disp, f.node->title, pos_badge,
                    toast_.empty() ? hal::color::kCyan : hal::color::kGreen);

    constexpr int kVisibleRows = 7;
    constexpr int kRowPitch = 15;
    constexpr int kStartY = 21;

    for (int row = 0; row < kVisibleRows; ++row) {
        const int idx = f.scroll_top + row;
        if (idx >= total) break;
        const int y = kStartY + row * kRowPitch;
        const bool sel = (idx == f.selected);

        if (sel) {
            disp.fill_rect(1, y - 2, 108, 13, hal::color::kSelectBg);
        }

        if (has_back && idx == 0) {
            disp.draw_icon(4, y + 1, hal::Icon::LEFT, sel ? hal::color::kWhite : hal::color::kCyan, 1);
            disp.draw_text(12, y + 1, "Back", sel ? hal::color::kWhite : hal::color::kCyan, 1);
        } else {
            const TreeNode& child = f.node->children[has_back ? (idx - 1) : idx];
            const uint16_t fg = sel ? hal::color::kWhite : child.label_color;
            const bool is_folder = (child.kind == TreeNode::Kind::FOLDER);
            const int clip_x1 = is_folder ? 100 : 107;
            if (sel) {
                disp.draw_text_clipped(4 - marquee_px_, y + 1, 4, clip_x1, child.label.c_str(), fg);
            } else {
                const size_t max_chars = is_folder ? 16 : 17;
                disp.draw_text(4, y + 1, clip_text(child.label, max_chars).c_str(), fg, 1);
            }
            if (is_folder) {
                disp.draw_icon(102, y + 1, hal::Icon::RIGHT,
                               sel ? hal::color::kCyan : hal::color::kDarkGray, 1);
            }
        }
    }

    disp.draw_softkey_gutter("^", hal::color::kCyan,
                             "o", hal::color::kGreen,
                             "v", hal::color::kCyan);
    disp.flush(hal::color::kBlack);
}

void ExplorerUi::render_datum(hal::Display& disp) const {
    disp.clear(hal::color::kBlack);
    if (!active_datum_) return;

    constexpr int kVisibleLines = 8;
    const int total_lines = static_cast<int>(wrapped_lines_.size());
    const bool can_scroll = total_lines > kVisibleLines;

    char badge[32] = "";
    if (can_scroll) {
        std::snprintf(badge, sizeof(badge), "%d/%d", datum_scroll_ + 1,
                      total_lines - kVisibleLines + 1);
    }
    draw_header_bar(disp, active_datum_->title, badge, hal::color::kCyan);

    // Subtitle metadata line
    if (!active_datum_->subtitle.empty()) {
        disp.draw_text(3, 21, clip_text(active_datum_->subtitle, 17).c_str(),
                       active_datum_->subtitle_color, 1);
        disp.draw_hline(0, 31, 110, hal::color::kDarkGray);
    }

    const int start_y = active_datum_->subtitle.empty() ? 22 : 35;
    for (int i = 0; i < kVisibleLines; ++i) {
        const int li = datum_scroll_ + i;
        if (li >= total_lines) break;
        disp.draw_text(3, start_y + i * 11, wrapped_lines_[li].c_str(), hal::color::kWhite, 1);
    }

    const bool has_qr = !active_datum_->qr_options.empty();
    disp.draw_softkey_gutter("<", hal::color::kCyan,
                             has_qr ? "QR" : "", hal::color::kGreen,
                             can_scroll ? "v" : "", can_scroll ? hal::color::kCyan : hal::color::kDarkGray);
    disp.flush(hal::color::kBlack);
}

void ExplorerUi::render_export_menu(hal::Display& disp) const {
    disp.clear(hal::color::kBlack);
    if (!active_datum_) return;

    draw_header_bar(disp, "QR Format", clip_text(active_datum_->label, 6), hal::color::kGreen);

    const int count = 1 + static_cast<int>(active_datum_->qr_options.size());
    constexpr int kRowPitch = 16;
    constexpr int kStartY = 23;

    for (int idx = 0; idx < count && idx < 6; ++idx) {
        const int y = kStartY + idx * kRowPitch;
        const bool sel = (idx == export_selected_);
        if (sel) {
            disp.fill_rect(1, y - 2, 108, 14, hal::color::kSelectBg);
        }
        if (idx == 0) {
            disp.draw_icon(4, y + 1, hal::Icon::LEFT, sel ? hal::color::kWhite : hal::color::kCyan, 1);
            disp.draw_text(12, y + 1, "Back", sel ? hal::color::kWhite : hal::color::kCyan, 1);
        } else {
            const auto& opt = active_datum_->qr_options[idx - 1];
            const uint16_t fg = sel ? hal::color::kWhite : hal::color::kGreen;
            if (sel) {
                disp.draw_text_clipped(4 - marquee_px_, y + 1, 4, 107, opt.label.c_str(), fg);
            } else {
                disp.draw_text(4, y + 1, clip_text(opt.label, 17).c_str(), fg, 1);
            }
        }
    }

    disp.draw_softkey_gutter("^", hal::color::kCyan,
                             "o", hal::color::kGreen,
                             "v", hal::color::kCyan);
    disp.flush(hal::color::kBlack);
}

void ExplorerUi::render_fullscreen_qr(hal::Display& disp) const {
    if (!qr_valid_ || qr_size_ <= 0) {
        disp.clear(hal::color::kBlack);
        draw_header_bar(disp, "QR Error", "", hal::color::kRed);
        disp.draw_text(4, 46, "Payload too long", hal::color::kRed, 1);
        disp.draw_text(4, 64, "Press any key", hal::color::kGray, 1);
        disp.flush(hal::color::kBlack);
        return;
    }

    // Crisp full-screen black-on-white QR with clean white quiet zone on all 4 edges
    disp.clear(hal::color::kWhite);

    // Choose largest integer pixel scale leaving at least 4px quiet zone on each side
    int scale = 1;
    for (int s = 5; s >= 1; --s) {
        if (qr_size_ * s <= 120) {
            scale = s;
            break;
        }
    }

    const int qr_px = qr_size_ * scale;
    const int ox = (hal::Display::kWidth - qr_px) / 2;
    const int oy = (hal::Display::kHeight - qr_px) / 2;

    for (int y = 0; y < qr_size_; ++y) {
        for (int x = 0; x < qr_size_; ++x) {
            if (qrcodegen_getModule(qr_modules_.data(), x, y)) {
                disp.fill_rect(ox + x * scale, oy + y * scale, scale, scale, hal::color::kBlack);
            }
        }
    }

    // White margin_fill keeps GC9107 130x129 border spotless white too!
    disp.flush(hal::color::kWhite);
}

}  // namespace ui
