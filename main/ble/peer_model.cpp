#include "ble/peer_model.h"

#include <cstdio>
#include <cstring>
#include "mbedtls/aes.h"
#include "mbedtls/base64.h"

namespace ble {

std::string PeerAddress::to_mac_string() const {
    char buf[18];
    std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                  val[5], val[4], val[3], val[2], val[1], val[0]);
    return std::string(buf);
}

bool PeerAddress::is_rpa() const {
    // Random address with two MSBs == 0b01 (val[5] is MSB octet)
    return (type == 1 || type == 3) && ((val[5] & 0xC0) == 0x40);
}

const char* PeerAddress::type_string() const {
    if (type == 0 || type == 2) return "Public";
    const uint8_t top2 = (val[5] >> 6) & 0x03;
    switch (top2) {
        case 0b01: return "Random RPA";
        case 0b11: return "Random Static";
        case 0b00: return "Random NRPA";
        default:   return "Random";
    }
}

std::string bytes_to_hex_be(const uint8_t* le_bytes, size_t len) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        const uint8_t b = le_bytes[len - 1 - i];
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

std::string bytes_to_hex_raw(const uint8_t* bytes, size_t len) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        const uint8_t b = bytes[i];
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

static std::string base64_encode_raw(const uint8_t* data, size_t len) {
    if (len == 0) return {};
    size_t out_len = 0;
    const size_t cap = ((len + 2) / 3) * 4 + 1;
    std::string out(cap, '\0');
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(out.data()), cap, &out_len,
                              data, len) != 0) {
        return {};
    }
    out.resize(out_len);
    return out;
}

std::string bytes_to_b64_le(const uint8_t* le_bytes, size_t len) {
    // Raw wire/little-endian order (matches Apple Keychain & Home Assistant private_ble_device)
    return base64_encode_raw(le_bytes, len);
}

std::string bytes_to_b64_be(const uint8_t* le_bytes, size_t len) {
    std::vector<uint8_t> be(len);
    for (size_t i = 0; i < len; ++i) {
        be[i] = le_bytes[len - 1 - i];
    }
    return base64_encode_raw(be.data(), be.size());
}

bool is_printable_ascii(const uint8_t* data, size_t len) {
    if (len == 0) return false;
    for (size_t i = 0; i < len; ++i) {
        if (data[i] < 0x20 || data[i] > 0x7E) return false;
    }
    return true;
}

std::string format_gatt_props(uint8_t props) {
    std::string out;
    auto add = [&](const char* s) {
        if (!out.empty()) out.push_back(',');
        out.append(s);
    };
    if (props & 0x01) add("B");   // Broadcast
    if (props & 0x02) add("R");   // Read
    if (props & 0x04) add("WNR"); // Write Without Response
    if (props & 0x08) add("W");   // Write
    if (props & 0x10) add("N");   // Notify
    if (props & 0x20) add("I");   // Indicate
    if (props & 0x40) add("SW");  // Authenticated Signed Writes
    if (props & 0x80) add("EXT"); // Extended Properties
    return out.empty() ? "-" : out;
}

bool verify_irk_against_rpa(const uint8_t irk_le[16], const PeerAddress& ota_addr) {
    if (!ota_addr.is_rpa()) return false;

    // Bluetooth Core Spec Vol 3 Part H 2.2.2:
    //   prand = ota_addr[5..3] (3 bytes MSB-first), hash = ota_addr[2..0]
    //   AES-128 key = IRK in big-endian (irk_le[15..0])
    //   plaintext = 13 zero bytes || prand[0..2]
    //   localHash = ciphertext[13..15] == ota_addr[2], ota_addr[1], ota_addr[0]
    uint8_t key_be[16];
    for (int i = 0; i < 16; ++i) {
        key_be[i] = irk_le[15 - i];
    }

    uint8_t plaintext[16] = {};
    plaintext[13] = ota_addr.val[5];
    plaintext[14] = ota_addr.val[4];
    plaintext[15] = ota_addr.val[3];

    uint8_t cipher[16] = {};
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    int rc = mbedtls_aes_setkey_enc(&ctx, key_be, 128);
    if (rc == 0) {
        rc = mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, plaintext, cipher);
    }
    mbedtls_aes_free(&ctx);
    if (rc != 0) return false;

    return cipher[13] == ota_addr.val[2] &&
           cipher[14] == ota_addr.val[1] &&
           cipher[15] == ota_addr.val[0];
}

const char* bt_version_str(uint8_t ll_ver) {
    switch (ll_ver) {
        case 0x06: return "4.0";
        case 0x07: return "4.1";
        case 0x08: return "4.2";
        case 0x09: return "5.0";
        case 0x0A: return "5.1";
        case 0x0B: return "5.2";
        case 0x0C: return "5.3";
        case 0x0D: return "5.4";
        case 0x0E: return "6.0";
        default:   return "?";
    }
}

const char* phy_str(uint8_t phy) {
    switch (phy) {
        case 1:  return "1M";
        case 2:  return "2M";
        case 3:  return "Coded";
        default: return "?";
    }
}

static std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
            case '"':  out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (static_cast<unsigned char>(c) >= 0x20) {
                    out.push_back(c);
                } else {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
                    out.append(buf);
                }
                break;
        }
    }
    return out;
}

void print_json_report(const PeerSnapshot& snap) {
    std::printf("\n--- BLEINSPECTOR JSON BEGIN ---\n");
    std::printf("{\n");
    std::printf("  \"device_name\": \"%s\",\n", json_escape(snap.device_name).c_str());
    std::printf("  \"inspect_duration_ms\": %lu,\n", static_cast<unsigned long>(snap.inspect_duration_ms));
    std::printf("  \"has_ancs\": %s,\n", snap.has_ancs ? "true" : "false");
    std::printf("  \"has_ams\": %s,\n", snap.has_ams ? "true" : "false");
    if (snap.appearance_valid) {
        std::printf("  \"appearance\": \"0x%04X\",\n", snap.appearance);
    }
    if (snap.battery_pct != 0xFF) {
        std::printf("  \"battery_pct\": %u,\n", snap.battery_pct);
    }
    if (!snap.current_time.empty()) {
        std::printf("  \"current_time\": \"%s\",\n", json_escape(snap.current_time).c_str());
    }

    // SMP layer
    std::printf("  \"smp\": {\n");
    std::printf("    \"identity_mac\": \"%s\",\n", snap.smp.id_addr.to_mac_string().c_str());
    std::printf("    \"identity_mac_type\": \"%s\",\n", snap.smp.id_addr.type_string());
    std::printf("    \"ota_mac\": \"%s\",\n", snap.smp.ota_addr.to_mac_string().c_str());
    std::printf("    \"ota_mac_type\": \"%s\",\n", snap.smp.ota_addr.type_string());
    std::printf("    \"encrypted\": %s,\n", snap.smp.encrypted ? "true" : "false");
    std::printf("    \"authenticated_mitm\": %s,\n", snap.smp.authenticated ? "true" : "false");
    std::printf("    \"secure_connections\": %s,\n", snap.smp.secure_connections ? "true" : "false");
    std::printf("    \"key_size_bytes\": %u,\n", snap.smp.key_size);
    std::printf("    \"irk_present\": %s,\n", snap.smp.irk_present ? "true" : "false");
    std::printf("    \"irk_verified_rpa\": %s,\n", snap.smp.irk_verified ? "true" : "false");
    if (snap.smp.irk_present) {
        std::printf("    \"irk_hex_be\": \"%s\",\n", bytes_to_hex_be(snap.smp.irk, 16).c_str());
        std::printf("    \"irk_b64_le_ha\": \"%s\",\n", bytes_to_b64_le(snap.smp.irk, 16).c_str());
        std::printf("    \"irk_b64_be\": \"%s\",\n", bytes_to_b64_be(snap.smp.irk, 16).c_str());
    }
    if (snap.smp.ltk_present) {
        std::printf("    \"ltk_hex_be\": \"%s\",\n", bytes_to_hex_be(snap.smp.ltk, 16).c_str());
    }
    std::printf("    \"csrk_present\": %s\n", snap.smp.csrk_present ? "true" : "false");
    std::printf("  },\n");

    // Link Layer
    std::printf("  \"link_layer\": {\n");
    std::printf("    \"rssi_dbm\": %d,\n", snap.ll.rssi_valid ? snap.ll.rssi_dbm : 0);
    std::printf("    \"conn_interval_ms\": %.2f,\n", snap.ll.conn_itvl * 1.25);
    std::printf("    \"conn_latency\": %u,\n", snap.ll.conn_latency);
    std::printf("    \"supervision_timeout_ms\": %u,\n", static_cast<unsigned>(snap.ll.supervision_timeout) * 10);
    std::printf("    \"mtu\": %u,\n", snap.ll.mtu);
    std::printf("    \"tx_phy\": \"%s\",\n", snap.ll.phy_valid ? phy_str(snap.ll.tx_phy) : "?");
    std::printf("    \"rx_phy\": \"%s\",\n", snap.ll.phy_valid ? phy_str(snap.ll.rx_phy) : "?");
    std::printf("    \"dle_tx_octets\": %u,\n", snap.ll.dle_tx_octets);
    std::printf("    \"dle_rx_octets\": %u,\n", snap.ll.dle_rx_octets);
    std::printf("    \"ll_version\": \"%s\",\n", snap.ll.ll_ver_valid ? bt_version_str(snap.ll.ll_version) : "?");
    std::printf("    \"ll_company_id\": \"0x%04X\",\n", snap.ll.ll_company_id);
    std::printf("    \"ll_subversion\": \"0x%04X\"\n", snap.ll.ll_subversion);
    std::printf("  },\n");

    // GATT Services
    std::printf("  \"gatt_services\": [\n");
    for (size_t si = 0; si < snap.services.size(); ++si) {
        const auto& svc = snap.services[si];
        std::printf("    {\n");
        std::printf("      \"uuid\": \"%s\",\n", svc.uuid_str.c_str());
        std::printf("      \"handles\": [\"0x%04X\", \"0x%04X\"],\n", svc.start_handle, svc.end_handle);
        std::printf("      \"characteristics\": [\n");
        for (size_t ci = 0; ci < svc.chars.size(); ++ci) {
            const auto& ch = svc.chars[ci];
            std::printf("        {\"uuid\": \"%s\", \"handle\": \"0x%04X\", \"props\": \"%s\"",
                        ch.uuid_str.c_str(), ch.val_handle, format_gatt_props(ch.properties).c_str());
            if (ch.read_attempted) {
                if (ch.read_status == 0) {
                    std::printf(", \"hex\": \"%s\"", bytes_to_hex_raw(ch.value.data(), ch.value.size()).c_str());
                    if (is_printable_ascii(ch.value.data(), ch.value.size())) {
                        std::string txt(reinterpret_cast<const char*>(ch.value.data()), ch.value.size());
                        std::printf(", \"text\": \"%s\"", json_escape(txt).c_str());
                    }
                } else {
                    std::printf(", \"read_err\": %d", ch.read_status);
                }
            }
            std::printf("}%s\n", (ci + 1 < svc.chars.size()) ? "," : "");
        }
        std::printf("      ]\n");
        std::printf("    }%s\n", (si + 1 < snap.services.size()) ? "," : "");
    }
    std::printf("  ]\n");
    std::printf("}\n");
    std::printf("--- BLEINSPECTOR JSON END ---\n\n");
}

}  // namespace ble
