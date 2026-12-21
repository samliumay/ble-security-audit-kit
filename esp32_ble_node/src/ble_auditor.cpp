#include "ble_auditor.h"
#include "allowlist_nvs.h"
#include "uart_protocol.h"

#include <Arduino.h>
#include <algorithm>
#include <esp_system.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <string.h>
#include <vector>

/*
 * Cross-core contract: NimBLE scan callbacks run on Core 0 while Arduino loop()
 * drives mode changes, salt rotation, OLED slot selection, and Mode 2 checks on
 * Core 1. All shared radio/audit/selection state below is guarded by s_ble_mux.
 */
static portMUX_TYPE s_ble_mux = portMUX_INITIALIZER_UNLOCKED;

static AppMode s_mode          = MODE_PASSIVE_AUDIT;
static bool    s_picking       = false;
static bool    s_in_gatt_check = false; /* Core 1 only: defers scan restart until client teardown */
static uint8_t s_salt[16];

/* Mode 1 anonymized 1-second deduplication state (salted hashes only, never raw MACs). */
static uint32_t s_seen_tags[AUDIT_DEDUP_SLOTS];
static uint16_t s_seen_count        = 0;
static uint16_t s_connectable_count = 0;
static uint16_t s_service_uuid_sum  = 0;
static int32_t  s_rssi_sum          = 0;
static uint16_t s_rssi_count        = 0;

/* Mode 2 scan lookup: allowlisted peripherals seen advertising in the active round. */
static bool          s_allow_found[LAB_ALLOWLIST_MAX];
static NimBLEAddress s_allow_addr[LAB_ALLOWLIST_MAX];

/* Live nearby BLE browser table (RAM-only, stable 4 OLED slots + 15 s TTL). */
static constexpr uint8_t  kNearbyOledSlots   = 4U;
static constexpr uint32_t kNearbyTtlMs       = 15000UL;
static constexpr int      kNearbyMinRssi     = -82;
static constexpr int      kValidRssiMin      = -128;
static constexpr int      kValidRssiMax      = 20;
static constexpr uint8_t  kGattConnectSec    = 6U;
static constexpr uint8_t  kGattMaxReconnects = 3U;
static constexpr uint32_t kRadioSettleMs     = 120UL;

struct NearbySlot {
    bool          valid;
    NimBLEAddress addr;
    int16_t       rssi;
    bool          connectable;
    char          label[12];
    uint32_t      last_seen_ms;
};

struct SelectedTarget {
    bool          valid;
    uint8_t       slot;
    NimBLEAddress addr;
    bool          connectable;
    char          label[12];
};

static NearbySlot    s_slots[kNearbyOledSlots];
static uint8_t       s_sel_slot        = 0;
static bool          s_sel_valid       = false;
static NimBLEAddress s_sel_addr;
static bool          s_sel_connectable = false;
static char          s_sel_label[12]   = {0};

struct ExposureFinding {
    bool     found;
    bool     is_battery;
    uint16_t handle;
    uint8_t  sec_flags;
    char     detail[24];
};

struct TargetAuditState {
    uint16_t        checked_chars;
    uint16_t        auth_protected_chars;
    uint16_t        link_drop_reads;
    uint16_t        last_handle;
    uint8_t         last_sec_flags;
    uint8_t         reconnects;
    bool            discovery_ok;
    bool            aborted;
    ExposureFinding cleartext;
    ExposureFinding just_works;
};

struct CharRef {
    NimBLEUUID uuid;
    uint16_t   handle;
};

/*
 * Workaround for NimBLE-Arduino 1.4.3 bug on ESP32 (CONFIG_BT_NIMBLE_EXT_ADV=0):
 * NimBLEAdvertisedDevice::isConnectable() tests Extended-Adv bitmasks against
 * legacy HCI event types, returning FALSE for ADV_IND (0) and TRUE for
 * NONCONN_IND (3). Inspect getAdvType() directly instead.
 */
static bool adv_is_connectable_fixed(NimBLEAdvertisedDevice *adv)
{
    if (adv == nullptr) {
        return false;
    }
    uint8_t t = adv->getAdvType();
    return (t == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND ||
            t == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND);
}

static bool is_valid_rssi(int rssi)
{
    return (rssi >= kValidRssiMin && rssi <= kValidRssiMax);
}

static uint32_t hash_ble_addr_anonymized(const uint8_t addr_bytes[6])
{
    uint8_t input[sizeof(s_salt) + 6U];
    portENTER_CRITICAL(&s_ble_mux);
    memcpy(input, s_salt, sizeof(s_salt));
    portEXIT_CRITICAL(&s_ble_mux);
    memcpy(input + sizeof(s_salt), addr_bytes, 6U);

    uint8_t digest[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, input, sizeof(input));
    mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);

    return (static_cast<uint32_t>(digest[0]) << 24) |
           (static_cast<uint32_t>(digest[1]) << 16) |
           (static_cast<uint32_t>(digest[2]) << 8)  |
           (static_cast<uint32_t>(digest[3]));
}

static void reset_audit_window(void)
{
    portENTER_CRITICAL(&s_ble_mux);
    s_seen_count        = 0;
    s_connectable_count = 0;
    s_service_uuid_sum  = 0;
    s_rssi_sum          = 0;
    s_rssi_count        = 0;
    portEXIT_CRITICAL(&s_ble_mux);
}

static void update_audit_counters_locked(uint32_t tag, bool connectable, uint16_t uuid_cnt, int rssi)
{
    for (uint16_t i = 0; i < s_seen_count; ++i) {
        if (s_seen_tags[i] == tag) {
            return;
        }
    }
    if (s_seen_count >= AUDIT_DEDUP_SLOTS) {
        return;
    }

    s_seen_tags[s_seen_count++] = tag;
    if (connectable) {
        s_connectable_count++;
    }
    s_service_uuid_sum = static_cast<uint16_t>(s_service_uuid_sum + uuid_cnt);
    if (is_valid_rssi(rssi)) {
        s_rssi_sum += rssi;
        s_rssi_count++;
    }
}

/*
 * Update the 4-slot OLED browser IN PLACE so rows stay visually stable:
 *  - Drop far-away (< -82 dBm) or invalid HCI RSSI advertisements.
 *  - Refresh an existing device in its own slot.
 *  - Place a newcomer in an empty/expired slot, else replace the weakest
 *    non-selected non-connectable slot if connectable, else evict the weakest
 *    non-selected slot when the newcomer is at least 12 dB closer.
 */
static void update_nearby_slots_locked(const NimBLEAddress &addr, int rssi, bool connectable,
                                       const char label_buf[12], uint32_t now_ms)
{
    if (rssi < kNearbyMinRssi || !is_valid_rssi(rssi)) {
        return;
    }

    int     match_idx        = -1;
    int     empty_idx        = -1;
    int     weakest_bcn_idx  = -1;
    int16_t weakest_bcn_rssi = 127;
    int     weakest_idx      = -1;
    int16_t weakest_rssi     = 127;

    for (uint8_t i = 0; i < kNearbyOledSlots; ++i) {
        if (s_slots[i].valid && (now_ms - s_slots[i].last_seen_ms) > kNearbyTtlMs) {
            s_slots[i].valid = false;
        }
        if (s_slots[i].valid && s_slots[i].addr.equals(addr)) {
            match_idx = static_cast<int>(i);
            break;
        }
        if (!s_slots[i].valid && empty_idx < 0) {
            empty_idx = static_cast<int>(i);
            continue;
        }
        bool is_protected = (s_sel_valid && i == s_sel_slot);
        if (s_slots[i].valid && !is_protected) {
            if (connectable && !s_slots[i].connectable && s_slots[i].rssi < weakest_bcn_rssi) {
                weakest_bcn_rssi = s_slots[i].rssi;
                weakest_bcn_idx  = static_cast<int>(i);
            }
            if (s_slots[i].rssi < weakest_rssi) {
                weakest_rssi = s_slots[i].rssi;
                weakest_idx  = static_cast<int>(i);
            }
        }
    }

    int dst = match_idx;
    if (dst < 0) dst = empty_idx;
    if (dst < 0) dst = weakest_bcn_idx;
    if (dst < 0 && weakest_idx >= 0 && rssi > (weakest_rssi + 12)) {
        dst = weakest_idx;
    }
    if (dst < 0) {
        return;
    }

    bool had_name = (match_idx >= 0 && s_slots[dst].label[0] != '\0' &&
                     s_slots[dst].label[0] != '#');
    s_slots[dst].valid        = true;
    s_slots[dst].addr         = addr;
    s_slots[dst].rssi         = static_cast<int16_t>(rssi);
    s_slots[dst].connectable  = connectable;
    s_slots[dst].last_seen_ms = now_ms;
    if (!had_name || label_buf[0] != '#') {
        strncpy(s_slots[dst].label, label_buf, sizeof(s_slots[dst].label) - 1U);
        s_slots[dst].label[sizeof(s_slots[dst].label) - 1U] = '\0';
    }
}

class AuditScanCallbacks : public NimBLEAdvertisedDeviceCallbacks {
    void onResult(NimBLEAdvertisedDevice *adv) override
    {
        if (adv == nullptr) {
            return;
        }

        portENTER_CRITICAL(&s_ble_mux);
        bool    picking = s_picking;
        AppMode mode    = s_mode;
        portEXIT_CRITICAL(&s_ble_mux);

        if (picking) {
            return;
        }

        if (mode == MODE_GATT_SEC_CHECK) {
            std::string addr_str = adv->getAddress().toString();
            int idx = allowlist_find_index(addr_str.c_str());
            if (idx >= 0 && idx < static_cast<int>(LAB_ALLOWLIST_MAX)) {
                NimBLEAddress found_addr = adv->getAddress();
                portENTER_CRITICAL(&s_ble_mux);
                if (!s_allow_found[idx]) {
                    s_allow_addr[idx]  = found_addr;
                    s_allow_found[idx] = true;
                }
                portEXIT_CRITICAL(&s_ble_mux);
            }
            return;
        }

        if (mode != MODE_PASSIVE_AUDIT) {
            return;
        }

        /* Hash 48-bit MAC on-chip; never log or retain raw third-party addresses. */
        NimBLEAddress addr = adv->getAddress();
        uint32_t tag       = hash_ble_addr_anonymized(addr.getNative());
        bool connectable   = adv_is_connectable_fixed(adv);
        uint16_t uuid_cnt  = static_cast<uint16_t>(adv->getServiceUUIDCount());
        int rssi           = adv->getRSSI();
        uint32_t now_ms    = millis();

        char label_buf[12];
        if (adv->haveName() && !adv->getName().empty()) {
            snprintf(label_buf, sizeof(label_buf), "%.11s", adv->getName().c_str());
        } else {
            snprintf(label_buf, sizeof(label_buf), "#%04X",
                     static_cast<unsigned int>(tag & 0xFFFFU));
        }

        portENTER_CRITICAL(&s_ble_mux);
        update_audit_counters_locked(tag, connectable, uuid_cnt, rssi);
        update_nearby_slots_locked(addr, rssi, connectable, label_buf, now_ms);
        portEXIT_CRITICAL(&s_ble_mux);
    }
};

static AuditScanCallbacks s_scan_callbacks;

static void start_passive_scan(void)
{
    NimBLEScan *scan = NimBLEDevice::getScan();
    if (scan->isScanning()) {
        return;
    }
    /* maxResults=0 frees each NimBLEAdvertisedDevice after onResult() (no heap/MAC retention). */
    scan->setAdvertisedDeviceCallbacks(&s_scan_callbacks, true);
    scan->setActiveScan(false); /* Strictly passive: zero SCAN_REQ frames */
    scan->setInterval(100);
    scan->setWindow(99);
    scan->setDuplicateFilter(false);
    scan->setMaxResults(0);
    scan->start(0, nullptr, false);
}

static void stop_scan_if_running(void)
{
    NimBLEScan *scan = NimBLEDevice::getScan();
    if (scan->isScanning()) {
        scan->stop();
    }
}

static void emit_target_gatt(uint8_t target, const char *verdict, uint16_t handle,
                             uint8_t sec_flags, const char *detail)
{
    char tagged[32];
    snprintf(tagged, sizeof(tagged), "T%u:%s", static_cast<unsigned int>(target + 1U), detail);
    uart_emit_tel_gatt(verdict, handle, sec_flags, tagged);
}

static uint8_t conn_sec_flags(const NimBLEConnInfo &info)
{
    /* NimBLEConnInfo accessors are non-const in 1.4.3. */
    NimBLEConnInfo copy = info;
    uint8_t flags = 0U;
    if (copy.isEncrypted())     flags |= 0x01U;
    if (copy.isAuthenticated()) flags |= 0x02U;
    if (copy.isBonded())        flags |= 0x04U;
    return flags;
}

static bool still_armed(ble_poll_fn_t poll_uart_fn)
{
    if (poll_uart_fn != nullptr) {
        poll_uart_fn();
    }
    return (ble_auditor_get_mode() == MODE_GATT_SEC_CHECK);
}

static const char *classify_gatt_exposure(const NimBLEUUID &svc_uuid, const NimBLEUUID &chr_uuid)
{
    if (chr_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x2A19))) ||
        svc_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x180F)))) {
        return "Battery";
    }
    if (chr_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x2A37))) ||
        svc_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x180D)))) {
        return "HeartRate";
    }
    if (svc_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x180A)))) {
        return "DevInfo";
    }
    if (svc_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x181A)))) {
        return "EnvSensor";
    }
    if (svc_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x1805)))) {
        return "CurrTime";
    }
    return "CustomGATT";
}

static bool is_os_metadata_service(const NimBLEUUID &svc_uuid)
{
    /* Standard GAP/GATT/DevInfo & host audio-MIDI services exposed by OS stacks. */
    static const NimBLEUUID kMidiUuid("03b80e5a-ede8-4b33-a751-6ce34ec4c700");
    return svc_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x1800))) ||
           svc_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x1801))) ||
           svc_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x180A))) ||
           svc_uuid.equals(kMidiUuid);
}

static void record_cleartext_finding(ExposureFinding &finding, const NimBLEUUID &svc_uuid,
                                     const NimBLEUUID &chr_uuid, uint16_t handle,
                                     uint8_t sec_flags, const std::string &payload)
{
    bool is_battery = chr_uuid.equals(NimBLEUUID(static_cast<uint16_t>(0x2A19)));
    if (is_battery && !finding.is_battery) {
        finding.found      = true;
        finding.is_battery = true;
        finding.handle     = handle;
        finding.sec_flags  = sec_flags;
        snprintf(finding.detail, sizeof(finding.detail), "Battery:%u%%",
                 static_cast<unsigned int>(static_cast<uint8_t>(payload[0])));
        return;
    }

    if (!finding.found) {
        finding.found     = true;
        finding.handle    = handle;
        finding.sec_flags = sec_flags;
        const char *kind  = classify_gatt_exposure(svc_uuid, chr_uuid);
        snprintf(finding.detail, sizeof(finding.detail), "%.10s(%uB)",
                 kind, static_cast<unsigned int>(payload.size()));
    }
}

static void record_just_works_finding(ExposureFinding &finding, const NimBLEUUID &svc_uuid,
                                      const NimBLEUUID &chr_uuid, uint16_t handle,
                                      uint8_t sec_flags)
{
    if (finding.found) {
        return;
    }
    finding.found     = true;
    finding.handle    = handle;
    finding.sec_flags = sec_flags;
    const char *kind  = classify_gatt_exposure(svc_uuid, chr_uuid);
    snprintf(finding.detail, sizeof(finding.detail), "%.15s", kind);
}

static bool reconnect_target(NimBLEClient *client, const NimBLEAddress &addr,
                             TargetAuditState &state, ble_poll_fn_t poll_uart_fn)
{
    if (state.reconnects >= kGattMaxReconnects) {
        return false;
    }
    if (!still_armed(poll_uart_fn)) {
        state.aborted = true;
        return false;
    }

    delay(kRadioSettleMs);
    if (!still_armed(poll_uart_fn)) {
        state.aborted = true;
        return false;
    }

    state.reconnects++;
    (void)NimBLEDevice::deleteBond(addr);
    if (!client->connect(addr, true)) {
        return false;
    }
    if (!still_armed(poll_uart_fn)) {
        state.aborted = true;
        return false;
    }

    state.last_sec_flags = client->isConnected() ? conn_sec_flags(client->getConnInfo()) : 0x00U;
    return true;
}

static std::vector<NimBLEUUID> collect_candidate_services(NimBLEClient *client, bool *out_ok)
{
    std::vector<NimBLEUUID> svcs;
    std::vector<NimBLERemoteService *> *raw = client->getServices(true);
    *out_ok = client->isConnected() && (raw != nullptr);
    if (raw == nullptr) {
        return svcs;
    }

    for (NimBLERemoteService *svc : *raw) {
        if (svc == nullptr) continue;
        NimBLEUUID u = svc->getUUID();
        if (!is_os_metadata_service(u)) {
            svcs.push_back(u);
        }
    }
    /* Probe compact 16-bit SIG services before 128-bit custom services. */
    std::stable_sort(svcs.begin(), svcs.end(),
                     [](const NimBLEUUID &a, const NimBLEUUID &b) {
                         return a.bitSize() < b.bitSize();
                     });
    return svcs;
}

static NimBLERemoteCharacteristic *find_characteristic(
    const std::vector<NimBLERemoteCharacteristic *> *chars, const CharRef &ref)
{
    if (chars == nullptr) {
        return nullptr;
    }
    for (NimBLERemoteCharacteristic *c : *chars) {
        if (c != nullptr && c->getHandle() == ref.handle && c->getUUID().equals(ref.uuid)) {
            return c;
        }
    }
    for (NimBLERemoteCharacteristic *c : *chars) {
        if (c != nullptr && c->getUUID().equals(ref.uuid)) {
            return c;
        }
    }
    return nullptr;
}

static bool probe_service_characteristics(NimBLEClient *client, const NimBLEAddress &addr,
                                          const NimBLEUUID &svc_uuid, TargetAuditState &state,
                                          ble_poll_fn_t poll_uart_fn)
{
    if (!still_armed(poll_uart_fn)) {
        state.aborted = true;
        return false;
    }
    if (!client->isConnected()) {
        if (state.cleartext.found) {
            return false;
        }
        if (!reconnect_target(client, addr, state, poll_uart_fn)) {
            return false;
        }
    }

    NimBLERemoteService *svc = client->getService(svc_uuid);
    if (svc == nullptr) {
        return true;
    }
    std::vector<NimBLERemoteCharacteristic *> *chars = svc->getCharacteristics(true);
    if (chars == nullptr) {
        return true;
    }

    std::vector<CharRef> readable;
    for (NimBLERemoteCharacteristic *c : *chars) {
        if (c != nullptr && c->canRead()) {
            readable.push_back(CharRef{c->getUUID(), c->getHandle()});
        }
    }

    for (const CharRef &ref : readable) {
        if (!still_armed(poll_uart_fn)) {
            state.aborted = true;
            return false;
        }
        if (!client->isConnected()) {
            if (state.cleartext.found) {
                return false;
            }
            if (!reconnect_target(client, addr, state, poll_uart_fn)) {
                return false;
            }
            svc = client->getService(svc_uuid);
            chars = (svc != nullptr) ? svc->getCharacteristics(true) : nullptr;
            if (chars == nullptr) {
                return true;
            }
        }

        NimBLERemoteCharacteristic *chr = find_characteristic(chars, ref);
        if (chr == nullptr || !chr->canRead()) {
            continue;
        }

        bool    prev_enc  = false;
        bool    prev_auth = false;
        uint8_t prev_sec  = 0x00U;
        if (client->isConnected()) {
            NimBLEConnInfo before = client->getConnInfo();
            prev_enc  = before.isEncrypted();
            prev_auth = before.isAuthenticated();
            prev_sec  = conn_sec_flags(before);
        }

        state.checked_chars++;
        state.last_handle = chr->getHandle();

        /*
         * Read-only probe: NimBLE automatically triggers SMP pairing only when
         * the server returns ATT Insufficient Auth/Enc. Empty results mean the
         * read was rejected (or the link dropped); inspect link & SMP error
         * state to separate real protection from an unprompted RF drop.
         */
        std::string payload = chr->readValue();

        bool    connected_after = client->isConnected();
        bool    is_enc          = prev_enc;
        bool    is_auth         = prev_auth;
        uint8_t sec_flags       = prev_sec;
        if (connected_after) {
            NimBLEConnInfo after = client->getConnInfo();
            is_enc               = after.isEncrypted();
            is_auth              = after.isAuthenticated();
            sec_flags            = conn_sec_flags(after);
            state.last_sec_flags = sec_flags;
        }

        if (payload.empty()) {
            if (connected_after || client->getLastError() != 0) {
                state.auth_protected_chars++;
            } else {
                state.link_drop_reads++;
            }
        } else if (is_enc && is_auth) {
            state.auth_protected_chars++;
        } else if (is_enc && !is_auth) {
            record_just_works_finding(state.just_works, svc_uuid, chr->getUUID(),
                                      state.last_handle, sec_flags);
        } else {
            record_cleartext_finding(state.cleartext, svc_uuid, chr->getUUID(),
                                     state.last_handle, sec_flags, payload);
        }
    }

    return true;
}

static void emit_gatt_verdict(uint8_t target, const TargetAuditState &state)
{
    if (state.aborted) {
        return;
    }
    if (state.cleartext.found) {
        emit_target_gatt(target, "WARN_CLEARTEXT", state.cleartext.handle,
                         state.cleartext.sec_flags, state.cleartext.detail);
    } else if (state.just_works.found) {
        emit_target_gatt(target, "WARN_JUST_WORKS", state.just_works.handle,
                         state.just_works.sec_flags, state.just_works.detail);
    } else if (state.auth_protected_chars > 0) {
        char summary[24];
        snprintf(summary, sizeof(summary), "PASS_%u_PROTECTED",
                 static_cast<unsigned int>(state.auth_protected_chars));
        emit_target_gatt(target, "PASS_COMPLIANT", state.last_handle,
                         state.last_sec_flags, summary);
    } else if (state.link_drop_reads > 0 || !state.discovery_ok) {
        emit_target_gatt(target, "ERR_DISCONNECT", state.last_handle,
                         state.last_sec_flags, "LINK_DROPPED");
    } else {
        emit_target_gatt(target, "INFO_NO_CHARS", 0x0000U,
                         state.last_sec_flags, "NO_CUSTOM_READS");
    }
}

static void check_one_target(uint8_t target, const NimBLEAddress &addr, ble_poll_fn_t poll_uart_fn)
{
    if (!still_armed(poll_uart_fn)) {
        return;
    }

    NimBLEClient *client = NimBLEDevice::createClient();
    if (client == nullptr) {
        emit_target_gatt(target, "ERR_CLIENT", 0x0000U, 0x00U, "ALLOC_FAILED");
        return;
    }

    /* Brief settle after stopping scan; clear any stale peer bond before connecting. */
    delay(kRadioSettleMs);
    if (!still_armed(poll_uart_fn)) {
        NimBLEDevice::deleteClient(client);
        return;
    }

    (void)NimBLEDevice::deleteBond(addr);
    client->setConnectTimeout(kGattConnectSec);
    if (!client->connect(addr, true)) {
        if (still_armed(poll_uart_fn)) {
            emit_target_gatt(target, "ERR_CONNECT", 0x0000U, 0x00U, "CONNECT_TIMEOUT");
        }
        NimBLEDevice::deleteClient(client);
        return;
    }

    if (!still_armed(poll_uart_fn)) {
        NimBLEDevice::deleteClient(client);
        return;
    }

    TargetAuditState state = {};
    state.last_sec_flags   = client->isConnected() ? conn_sec_flags(client->getConnInfo()) : 0x00U;

    std::vector<NimBLEUUID> candidate_svcs = collect_candidate_services(client, &state.discovery_ok);
    for (const NimBLEUUID &svc_uuid : candidate_svcs) {
        if (!probe_service_characteristics(client, addr, svc_uuid, state, poll_uart_fn)) {
            break;
        }
    }

    emit_gatt_verdict(target, state);

    /* deleteClient() handles disconnect, waits for completion, and frees attributes. */
    NimBLEDevice::deleteClient(client);
}

static uint8_t sync_selection_and_snapshot(NearbySlot out_slots[kNearbyOledSlots],
                                           SelectedTarget *out_sel, bool advance_cursor)
{
    uint32_t now_ms      = millis();
    uint8_t  valid_count = 0;

    portENTER_CRITICAL(&s_ble_mux);
    for (uint8_t i = 0; i < kNearbyOledSlots; ++i) {
        if (s_slots[i].valid && (now_ms - s_slots[i].last_seen_ms) > kNearbyTtlMs) {
            s_slots[i].valid = false;
        }
        out_slots[i] = s_slots[i];
        if (s_slots[i].valid) {
            valid_count++;
        }
    }

    if (valid_count == 0) {
        s_sel_valid = false;
        s_sel_slot  = 0;
    } else {
        if (advance_cursor && s_sel_valid) {
            for (uint8_t step = 1; step <= kNearbyOledSlots; ++step) {
                uint8_t cand = static_cast<uint8_t>((s_sel_slot + step) % kNearbyOledSlots);
                if (s_slots[cand].valid) {
                    s_sel_slot = cand;
                    break;
                }
            }
        } else if (!s_sel_valid || s_sel_slot >= kNearbyOledSlots || !s_slots[s_sel_slot].valid) {
            for (uint8_t i = 0; i < kNearbyOledSlots; ++i) {
                if (s_slots[i].valid) {
                    s_sel_slot = i;
                    break;
                }
            }
        }

        s_sel_valid       = true;
        s_sel_addr        = s_slots[s_sel_slot].addr;
        s_sel_connectable = s_slots[s_sel_slot].connectable;
        strncpy(s_sel_label, s_slots[s_sel_slot].label, sizeof(s_sel_label) - 1U);
        s_sel_label[sizeof(s_sel_label) - 1U] = '\0';
    }

    if (out_sel != nullptr) {
        out_sel->valid       = s_sel_valid;
        out_sel->slot        = s_sel_slot;
        out_sel->addr        = s_sel_addr;
        out_sel->connectable = s_sel_connectable;
        memcpy(out_sel->label, s_sel_label, sizeof(out_sel->label));
    }
    portEXIT_CRITICAL(&s_ble_mux);

    return valid_count;
}

static SelectedTarget snapshot_selected_target(void)
{
    SelectedTarget sel = {};
    portENTER_CRITICAL(&s_ble_mux);
    sel.valid       = s_sel_valid;
    sel.slot        = s_sel_slot;
    sel.addr        = s_sel_addr;
    sel.connectable = s_sel_connectable;
    memcpy(sel.label, s_sel_label, sizeof(sel.label));
    portEXIT_CRITICAL(&s_ble_mux);
    return sel;
}

static void emit_slots_to_stm32(const NearbySlot slots[kNearbyOledSlots], uint8_t valid_count,
                                uint8_t selected_slot)
{
    if (valid_count == 0) {
        uart_emit_tel_dev(0, 0, false, 0, false, "-");
        return;
    }

    uint8_t out_idx = 0;
    for (uint8_t i = 0; i < kNearbyOledSlots; ++i) {
        if (!slots[i].valid) {
            continue;
        }
        uart_emit_tel_dev(out_idx, valid_count, (i == selected_slot),
                          slots[i].rssi, slots[i].connectable, slots[i].label);
        out_idx++;
    }
}

static bool all_allowlisted_found(uint8_t count)
{
    bool all_found = true;
    portENTER_CRITICAL(&s_ble_mux);
    for (uint8_t i = 0; i < count && i < LAB_ALLOWLIST_MAX; ++i) {
        if (!s_allow_found[i]) {
            all_found = false;
            break;
        }
    }
    portEXIT_CRITICAL(&s_ble_mux);
    return all_found;
}

static void run_allowlist_gatt_round(ble_poll_fn_t poll_uart_fn)
{
    uint8_t count = allowlist_count();
    if (count == 0) {
        uart_emit_tel_gatt("ERR_ALLOWLIST", 0x0000U, 0x00U, "SELECT_OR_ALLOW");
        return;
    }

    stop_scan_if_running();
    portENTER_CRITICAL(&s_ble_mux);
    for (uint8_t i = 0; i < LAB_ALLOWLIST_MAX; ++i) {
        s_allow_found[i] = false;
    }
    portEXIT_CRITICAL(&s_ble_mux);

    NimBLEScan *scan = NimBLEDevice::getScan();
    scan->setAdvertisedDeviceCallbacks(&s_scan_callbacks, true);
    scan->setActiveScan(false);
    scan->setInterval(100);
    scan->setWindow(99);
    scan->setDuplicateFilter(false);
    scan->setMaxResults(0);

    /* Split lookup into 1 s slices so STM32 disarm/shutdown stays responsive. */
    for (uint32_t sec = 0; sec < GATT_AUDIT_SCAN_SEC; ++sec) {
        if (!still_armed(poll_uart_fn)) {
            scan->clearResults();
            return;
        }
        scan->start(1U, false);
        scan->clearResults();
        if (all_allowlisted_found(count)) {
            break;
        }
    }

    if (!still_armed(poll_uart_fn)) {
        return;
    }

    bool          found_snap[LAB_ALLOWLIST_MAX];
    NimBLEAddress addr_snap[LAB_ALLOWLIST_MAX];
    portENTER_CRITICAL(&s_ble_mux);
    for (uint8_t i = 0; i < LAB_ALLOWLIST_MAX; ++i) {
        found_snap[i] = s_allow_found[i];
        addr_snap[i]  = s_allow_addr[i];
    }
    portEXIT_CRITICAL(&s_ble_mux);

    bool any_found = false;
    for (uint8_t i = 0; i < count && i < LAB_ALLOWLIST_MAX; ++i) {
        if (!still_armed(poll_uart_fn)) {
            return;
        }
        if (found_snap[i]) {
            any_found = true;
            check_one_target(i, addr_snap[i], poll_uart_fn);
        }
    }

    if (!any_found && still_armed(poll_uart_fn)) {
        uart_emit_tel_gatt("WAIT_TARGET", 0x0000U, 0x00U, "NOT_ADVERTISING");
    }
}

void ble_auditor_init(void)
{
    NimBLEDevice::init("CMPE453-AUDITOR");
    /*
     * Unauthenticated Central posture (bonding=false, mitm=false, sc=false,
     * NoInputNoOutput): MITM-requiring peripherals reject reads (PASS_COMPLIANT),
     * Just Works peripherals encrypt without MITM (WARN_JUST_WORKS), and open
     * peripherals return cleartext without encryption (WARN_CLEARTEXT).
     */
    NimBLEDevice::setSecurityAuth(false, false, false);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
    NimBLEDevice::deleteAllBonds();

    ble_auditor_rotate_salt();
    reset_audit_window();

    portENTER_CRITICAL(&s_ble_mux);
    s_mode    = MODE_PASSIVE_AUDIT;
    s_picking = false;
    portEXIT_CRITICAL(&s_ble_mux);

    start_passive_scan();
    uart_emit_tel_stat(static_cast<uint8_t>(MODE_PASSIVE_AUDIT), 0);
}

AppMode ble_auditor_get_mode(void)
{
    portENTER_CRITICAL(&s_ble_mux);
    AppMode mode = s_mode;
    portEXIT_CRITICAL(&s_ble_mux);
    return mode;
}

void ble_auditor_apply_mode(AppMode next_mode)
{
    if (ble_auditor_get_mode() == next_mode) {
        return;
    }

    stop_scan_if_running();
    reset_audit_window();

    portENTER_CRITICAL(&s_ble_mux);
    s_mode = next_mode;
    portEXIT_CRITICAL(&s_ble_mux);

    /* Defer scan restart if called from inside a Mode 2 GATT check (client still active). */
    if (next_mode == MODE_PASSIVE_AUDIT && !s_in_gatt_check) {
        start_passive_scan();
    }

    uart_emit_tel_stat(static_cast<uint8_t>(next_mode), millis() / 1000UL);
}

void ble_auditor_rotate_salt(void)
{
    uint8_t next_salt[sizeof(s_salt)];
    esp_fill_random(next_salt, sizeof(next_salt));

    portENTER_CRITICAL(&s_ble_mux);
    memcpy(s_salt, next_salt, sizeof(s_salt));
    portEXIT_CRITICAL(&s_ble_mux);
}

void ble_auditor_emit_audit_window(void)
{
    if (ble_auditor_get_mode() == MODE_PASSIVE_AUDIT) {
        start_passive_scan();
    }

    uint16_t seen       = 0;
    uint16_t conn       = 0;
    uint16_t uuids      = 0;
    int32_t  rssi_sum   = 0;
    uint16_t rssi_count = 0;

    portENTER_CRITICAL(&s_ble_mux);
    seen                = s_seen_count;
    conn                = s_connectable_count;
    uuids               = s_service_uuid_sum;
    rssi_sum            = s_rssi_sum;
    rssi_count          = s_rssi_count;
    s_seen_count        = 0;
    s_connectable_count = 0;
    s_service_uuid_sum  = 0;
    s_rssi_sum          = 0;
    s_rssi_count        = 0;
    portEXIT_CRITICAL(&s_ble_mux);

    int16_t rssi_avg = (rssi_count > 0)
                           ? static_cast<int16_t>(rssi_sum / static_cast<int32_t>(rssi_count))
                           : 0;
    uart_emit_tel_audit(seen, conn, uuids, rssi_avg);
}

void ble_auditor_emit_nearby_devices(void)
{
    NearbySlot     slots[kNearbyOledSlots];
    SelectedTarget sel = {};
    uint8_t valid_count = sync_selection_and_snapshot(slots, &sel, false);
    emit_slots_to_stm32(slots, valid_count, sel.slot);
}

void ble_auditor_select_next_device(void)
{
    NearbySlot     slots[kNearbyOledSlots];
    SelectedTarget sel = {};
    uint8_t valid_count = sync_selection_and_snapshot(slots, &sel, true);
    if (valid_count == 0) {
        uart_emit_tel_dev(0, 0, false, 0, false, "-");
        return;
    }

    Serial.printf("[UI] Selected slot %u: %s (%s)\n",
                  static_cast<unsigned int>(sel.slot + 1U),
                  sel.label,
                  sel.connectable ? "OPN" : "BCN");
    emit_slots_to_stm32(slots, valid_count, sel.slot);
}

void ble_auditor_run_gatt_check_once(ble_poll_fn_t poll_uart_fn)
{
    s_in_gatt_check = true;

    SelectedTarget sel = snapshot_selected_target();
    if (sel.valid) {
        /* Priority 1: Directly audit the OLED-highlighted target. */
        stop_scan_if_running();
        if (!sel.connectable) {
            if (still_armed(poll_uart_fn)) {
                uart_emit_tel_gatt("INFO_NONCONN", 0x0000U, 0x00U, "BEACON_NO_GATT");
            }
        } else {
            check_one_target(0U, sel.addr, poll_uart_fn);
        }
    } else {
        /* Priority 2: Fall back to NVS allowlist entries (USB console workflow). */
        run_allowlist_gatt_round(poll_uart_fn);
    }

    s_in_gatt_check = false;

    /* If disarmed back to Mode 1 mid-check, safely resume passive scanning now. */
    if (ble_auditor_get_mode() == MODE_PASSIVE_AUDIT) {
        reset_audit_window();
        start_passive_scan();
    }
}

static void insert_pick_top_rssi(PickEntry *entries, uint8_t &count, uint8_t max_entries,
                                 NimBLEAdvertisedDevice &dev)
{
    int rssi = dev.getRSSI();
    uint8_t dst = count;
    if (count >= max_entries) {
        uint8_t weakest = 0;
        for (uint8_t i = 1; i < count; ++i) {
            if (entries[i].rssi < entries[weakest].rssi) {
                weakest = i;
            }
        }
        if (rssi <= entries[weakest].rssi) {
            return;
        }
        dst = weakest;
    } else {
        count++;
    }

    PickEntry &e  = entries[dst];
    e.addr        = dev.getAddress();
    e.rssi        = rssi;
    e.connectable = adv_is_connectable_fixed(&dev);
    e.name[0]     = '\0';
    if (dev.haveName()) {
        snprintf(e.name, sizeof(e.name), "%s", dev.getName().c_str());
    }
}

uint8_t ble_auditor_run_pick_scan(PickEntry *out_entries, uint8_t max_entries)
{
    if (out_entries == nullptr || max_entries == 0) {
        return 0;
    }

    stop_scan_if_running();

    portENTER_CRITICAL(&s_ble_mux);
    s_picking = true;
    portEXIT_CRITICAL(&s_ble_mux);

    NimBLEScan *scan = NimBLEDevice::getScan();
    scan->clearResults();
    scan->setActiveScan(false);
    scan->setInterval(100);
    scan->setWindow(99);
    scan->setDuplicateFilter(true);
    scan->setMaxResults(0xFF);
    NimBLEScanResults results = scan->start(PICK_SCAN_SEC, false);

    portENTER_CRITICAL(&s_ble_mux);
    s_picking = false;
    portEXIT_CRITICAL(&s_ble_mux);

    uint8_t count = 0;
    for (int i = 0; i < results.getCount(); ++i) {
        NimBLEAdvertisedDevice dev = results.getDevice(static_cast<uint32_t>(i));
        insert_pick_top_rssi(out_entries, count, max_entries, dev);
    }
    scan->clearResults();
    scan->setMaxResults(0);

    std::sort(out_entries, out_entries + count,
              [](const PickEntry &a, const PickEntry &b) { return a.rssi > b.rssi; });

    if (ble_auditor_get_mode() == MODE_PASSIVE_AUDIT) {
        reset_audit_window();
        start_passive_scan();
    }
    return count;
}
