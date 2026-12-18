#include "ble/ble_inspector.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs_flash.h"

#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

extern "C" void ble_store_config_init(void);

namespace ble {

static const char* TAG = "ble_inspector";
static BleInspector* g_instance = nullptr;

static constexpr const char* kAdvertisedName = "BLEInspector";
static constexpr uint16_t kAppearanceHidMouse = 0x03C2;  // Cross-platform iOS + Android native pairing
static constexpr size_t kMaxServices = 24;
static constexpr size_t kMaxCharsPerService = 24;
static constexpr size_t kMaxCharReads = 64;
static constexpr uint32_t kInspectTimeoutMs = 10000;

// ============================================================================
// Minimal Peripheral GATT Server (HID + DIS + Battery + Protected Trigger)
// Matches proven cross-platform iPhone + Android + macOS pairing behavior.
// ============================================================================

static const ble_uuid16_t kUuidSvcHid      = BLE_UUID16_INIT(0x1812);
static const ble_uuid16_t kUuidChrHidInfo  = BLE_UUID16_INIT(0x2A4A);
static const ble_uuid16_t kUuidChrHidProto = BLE_UUID16_INIT(0x2A4E);

static const ble_uuid16_t kUuidSvcDis      = BLE_UUID16_INIT(0x180A);
static const ble_uuid16_t kUuidChrManuf    = BLE_UUID16_INIT(0x2A29);
static const ble_uuid16_t kUuidChrModel    = BLE_UUID16_INIT(0x2A24);

static const ble_uuid16_t kUuidSvcBas      = BLE_UUID16_INIT(0x180F);
static const ble_uuid16_t kUuidChrBattLvl  = BLE_UUID16_INIT(0x2A19);

static bool is_conn_encrypted(uint16_t conn_handle) {
    struct ble_gap_conn_desc d = {};
    return ble_gap_conn_find(conn_handle, &d) == 0 && d.sec_state.encrypted;
}

static int gatt_srv_access_cb(uint16_t conn_handle, uint16_t, struct ble_gatt_access_ctxt* ctxt, void*) {
    const uint16_t uuid16 = ble_uuid_u16(ctxt->chr->uuid);
    switch (uuid16) {
        case 0x2A4A: {  // HID Information (v1.11, country=0, flags=normally connectable)
            static const uint8_t info[4] = {0x11, 0x01, 0x00, 0x02};
            return os_mbuf_append(ctxt->om, info, sizeof(info)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        case 0x2A4E: {  // HID Protocol Mode (Report)
            const uint8_t mode = 0x01;
            return os_mbuf_append(ctxt->om, &mode, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        case 0x2A29: {  // Manufacturer Name (encrypted read)
            if (!is_conn_encrypted(conn_handle)) return BLE_ATT_ERR_INSUFFICIENT_ENC;
            static const char kManuf[] = "BLEInspector";
            return os_mbuf_append(ctxt->om, kManuf, sizeof(kManuf) - 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        case 0x2A24: {  // Model Number (encrypted read)
            if (!is_conn_encrypted(conn_handle)) return BLE_ATT_ERR_INSUFFICIENT_ENC;
            static const char kModel[] = "S3-Mini-Pro";
            return os_mbuf_append(ctxt->om, kModel, sizeof(kModel) - 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        case 0x2A19: {  // Battery Level
            const uint8_t pct = 100;
            return os_mbuf_append(ctxt->om, &pct, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        default:
            return BLE_ATT_ERR_UNLIKELY;
    }
}

static const struct ble_gatt_chr_def kHidChars[] = {
    {&kUuidChrHidInfo.u,  gatt_srv_access_cb, nullptr, nullptr, BLE_GATT_CHR_F_READ, 0, nullptr, nullptr},
    {&kUuidChrHidProto.u, gatt_srv_access_cb, nullptr, nullptr, BLE_GATT_CHR_F_READ, 0, nullptr, nullptr},
    {nullptr, nullptr, nullptr, nullptr, 0, 0, nullptr, nullptr},
};

static const struct ble_gatt_chr_def kDisChars[] = {
    {&kUuidChrManuf.u, gatt_srv_access_cb, nullptr, nullptr, BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC, 0, nullptr, nullptr},
    {&kUuidChrModel.u, gatt_srv_access_cb, nullptr, nullptr, BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC, 0, nullptr, nullptr},
    {nullptr, nullptr, nullptr, nullptr, 0, 0, nullptr, nullptr},
};

static const struct ble_gatt_chr_def kBasChars[] = {
    {&kUuidChrBattLvl.u, gatt_srv_access_cb, nullptr, nullptr, BLE_GATT_CHR_F_READ, 0, nullptr, nullptr},
    {nullptr, nullptr, nullptr, nullptr, 0, 0, nullptr, nullptr},
};

static const struct ble_gatt_svc_def kGattSvcs[] = {
    {BLE_GATT_SVC_TYPE_PRIMARY, &kUuidSvcHid.u, nullptr, kHidChars},
    {BLE_GATT_SVC_TYPE_PRIMARY, &kUuidSvcDis.u, nullptr, kDisChars},
    {BLE_GATT_SVC_TYPE_PRIMARY, &kUuidSvcBas.u, nullptr, kBasChars},
    {0, nullptr, nullptr, nullptr},
};

// ============================================================================
// UUID / Address helpers
// ============================================================================

static std::string uuid_to_string(const ble_uuid_t* uuid, uint16_t& out_u16) {
    char buf[BLE_UUID_STR_LEN] = {};
    ble_uuid_to_str(uuid, buf);
    out_u16 = (uuid->type == BLE_UUID_TYPE_16) ? ble_uuid_u16(uuid) : 0;
    std::string s(buf);
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (s.size() >= 2 && s[0] == '0' && s[1] == 'X') {
        s[1] = 'x';
    }
    return s;
}

static void copy_ble_addr(const ble_addr_t& src, PeerAddress& dst) {
    dst.type = src.type;
    std::memcpy(dst.val, src.val, 6);
}

static bool is_valid_irk(const uint8_t irk[16]) {
    bool all_zero = true;
    bool all_ff = true;
    for (int i = 0; i < 16; ++i) {
        if (irk[i] != 0x00) all_zero = false;
        if (irk[i] != 0xFF) all_ff = false;
    }
    return !all_zero && !all_ff;
}

// ============================================================================
// Lifecycle & Init
// ============================================================================

esp_err_t BleInspector::init() {
    g_instance = this;
    mutex_ = xSemaphoreCreateMutex();
    if (!mutex_) return ESP_ERR_NO_MEM;

    inspect_timer_ = xTimerCreate("ble_insp_tmo", pdMS_TO_TICKS(kInspectTimeoutMs),
                                  pdFALSE, this, inspect_timeout_cb);
    if (!inspect_timer_) return ESP_ERR_NO_MEM;

    // NVS is required by NimBLE PHY/store; we wipe bonds on boot for statelessness
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(nimble_port_init());

    // Configure NimBLE host + Security Manager (MITM 6-digit passkey display)
    ble_hs_cfg.reset_cb = on_reset_cb;
    ble_hs_cfg.sync_cb = on_sync_cb;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    // Register GAP, GATT, and our minimal HID/DIS/BAS services
    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(kGattSvcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg failed: %d", rc);
        return ESP_FAIL;
    }
    rc = ble_gatts_add_svcs(kGattSvcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs failed: %d", rc);
        return ESP_FAIL;
    }

    ble_svc_gap_device_name_set(kAdvertisedName);
    ble_svc_gap_device_appearance_set(kAppearanceHidMouse);
    ble_store_config_init();

    nimble_port_freertos_init(nimble_host_task);
    ESP_LOGI(TAG, "NimBLE BLEInspector initialized");
    return ESP_OK;
}

void BleInspector::nimble_host_task(void*) {
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void BleInspector::on_reset_cb(int reason) {
    ESP_LOGW(TAG, "NimBLE host reset: reason=%d", reason);
}

void BleInspector::on_sync_cb() {
    if (g_instance) g_instance->on_sync();
}

void BleInspector::on_sync() {
    // Stateless device: clear any leftover bonds on boot and use fixed factory MAC
    // (avoids littering phones' Bluetooth settings with multiple BLEInspector entries).
    ble_store_clear();

    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_util_ensure_addr failed: %d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &own_addr_type_);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto failed: %d", rc);
        return;
    }

    uint8_t addr_val[6] = {};
    ble_hs_id_copy_addr(own_addr_type_, addr_val, nullptr);
    PeerAddress local{};
    local.type = own_addr_type_;
    std::memcpy(local.val, addr_val, 6);

    xSemaphoreTake(mutex_, portMAX_DELAY);
    local_mac_ = local.to_mac_string();
    xSemaphoreGive(mutex_);

    ESP_LOGI(TAG, "BLE synced, fixed factory MAC=%s (type=%u)", local.to_mac_string().c_str(), own_addr_type_);
    start_advertising();
}

void BleInspector::start_advertising() {
    ble_gap_adv_stop();

    // Primary ADV: Flags + Appearance (HID Mouse 0x03C2) + HID 0x1812 service UUID
    struct ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.appearance = kAppearanceHidMouse;
    fields.appearance_is_present = 1;
    fields.uuids16 = const_cast<ble_uuid16_t*>(&kUuidSvcHid);
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_set_fields failed: %d", rc);
        return;
    }

    // Scan Response: Complete Local Name ("BLEInspector")
    struct ble_hs_adv_fields rsp = {};
    rsp.name = reinterpret_cast<const uint8_t*>(kAdvertisedName);
    rsp.name_len = static_cast<uint8_t>(std::strlen(kAdvertisedName));
    rsp.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_rsp_set_fields failed: %d", rc);
        return;
    }

    struct ble_gap_adv_params adv_params = {};
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_min = BLE_GAP_ADV_FAST_INTERVAL1_MIN;
    adv_params.itvl_max = BLE_GAP_ADV_FAST_INTERVAL1_MAX;

    rc = ble_gap_adv_start(own_addr_type_, nullptr, BLE_HS_FOREVER, &adv_params, gap_event_cb, this);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_start failed: %d", rc);
        return;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    passkey_.clear();
    set_state_locked(InspectorState::READY_ADV, "Pair in BT Settings");
    xSemaphoreGive(mutex_);
    ESP_LOGI(TAG, "Advertising as '%s' (HID Mouse 0x03C2, MITM DisplayOnly)", kAdvertisedName);
}

void BleInspector::start_new_capture() {
    xTimerStop(inspect_timer_, 0);
    ble_gap_adv_stop();
    if (connected_ && conn_handle_ != 0xFFFF) {
        ble_gap_terminate(conn_handle_, BLE_ERR_REM_USER_CONN_TERM);
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    // Remember just-captured peer in RAM so its HID auto-reconnect doesn't trigger a nuisance popup
    if (ready_snap_.valid) {
        ignore_active_ = true;
        ignore_has_irk_ = ready_snap_.smp.irk_present;
        if (ignore_has_irk_) {
            std::memcpy(ignored_irk_, ready_snap_.smp.irk, 16);
        }
        ignored_id_addr_ = ready_snap_.smp.id_addr;
        ignored_peer_label_ = ready_snap_.device_name.empty()
                                  ? ready_snap_.smp.id_addr.to_mac_string()
                                  : ready_snap_.device_name;
    }
    ready_snap_.clear();
    working_snap_.clear();
    passkey_.clear();
    smp_captured_ = false;
    finalizing_ = false;
    xSemaphoreGive(mutex_);

    ble_store_clear();
    start_advertising();
}

void BleInspector::clear_ignore_filter() {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    ignore_active_ = false;
    ignore_has_irk_ = false;
    std::memset(ignored_irk_, 0, sizeof(ignored_irk_));
    ignored_peer_label_.clear();
    state_seq_++;
    xSemaphoreGive(mutex_);
    ESP_LOGI(TAG, "Cleared auto-reconnect ignore filter (allowing all peers)");
}

bool BleInspector::is_ignored_peer(const PeerAddress& ota_addr, const PeerAddress& id_addr) const {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool active = ignore_active_;
    const bool has_irk = ignore_has_irk_;
    uint8_t irk_copy[16];
    std::memcpy(irk_copy, ignored_irk_, 16);
    const PeerAddress id_copy = ignored_id_addr_;
    xSemaphoreGive(mutex_);

    if (!active) return false;
    if (std::memcmp(id_addr.val, id_copy.val, 6) == 0 && id_addr.type == id_copy.type) {
        return true;
    }
    if (std::memcmp(ota_addr.val, id_copy.val, 6) == 0 && ota_addr.type == id_copy.type) {
        return true;
    }
    if (has_irk && verify_irk_against_rpa(irk_copy, ota_addr)) {
        return true;
    }
    return false;
}

// ============================================================================
// Thread-safe State Accessors
// ============================================================================

void BleInspector::set_state_locked(InspectorState st, const std::string& detail) {
    state_ = st;
    status_detail_ = detail;
    state_seq_++;
}

UiStatus BleInspector::get_ui_status() const {
    UiStatus out;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    out.state = state_;
    out.passkey = passkey_;
    out.status_detail = status_detail_;
    out.local_mac = local_mac_;
    out.ignored_peer = ignore_active_ ? ignored_peer_label_ : std::string();
    out.state_seq = state_seq_;
    xSemaphoreGive(mutex_);
    return out;
}

bool BleInspector::copy_snapshot(PeerSnapshot& out) const {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool ok = ready_snap_.valid;
    if (ok) out = ready_snap_;
    xSemaphoreGive(mutex_);
    return ok;
}

// ============================================================================
// GAP Event Handling
// ============================================================================

int BleInspector::gap_event_cb(struct ble_gap_event* ev, void* arg) {
    auto* self = static_cast<BleInspector*>(arg);
    return self ? self->handle_gap_event(ev) : 0;
}

int BleInspector::handle_gap_event(struct ble_gap_event* ev) {
    switch (ev->type) {
        case BLE_GAP_EVENT_CONNECT: {
            if (ev->connect.status != 0) {
                ESP_LOGW(TAG, "Connect failed: status=%d", ev->connect.status);
                start_advertising();
                return 0;
            }

            // Check if this is an unwanted HID auto-reconnect from the just-captured peer.
            // Drop immediately BEFORE initiating security so the peer never shows a pairing popup!
            struct ble_gap_conn_desc d = {};
            if (ble_gap_conn_find(ev->connect.conn_handle, &d) == 0) {
                PeerAddress ota{}, id{};
                copy_ble_addr(d.peer_ota_addr, ota);
                copy_ble_addr(d.peer_id_addr, id);
                if (is_ignored_peer(ota, id)) {
                    ESP_LOGI(TAG, "Ignoring auto-reconnect from previous peer (OTA=%s)",
                             ota.to_mac_string().c_str());
                    ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                    return 0;
                }
            }

            conn_handle_ = ev->connect.conn_handle;
            connected_ = true;
            smp_captured_ = false;
            finalizing_ = false;
            working_snap_.clear();
            inspect_start_ms_ = esp_timer_get_time() / 1000;

            ESP_LOGI(TAG, "Peer connected (handle=%u)", conn_handle_);
            capture_link_layer(conn_handle_);

            xSemaphoreTake(mutex_, portMAX_DELAY);
            passkey_.clear();
            set_state_locked(InspectorState::CONNECTING, "Initiating pairing");
            xSemaphoreGive(mutex_);

            int rc = ble_gap_security_initiate(conn_handle_);
            if (rc != 0 && rc != BLE_HS_EALREADY) {
                ESP_LOGW(TAG, "ble_gap_security_initiate rc=%d", rc);
            }
            return 0;
        }

        case BLE_GAP_EVENT_DISCONNECT: {
            const uint16_t handle = ev->disconnect.conn.conn_handle;
            ESP_LOGI(TAG, "Disconnected (handle=%u, reason=0x%02X)", handle, ev->disconnect.reason);
            xTimerStop(inspect_timer_, 0);
            connected_ = false;
            conn_handle_ = 0xFFFF;

            // If we already captured SMP keys and were mid-GATT inspection, keep what we got!
            if (smp_captured_ && !finalizing_) {
                finalize_capture(false);
                return 0;
            }

            if (state_ != InspectorState::CAPTURED) {
                start_advertising();
            }
            return 0;
        }

        case BLE_GAP_EVENT_PASSKEY_ACTION: {
            struct ble_sm_io pkey = {};
            if (ev->passkey.params.action == BLE_SM_IOACT_DISP) {
                pkey.action = BLE_SM_IOACT_DISP;
                pkey.passkey = esp_random() % 1000000;
                char pin[8];
                std::snprintf(pin, sizeof(pin), "%06lu", static_cast<unsigned long>(pkey.passkey));
                ESP_LOGI(TAG, "Passkey generated (DISP): %s", pin);

                xSemaphoreTake(mutex_, portMAX_DELAY);
                passkey_ = pin;
                set_state_locked(InspectorState::PASSKEY_PROMPT, "Type on peer");
                xSemaphoreGive(mutex_);

                int rc = ble_sm_inject_io(ev->passkey.conn_handle, &pkey);
                if (rc != 0) ESP_LOGW(TAG, "ble_sm_inject_io(DISP) rc=%d", rc);
            } else if (ev->passkey.params.action == BLE_SM_IOACT_NUMCMP) {
                char pin[8];
                std::snprintf(pin, sizeof(pin), "%06lu", static_cast<unsigned long>(ev->passkey.params.numcmp));
                ESP_LOGI(TAG, "Numeric comparison (NUMCMP): %s", pin);

                xSemaphoreTake(mutex_, portMAX_DELAY);
                passkey_ = pin;
                set_state_locked(InspectorState::PASSKEY_PROMPT, "Confirm on peer");
                xSemaphoreGive(mutex_);

                pkey.action = BLE_SM_IOACT_NUMCMP;
                pkey.numcmp_accept = 1;
                ble_sm_inject_io(ev->passkey.conn_handle, &pkey);
            }
            return 0;
        }

        case BLE_GAP_EVENT_REPEAT_PAIRING: {
            struct ble_gap_conn_desc d = {};
            if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) {
                ESP_LOGW(TAG, "Repeat pairing: deleting stale bond");
                ble_store_util_delete_peer(&d.peer_id_addr);
                return BLE_GAP_REPEAT_PAIRING_RETRY;
            }
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }

        case BLE_GAP_EVENT_MTU: {
            ESP_LOGI(TAG, "MTU updated: %u", ev->mtu.value);
            working_snap_.ll.mtu = ev->mtu.value;
            return 0;
        }

        case BLE_GAP_EVENT_DATA_LEN_CHG: {
            working_snap_.ll.dle_tx_octets = ev->data_len_chg.max_tx_octets;
            working_snap_.ll.dle_tx_time = ev->data_len_chg.max_tx_time;
            working_snap_.ll.dle_rx_octets = ev->data_len_chg.max_rx_octets;
            working_snap_.ll.dle_rx_time = ev->data_len_chg.max_rx_time;
            working_snap_.ll.dle_valid = true;
            return 0;
        }

        case BLE_GAP_EVENT_CONN_UPDATE: {
            if (ev->conn_update.status == 0) {
                struct ble_gap_conn_desc d = {};
                if (ble_gap_conn_find(ev->conn_update.conn_handle, &d) == 0) {
                    working_snap_.ll.conn_itvl = d.conn_itvl;
                    working_snap_.ll.conn_latency = d.conn_latency;
                    working_snap_.ll.supervision_timeout = d.supervision_timeout;
                }
            }
            return 0;
        }

        case BLE_GAP_EVENT_PHY_UPDATE_COMPLETE: {
            if (ev->phy_updated.status == 0) {
                working_snap_.ll.tx_phy = ev->phy_updated.tx_phy;
                working_snap_.ll.rx_phy = ev->phy_updated.rx_phy;
                working_snap_.ll.phy_valid = true;
            }
            return 0;
        }

        case BLE_GAP_EVENT_ENC_CHANGE: {
            const uint16_t handle = ev->enc_change.conn_handle;
            ESP_LOGI(TAG, "ENC_CHANGE status=%d (0x%02X)", ev->enc_change.status, ev->enc_change.status);

            if (ev->enc_change.status != 0) {
                struct ble_gap_conn_desc d = {};
                if (ble_gap_conn_find(handle, &d) == 0) {
                    ble_store_util_delete_peer(&d.peer_id_addr);
                }
                char msg[32];
                std::snprintf(msg, sizeof(msg), "SMP err 0x%X", ev->enc_change.status);
                xSemaphoreTake(mutex_, portMAX_DELAY);
                passkey_.clear();
                set_state_locked(InspectorState::PAIR_FAILED, msg);
                xSemaphoreGive(mutex_);
                ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
                return 0;
            }

            // Pairing + encryption succeeded! Capture SMP + LL, then run GATT client discovery.
            capture_link_layer(handle);
            capture_smp_keys(handle);
            smp_captured_ = true;

            xSemaphoreTake(mutex_, portMAX_DELAY);
            passkey_.clear();
            set_state_locked(InspectorState::INSPECTING, "Reading GATT...");
            xSemaphoreGive(mutex_);

            begin_gatt_inspection(handle);
            return 0;
        }

        default:
            return 0;
    }
}

// ============================================================================
// Layer 1 (Link Layer / HCI) & Layer 2 (SMP) Capture
// ============================================================================

void BleInspector::capture_link_layer(uint16_t conn_handle) {
    struct ble_gap_conn_desc d = {};
    if (ble_gap_conn_find(conn_handle, &d) == 0) {
        working_snap_.ll.conn_itvl = d.conn_itvl;
        working_snap_.ll.conn_latency = d.conn_latency;
        working_snap_.ll.supervision_timeout = d.supervision_timeout;
        working_snap_.ll.role = d.role;
        working_snap_.ll.master_clock_accuracy = d.master_clock_accuracy;

        copy_ble_addr(d.peer_id_addr, working_snap_.smp.id_addr);
        copy_ble_addr(d.peer_ota_addr, working_snap_.smp.ota_addr);
    }

    int8_t rssi = 0;
    if (ble_gap_conn_rssi(conn_handle, &rssi) == 0) {
        working_snap_.ll.rssi_dbm = rssi;
        working_snap_.ll.rssi_valid = true;
    }

    uint8_t tx_phy = 0, rx_phy = 0;
    if (ble_gap_read_le_phy(conn_handle, &tx_phy, &rx_phy) == 0) {
        working_snap_.ll.tx_phy = tx_phy;
        working_snap_.ll.rx_phy = rx_phy;
        working_snap_.ll.phy_valid = true;
    }

    const uint16_t mtu = ble_att_mtu(conn_handle);
    if (mtu > 0) working_snap_.ll.mtu = mtu;

    uint8_t ver = 0;
    uint16_t mfr = 0, subver = 0;
    if (ble_gap_read_rem_ver_info(conn_handle, &ver, &mfr, &subver) == 0) {
        working_snap_.ll.ll_version = ver;
        working_snap_.ll.ll_company_id = mfr;
        working_snap_.ll.ll_subversion = subver;
        working_snap_.ll.ll_ver_valid = true;
        ESP_LOGI(TAG, "LL Version: BT %s (0x%02X), Company=0x%04X, Subver=0x%04X",
                 bt_version_str(ver), ver, mfr, subver);
    }
}

void BleInspector::capture_smp_keys(uint16_t conn_handle) {
    struct ble_gap_conn_desc d = {};
    if (ble_gap_conn_find(conn_handle, &d) != 0) return;

    auto& smp = working_snap_.smp;
    copy_ble_addr(d.peer_id_addr, smp.id_addr);
    copy_ble_addr(d.peer_ota_addr, smp.ota_addr);
    smp.encrypted = d.sec_state.encrypted != 0;
    smp.authenticated = d.sec_state.authenticated != 0;
    smp.bonded = d.sec_state.bonded != 0;
    smp.key_size = d.sec_state.key_size;

    struct ble_store_key_sec key = {};
    struct ble_store_value_sec bond = {};
    key.peer_addr = d.peer_id_addr;
    if (ble_store_read_peer_sec(&key, &bond) == 0) {
        smp.secure_connections = bond.sc != 0;
        if (bond.key_size > 0) smp.key_size = bond.key_size;
        smp.ediv = bond.ediv;
        smp.rand_num = bond.rand_num;

        if (bond.irk_present && is_valid_irk(bond.irk)) {
            std::memcpy(smp.irk, bond.irk, 16);
            smp.irk_present = true;
            smp.irk_verified = verify_irk_against_rpa(smp.irk, smp.ota_addr);
            ESP_LOGI(TAG, "IRK captured! Hex(BE)=%s B64(LE/HA)=%s RPA_check=%s",
                     bytes_to_hex_be(smp.irk, 16).c_str(),
                     bytes_to_b64_le(smp.irk, 16).c_str(),
                     smp.irk_verified ? "OK" : "N/A");
        }
        if (bond.ltk_present) {
            std::memcpy(smp.ltk, bond.ltk, 16);
            smp.ltk_present = true;
        }
        if (bond.csrk_present) {
            std::memcpy(smp.csrk, bond.csrk, 16);
            smp.csrk_present = true;
        }
    } else {
        ESP_LOGW(TAG, "No peer bond record found for %s", smp.id_addr.to_mac_string().c_str());
    }
}

// ============================================================================
// Layer 3 (GATT Client Discovery & Reads)
// ============================================================================

void BleInspector::begin_gatt_inspection(uint16_t conn_handle) {
    working_snap_.services.clear();
    disc_svc_idx_ = 0;
    read_svc_idx_ = 0;
    read_chr_idx_ = 0;
    total_reads_ = 0;

    xTimerReset(inspect_timer_, 0);

    int rc = ble_gattc_disc_all_svcs(conn_handle, gatt_disc_svc_cb, this);
    if (rc != 0) {
        ESP_LOGW(TAG, "ble_gattc_disc_all_svcs failed rc=%d; finalizing without GATT", rc);
        finalize_capture(true);
    }
}

int BleInspector::gatt_disc_svc_cb(uint16_t conn_handle, const struct ble_gatt_error* error,
                                   const struct ble_gatt_svc* service, void* arg) {
    auto* self = static_cast<BleInspector*>(arg);
    if (!self || self->finalizing_ || conn_handle != self->conn_handle_) return 0;

    if (error->status == 0 && service != nullptr) {
        if (self->working_snap_.services.size() < kMaxServices) {
            GattService svc{};
            svc.uuid_str = uuid_to_string(&service->uuid.u, svc.uuid16);
            svc.start_handle = service->start_handle;
            svc.end_handle = service->end_handle;
            self->working_snap_.services.push_back(std::move(svc));
        }
        return 0;
    }

    // BLE_HS_EDONE or error -> move on to discovering characteristics for each service
    ESP_LOGI(TAG, "GATT discovered %u primary services",
             static_cast<unsigned>(self->working_snap_.services.size()));
    self->disc_svc_idx_ = 0;
    self->discover_next_service_chars();
    return 0;
}

void BleInspector::discover_next_service_chars() {
    if (finalizing_ || !connected_) return;

    while (disc_svc_idx_ < working_snap_.services.size()) {
        const auto& svc = working_snap_.services[disc_svc_idx_];
        if (svc.start_handle < svc.end_handle) {
            int rc = ble_gattc_disc_all_chrs(conn_handle_, svc.start_handle, svc.end_handle,
                                             gatt_disc_chr_cb, this);
            if (rc == 0) return;
            ESP_LOGW(TAG, "disc_all_chrs(%s) rc=%d", svc.uuid_str.c_str(), rc);
        }
        disc_svc_idx_++;
    }

    // All services discovered -> start reading readable characteristics
    read_svc_idx_ = 0;
    read_chr_idx_ = 0;
    total_reads_ = 0;
    read_next_char();
}

int BleInspector::gatt_disc_chr_cb(uint16_t conn_handle, const struct ble_gatt_error* error,
                                   const struct ble_gatt_chr* chr, void* arg) {
    auto* self = static_cast<BleInspector*>(arg);
    if (!self || self->finalizing_ || conn_handle != self->conn_handle_) return 0;

    if (error->status == 0 && chr != nullptr) {
        if (self->disc_svc_idx_ < self->working_snap_.services.size()) {
            auto& svc = self->working_snap_.services[self->disc_svc_idx_];
            if (svc.chars.size() < kMaxCharsPerService) {
                GattChar c{};
                c.uuid_str = uuid_to_string(&chr->uuid.u, c.uuid16);
                c.def_handle = chr->def_handle;
                c.val_handle = chr->val_handle;
                c.properties = chr->properties;
                svc.chars.push_back(std::move(c));
            }
        }
        return 0;
    }

    self->disc_svc_idx_++;
    self->discover_next_service_chars();
    return 0;
}

void BleInspector::read_next_char() {
    if (finalizing_ || !connected_) return;

    while (read_svc_idx_ < working_snap_.services.size() && total_reads_ < kMaxCharReads) {
        auto& svc = working_snap_.services[read_svc_idx_];
        while (read_chr_idx_ < svc.chars.size() && total_reads_ < kMaxCharReads) {
            auto& ch = svc.chars[read_chr_idx_];
            // Read any characteristic advertising the READ property (0x02)
            if ((ch.properties & BLE_GATT_CHR_PROP_READ) != 0 && ch.val_handle != 0) {
                ch.read_attempted = true;
                total_reads_++;
                int rc = ble_gattc_read(conn_handle_, ch.val_handle, gatt_read_cb, this);
                if (rc == 0) return;
                ch.read_status = rc;
            }
            read_chr_idx_++;
        }
        read_svc_idx_++;
        read_chr_idx_ = 0;
    }

    // All readable characteristics queried!
    finalize_capture(true);
}

int BleInspector::gatt_read_cb(uint16_t conn_handle, const struct ble_gatt_error* error,
                               struct ble_gatt_attr* attr, void* arg) {
    auto* self = static_cast<BleInspector*>(arg);
    if (!self || self->finalizing_ || conn_handle != self->conn_handle_) return 0;

    if (self->read_svc_idx_ < self->working_snap_.services.size()) {
        auto& svc = self->working_snap_.services[self->read_svc_idx_];
        if (self->read_chr_idx_ < svc.chars.size()) {
            auto& ch = svc.chars[self->read_chr_idx_];
            ch.read_status = error->status;
            if (error->status == 0 && attr != nullptr && attr->om != nullptr) {
                const uint16_t len = OS_MBUF_PKTLEN(attr->om);
                const uint16_t cap = std::min<uint16_t>(len, 128);
                ch.value.resize(cap);
                if (cap > 0) {
                    os_mbuf_copydata(attr->om, 0, cap, ch.value.data());
                }
            }
        }
    }

    self->read_chr_idx_++;
    self->read_next_char();
    return 0;
}

void BleInspector::inspect_timeout_cb(TimerHandle_t timer) {
    auto* self = static_cast<BleInspector*>(pvTimerGetTimerID(timer));
    if (self && self->connected_ && self->conn_handle_ != 0xFFFF && !self->finalizing_) {
        ESP_LOGW(TAG, "GATT inspection timeout (%lu ms) - terminating to finalize partial snapshot",
                 static_cast<unsigned long>(kInspectTimeoutMs));
        // Thread-safe: NimBLE will deliver BLE_GAP_EVENT_DISCONNECT on the host task,
        // which calls finalize_capture(false) safely with zero cross-task races.
        ble_gap_terminate(self->conn_handle_, BLE_ERR_REM_USER_CONN_TERM);
    }
}

void BleInspector::extract_convenience_fields() {
    auto& s = working_snap_;
    for (const auto& svc : s.services) {
        if (svc.uuid_str == "7905F431-B5CE-4E99-A40F-4B1E122D00D0") s.has_ancs = true;
        if (svc.uuid_str == "89D3502B-0F36-433A-8EF4-C502AD55F8DC") s.has_ams = true;

        for (const auto& ch : svc.chars) {
            if (!ch.read_attempted || ch.read_status != 0 || ch.value.empty()) continue;

            if (ch.uuid16 == 0x2A00 && s.device_name.empty()) {
                // GAP Device Name (UTF-8)
                s.device_name.assign(reinterpret_cast<const char*>(ch.value.data()), ch.value.size());
            } else if (ch.uuid16 == 0x2A01 && ch.value.size() >= 2) {
                // GAP Appearance (uint16 LE)
                s.appearance = static_cast<uint16_t>(ch.value[0] | (ch.value[1] << 8));
                s.appearance_valid = true;
            } else if (ch.uuid16 == 0x2A19 && ch.value.size() >= 1) {
                // Battery Level (%)
                s.battery_pct = ch.value[0];
            } else if (ch.uuid16 == 0x2A2B && ch.value.size() >= 7) {
                // Current Time (year_le16, mon, day, hour, min, sec)
                const uint16_t yr = static_cast<uint16_t>(ch.value[0] | (ch.value[1] << 8));
                char tbuf[32];
                std::snprintf(tbuf, sizeof(tbuf), "%04u-%02u-%02u %02u:%02u:%02u",
                              yr, ch.value[2], ch.value[3], ch.value[4], ch.value[5], ch.value[6]);
                s.current_time = tbuf;
            }
        }
    }
}

void BleInspector::finalize_capture(bool terminate_link) {
    if (finalizing_) return;
    finalizing_ = true;
    xTimerStop(inspect_timer_, 0);

    // Refresh RSSI & MTU one last time while link is still alive
    if (connected_ && conn_handle_ != 0xFFFF) {
        int8_t rssi = 0;
        if (ble_gap_conn_rssi(conn_handle_, &rssi) == 0) {
            working_snap_.ll.rssi_dbm = rssi;
            working_snap_.ll.rssi_valid = true;
        }
        const uint16_t mtu = ble_att_mtu(conn_handle_);
        if (mtu > 0) working_snap_.ll.mtu = mtu;
    }

    extract_convenience_fields();

    const int64_t now_ms = esp_timer_get_time() / 1000;
    working_snap_.captured_ms = now_ms;
    working_snap_.inspect_duration_ms = (now_ms > inspect_start_ms_)
                                            ? static_cast<uint32_t>(now_ms - inspect_start_ms_)
                                            : 0;
    working_snap_.valid = true;

    // Publish snapshot to UI and clear any prior ignore filter
    xSemaphoreTake(mutex_, portMAX_DELAY);
    ignore_active_ = false;
    ignore_has_irk_ = false;
    std::memset(ignored_irk_, 0, sizeof(ignored_irk_));
    ignored_peer_label_.clear();
    ready_snap_ = working_snap_;
    set_state_locked(InspectorState::CAPTURED,
                     ready_snap_.device_name.empty() ? ready_snap_.smp.id_addr.to_mac_string()
                                                     : ready_snap_.device_name);
    xSemaphoreGive(mutex_);

    // Cleanly disconnect so peer doesn't keep a phantom mouse attached
    if (terminate_link && connected_ && conn_handle_ != 0xFFFF) {
        ble_gap_terminate(conn_handle_, BLE_ERR_REM_USER_CONN_TERM);
    }

    // Stateless: wipe NVS bonds immediately after snapshot is safely in RAM
    ble_store_clear();

    // Emit full structured JSON report to USB-C Serial
    print_json_report(ready_snap_);
}

}  // namespace ble
