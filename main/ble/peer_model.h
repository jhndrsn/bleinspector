#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ble {

struct PeerAddress {
    uint8_t type = 0;       // NimBLE BLE_ADDR_PUBLIC (0), BLE_ADDR_RANDOM (1), etc.
    uint8_t val[6] = {};    // Little-endian wire order (val[5] is MSB octet)

    std::string to_mac_string() const;
    const char* type_string() const;
    bool is_rpa() const;
};

struct SmpInfo {
    PeerAddress id_addr;
    PeerAddress ota_addr;

    uint8_t irk[16] = {};   // Raw little-endian bytes from NimBLE bond store
    bool irk_present = false;
    bool irk_verified = false;  // True if AES-128 ah(IRK, prand) matches ota_addr

    uint8_t ltk[16] = {};
    bool ltk_present = false;

    uint8_t csrk[16] = {};
    bool csrk_present = false;

    uint16_t ediv = 0;
    uint64_t rand_num = 0;
    uint8_t key_size = 0;
    bool encrypted = false;
    bool authenticated = false;  // MITM passkey verified
    bool bonded = false;
    bool secure_connections = false;
};

struct LinkLayerInfo {
    int8_t rssi_dbm = 0;
    bool rssi_valid = false;

    uint16_t conn_itvl = 0;            // 1.25 ms units
    uint16_t conn_latency = 0;
    uint16_t supervision_timeout = 0;  // 10 ms units
    uint8_t role = 0;                  // 0=Master, 1=Slave (our role)
    uint8_t master_clock_accuracy = 0;

    uint8_t tx_phy = 0;                // 1=1M, 2=2M, 3=Coded
    uint8_t rx_phy = 0;
    bool phy_valid = false;

    uint16_t mtu = 23;

    uint16_t dle_tx_octets = 0;
    uint16_t dle_tx_time = 0;
    uint16_t dle_rx_octets = 0;
    uint16_t dle_rx_time = 0;
    bool dle_valid = false;

    uint8_t ll_version = 0;
    uint16_t ll_company_id = 0;
    uint16_t ll_subversion = 0;
    bool ll_ver_valid = false;
};

struct GattChar {
    std::string uuid_str;
    uint16_t uuid16 = 0;    // Non-zero for standard 16-bit Bluetooth SIG UUIDs
    uint16_t def_handle = 0;
    uint16_t val_handle = 0;
    uint8_t properties = 0;
    bool read_attempted = false;
    int read_status = 0;    // 0 = success, else ATT/NimBLE error code
    std::vector<uint8_t> value;
};

struct GattService {
    std::string uuid_str;
    uint16_t uuid16 = 0;
    uint16_t start_handle = 0;
    uint16_t end_handle = 0;
    std::vector<GattChar> chars;
};

struct PeerSnapshot {
    bool valid = false;
    int64_t captured_ms = 0;
    uint32_t inspect_duration_ms = 0;

    SmpInfo smp;
    LinkLayerInfo ll;
    std::vector<GattService> services;

    // Convenience fields extracted from standard GATT services
    std::string device_name;
    uint16_t appearance = 0;
    bool appearance_valid = false;
    uint8_t battery_pct = 0xFF;  // 0xFF = not available
    std::string current_time;
    bool has_ancs = false;
    bool has_ams = false;

    void clear() { *this = PeerSnapshot{}; }
};

// Encoding & Bluetooth helper utilities
std::string bytes_to_hex_be(const uint8_t* le_bytes, size_t len);
std::string bytes_to_hex_raw(const uint8_t* bytes, size_t len);
std::string bytes_to_b64_le(const uint8_t* le_bytes, size_t len);
std::string bytes_to_b64_be(const uint8_t* le_bytes, size_t len);
bool is_printable_ascii(const uint8_t* data, size_t len);
std::string format_gatt_props(uint8_t props);

// Verifies a 16-byte little-endian IRK against an over-the-air RPA (Core Spec Vol 3 Part H 2.2.2)
bool verify_irk_against_rpa(const uint8_t irk_le[16], const PeerAddress& ota_addr);

// Human-readable Bluetooth spec version / PHY strings
const char* bt_version_str(uint8_t ll_ver);
const char* phy_str(uint8_t phy);

// Emits a structured JSON diagnostic report to stdout (USB-C Serial)
void print_json_report(const PeerSnapshot& snap);

}  // namespace ble
