#include "usb_console.h"
#include "allowlist_nvs.h"
#include "ble_auditor.h"
#include "lab_config.h"

#include <Arduino.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char   s_console_buf[64];
static size_t s_console_len = 0;
static bool   s_console_discard = false;

/* Kept in RAM only until next `pick`; never sent to STM32, OLED, or SD. */
static PickEntry s_pick[PICK_LIST_MAX];
static uint8_t   s_pick_count = 0;

static bool parse_strict_index(const char *arg, uint8_t max_val, uint8_t *out_idx)
{
    if (arg == nullptr || *arg == '\0' || out_idx == nullptr) {
        return false;
    }
    if (isspace(static_cast<unsigned char>(*arg)) || *arg == '+' || *arg == '-') {
        return false;
    }
    errno = 0;
    char *end = nullptr;
    long val = strtol(arg, &end, 10);
    if (errno == ERANGE || end == arg || *end != '\0' || val < 1 || val > static_cast<long>(max_val)) {
        return false;
    }
    *out_idx = static_cast<uint8_t>(val);
    return true;
}

static bool block_if_mode2_active(const char *tag)
{
    if (ble_auditor_get_mode() == MODE_GATT_SEC_CHECK) {
        Serial.printf("[%s] Disarm Mode 2 on the STM32 first (short press PA0).\n", tag);
        return true;
    }
    return false;
}

static void console_pick(void)
{
    if (block_if_mode2_active("PICK")) {
        return;
    }

    Serial.printf("[PICK] Passive scan for %u s...\n", static_cast<unsigned int>(PICK_SCAN_SEC));
    s_pick_count = ble_auditor_run_pick_scan(s_pick, PICK_LIST_MAX);

    Serial.println("[PICK] #   MAC                RSSI  CONN  NAME");
    for (uint8_t i = 0; i < s_pick_count; ++i) {
        const PickEntry &e = s_pick[i];
        Serial.printf("[PICK] %-2u  %s  %4d  %-4s  %s\n",
                      static_cast<unsigned int>(i + 1U),
                      e.addr.toString().c_str(),
                      e.rssi,
                      e.connectable ? "yes" : "no",
                      e.name[0] != '\0' ? e.name : "-");
    }
    Serial.println("[PICK] Add only devices you own or may test: allow <#>");
}

static void console_allow(const char *arg)
{
    if (block_if_mode2_active("ALLOW")) {
        return;
    }
    while (*arg == ' ') arg++;

    char mac[18];
    if (strlen(arg) == 17U && strchr(arg, ':') != nullptr) {
        snprintf(mac, sizeof(mac), "%s", arg);
    } else {
        uint8_t idx = 0;
        if (!parse_strict_index(arg, s_pick_count, &idx)) {
            Serial.println("[ALLOW] Invalid index or MAC; run pick first.");
            return;
        }
        snprintf(mac, sizeof(mac), "%s", s_pick[idx - 1U].addr.toString().c_str());
    }

    if (allowlist_find_index(mac) >= 0) {
        Serial.printf("[ALLOW] %s is already on the list\n", mac);
    } else if (!allowlist_add(mac, true)) {
        Serial.println("[ALLOW] Not added: invalid/broadcast MAC or list full.");
    } else {
        Serial.printf("[ALLOW] Added %s\n", mac);
    }
    allowlist_print();
}

static void console_remove(const char *arg)
{
    if (block_if_mode2_active("ALLOW")) {
        return;
    }
    while (*arg == ' ') arg++;

    uint8_t idx = 0;
    if (parse_strict_index(arg, LAB_ALLOWLIST_MAX, &idx) && allowlist_remove(idx - 1U)) {
        Serial.println("[ALLOW] Removed");
    } else {
        Serial.println("[ALLOW] Unknown number");
    }
    allowlist_print();
}

static void handle_console_line(char *line)
{
    while (*line == ' ') line++;
    size_t len = strlen(line);
    while (len > 0 && line[len - 1U] == ' ') {
        line[--len] = '\0';
    }

    if (strcmp(line, "pick") == 0) {
        console_pick();
    } else if (strncmp(line, "allow ", 6) == 0) {
        console_allow(line + 6);
    } else if (strncmp(line, "remove ", 7) == 0) {
        console_remove(line + 7);
    } else if (strcmp(line, "list") == 0) {
        allowlist_print();
    } else if (line[0] != '\0') {
        usb_console_print_help();
    }
}

void usb_console_print_help(void)
{
    Serial.println("[HELP] pick | allow <#|mac> | remove <#> | list");
}

void usb_console_poll(void)
{
    while (Serial.available() > 0) {
        char ch = static_cast<char>(Serial.read());
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            if (s_console_discard) {
                s_console_discard = false;
                s_console_len = 0;
            } else {
                s_console_buf[s_console_len] = '\0';
                handle_console_line(s_console_buf);
                s_console_len = 0;
            }
        } else if (s_console_discard) {
            continue;
        } else if ((s_console_len + 1U) < sizeof(s_console_buf)) {
            s_console_buf[s_console_len++] = ch;
        } else {
            /* Discard overlong console line until next '\n'. */
            s_console_len = 0;
            s_console_discard = true;
        }
    }
}
