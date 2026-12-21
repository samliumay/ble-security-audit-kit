#include "allowlist_nvs.h"
#include "uart_protocol.h"

#include <Arduino.h>
#include <Preferences.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

/*
 * Guarded by s_allow_mux: NimBLE scan callbacks on Core 0 query
 * allowlist_find_index() while loop() on Core 1 mutates entries.
 * All NVS flash I/O runs strictly outside the spinlock.
 */
static portMUX_TYPE s_allow_mux   = portMUX_INITIALIZER_UNLOCKED;
static char         s_allow[LAB_ALLOWLIST_MAX][18];
static uint8_t      s_allow_count = 0;
static Preferences  s_prefs;
static bool         s_prefs_ready = false;

bool allowlist_is_valid_mac(const char *mac)
{
    if (mac == nullptr || strlen(mac) != 17U) {
        return false;
    }
    if (strcasecmp(mac, "00:00:00:00:00:00") == 0 ||
        strcasecmp(mac, "AA:BB:CC:DD:EE:FF") == 0 ||
        strcasecmp(mac, "FF:FF:FF:FF:FF:FF") == 0) {
        return false;
    }
    for (size_t i = 0; i < 17U; ++i) {
        if ((i % 3U) == 2U) {
            if (mac[i] != ':') return false;
        } else {
            if (uart_hex_nibble(mac[i]) < 0) return false;
        }
    }
    return true;
}

static int find_index_unlocked(const char *mac)
{
    for (uint8_t i = 0; i < s_allow_count; ++i) {
        if (strcasecmp(s_allow[i], mac) == 0) {
            return i;
        }
    }
    return -1;
}

static void save_snapshot_to_nvs(const char snapshot[LAB_ALLOWLIST_MAX][18], uint8_t count)
{
    if (!s_prefs_ready) {
        return;
    }

    s_prefs.putUChar("n", count);
    for (uint8_t i = 0; i < LAB_ALLOWLIST_MAX; ++i) {
        char key[8];
        snprintf(key, sizeof(key), "m%u", static_cast<unsigned int>(i));
        if (i < count) {
            s_prefs.putString(key, snapshot[i]);
        } else if (s_prefs.isKey(key)) {
            s_prefs.remove(key);
        }
    }
}

uint8_t allowlist_count(void)
{
    portENTER_CRITICAL(&s_allow_mux);
    uint8_t count = s_allow_count;
    portEXIT_CRITICAL(&s_allow_mux);
    return count;
}

int allowlist_find_index(const char *mac)
{
    if (mac == nullptr) {
        return -1;
    }
    portENTER_CRITICAL(&s_allow_mux);
    int idx = find_index_unlocked(mac);
    portEXIT_CRITICAL(&s_allow_mux);
    return idx;
}

bool allowlist_add(const char *mac, bool persist)
{
    if (!allowlist_is_valid_mac(mac)) {
        return false;
    }

    char normalized[18];
    for (size_t i = 0; i < 17U; ++i) {
        normalized[i] = static_cast<char>(tolower(static_cast<unsigned char>(mac[i])));
    }
    normalized[17] = '\0';

    char    snapshot[LAB_ALLOWLIST_MAX][18];
    uint8_t snap_count = 0;
    bool    added      = false;

    portENTER_CRITICAL(&s_allow_mux);
    if (find_index_unlocked(normalized) < 0 && s_allow_count < LAB_ALLOWLIST_MAX) {
        memcpy(s_allow[s_allow_count], normalized, sizeof(normalized));
        s_allow_count++;
        added = true;
        if (persist) {
            snap_count = s_allow_count;
            memcpy(snapshot, s_allow, sizeof(snapshot));
        }
    }
    portEXIT_CRITICAL(&s_allow_mux);

    if (added && persist) {
        save_snapshot_to_nvs(snapshot, snap_count);
    }
    return added;
}

bool allowlist_remove(uint8_t index)
{
    char    snapshot[LAB_ALLOWLIST_MAX][18];
    uint8_t snap_count = 0;
    bool    removed    = false;

    portENTER_CRITICAL(&s_allow_mux);
    if (index < s_allow_count) {
        for (uint8_t i = index; i + 1U < s_allow_count; ++i) {
            memcpy(s_allow[i], s_allow[i + 1U], sizeof(s_allow[i]));
        }
        s_allow_count--;
        snap_count = s_allow_count;
        memcpy(snapshot, s_allow, sizeof(snapshot));
        removed = true;
    }
    portEXIT_CRITICAL(&s_allow_mux);

    if (removed) {
        save_snapshot_to_nvs(snapshot, snap_count);
    }
    return removed;
}

void allowlist_load(void)
{
    s_prefs_ready = s_prefs.begin("allowlist", false);
    if (!s_prefs_ready) {
        Serial.println("[ALLOW] Warning: NVS unavailable; allowlist is RAM-only");
    }

    portENTER_CRITICAL(&s_allow_mux);
    s_allow_count = 0;
    portEXIT_CRITICAL(&s_allow_mux);

    if (s_prefs_ready) {
        uint8_t n = s_prefs.getUChar("n", 0);
        for (uint8_t i = 0; i < n && i < LAB_ALLOWLIST_MAX; ++i) {
            char key[8];
            snprintf(key, sizeof(key), "m%u", static_cast<unsigned int>(i));
            String mac = s_prefs.getString(key, "");
            (void)allowlist_add(mac.c_str(), false);
        }
    }

    /* Optional compile-time seed (ignored while it is the placeholder). */
    (void)allowlist_add(TARGET_LAB_PERIPHERAL_MAC, true);
}

void allowlist_print(void)
{
    char    snapshot[LAB_ALLOWLIST_MAX][18];
    uint8_t snap_count = 0;

    portENTER_CRITICAL(&s_allow_mux);
    snap_count = s_allow_count;
    memcpy(snapshot, s_allow, sizeof(snapshot));
    portEXIT_CRITICAL(&s_allow_mux);

    Serial.printf("[ALLOW] %u/%u entries\n",
                  static_cast<unsigned int>(snap_count),
                  static_cast<unsigned int>(LAB_ALLOWLIST_MAX));
    for (uint8_t i = 0; i < snap_count; ++i) {
        Serial.printf("[ALLOW] T%u  %s\n", static_cast<unsigned int>(i + 1U), snapshot[i]);
    }
}
