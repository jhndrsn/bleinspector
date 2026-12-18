#pragma once

#include <cstdint>
#include <string>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/timers.h"
#include "ble/peer_model.h"

struct ble_gap_event;
struct ble_gatt_error;
struct ble_gatt_svc;
struct ble_gatt_chr;
struct ble_gatt_attr;

namespace ble {

enum class InspectorState : uint8_t {
    BOOTING = 0,
    READY_ADV,       // Advertising as "BLEInspector", waiting for peer
    CONNECTING,      // Peer connected, initiating SMP security
    PASSKEY_PROMPT,  // Displaying 6-digit MITM passkey for user to type on peer
    INSPECTING,      // Encrypted: reading SMP keys, LL info, and peer GATT tree
    CAPTURED,        // Snapshot complete & peer disconnected (browsing offline)
    PAIR_FAILED,     // Brief error notice before returning to READY_ADV
};

struct UiStatus {
    InspectorState state = InspectorState::BOOTING;
    std::string passkey;         // 6 digits when PASSKEY_PROMPT
    std::string status_detail;   // Brief progress or failure text
    std::string local_mac;       // Our own fixed factory BLE MAC
    std::string ignored_peer;    // Non-empty when ignoring last captured peer's auto-reconnect
    uint32_t state_seq = 0;      // Monotonic counter incremented on every change
};

class BleInspector {
public:
    esp_err_t init();

    // Thread-safe accessors for the UI task
    UiStatus get_ui_status() const;
    bool copy_snapshot(PeerSnapshot& out) const;

    // Wipe RAM snapshot & bonds and resume advertising (ignoring the just-captured peer)
    void start_new_capture();

    // Clear the auto-reconnect ignore filter so the previously captured peer can pair again
    void clear_ignore_filter();

private:
    static void nimble_host_task(void* param);
    static void on_sync_cb();
    static void on_reset_cb(int reason);
    static int gap_event_cb(struct ble_gap_event* ev, void* arg);
    static int gatt_disc_svc_cb(uint16_t conn_handle, const struct ble_gatt_error* error,
                                const struct ble_gatt_svc* service, void* arg);
    static int gatt_disc_chr_cb(uint16_t conn_handle, const struct ble_gatt_error* error,
                                const struct ble_gatt_chr* chr, void* arg);
    static int gatt_read_cb(uint16_t conn_handle, const struct ble_gatt_error* error,
                            struct ble_gatt_attr* attr, void* arg);
    static void inspect_timeout_cb(TimerHandle_t timer);

    void on_sync();
    void start_advertising();
    bool is_ignored_peer(const PeerAddress& ota_addr, const PeerAddress& id_addr) const;
    int handle_gap_event(struct ble_gap_event* ev);
    void capture_link_layer(uint16_t conn_handle);
    void capture_smp_keys(uint16_t conn_handle);
    void begin_gatt_inspection(uint16_t conn_handle);
    void discover_next_service_chars();
    void read_next_char();
    void extract_convenience_fields();
    void finalize_capture(bool terminate_link);

    void set_state_locked(InspectorState st, const std::string& detail = {});

    mutable SemaphoreHandle_t mutex_ = nullptr;
    TimerHandle_t inspect_timer_ = nullptr;

    InspectorState state_ = InspectorState::BOOTING;
    std::string passkey_;
    std::string status_detail_;
    std::string local_mac_;
    uint32_t state_seq_ = 0;

    uint8_t own_addr_type_ = 0;
    uint16_t conn_handle_ = 0xFFFF;
    bool connected_ = false;
    bool smp_captured_ = false;
    bool finalizing_ = false;
    int64_t inspect_start_ms_ = 0;

    // In-progress GATT discovery cursors (NimBLE host task only)
    size_t disc_svc_idx_ = 0;
    size_t read_svc_idx_ = 0;
    size_t read_chr_idx_ = 0;
    size_t total_reads_ = 0;

    // RAM-only ignore filter for the just-captured peer (prevents HID auto-reconnect popup)
    bool ignore_active_ = false;
    bool ignore_has_irk_ = false;
    uint8_t ignored_irk_[16] = {};
    PeerAddress ignored_id_addr_{};
    std::string ignored_peer_label_;

    PeerSnapshot working_snap_;
    PeerSnapshot ready_snap_;
};

}  // namespace ble
