/*
 * 128x64 SSD1306 dashboard renderer (21 columns x 8 pages using 5x7+1px font):
 *   Page 0: Mode header (BLE counts + grade on NEARBY, or mode + battery voltage)
 *   Page 1: Horizontal divider bar (y = 11)
 *   Page 2..5: Active view body (NEARBY 4-row browser, SUMMARY stats, or SEC-CHK)
 *   Page 6: Low-battery alert, button hint on NEARBY, or UART drop/CRC/err line
 *   Page 7: Compact status bar (SD health + uptime or link counters)
 */
#include "ui_dashboard.h"
#include "ssd1306_i2c3.h"

#include <stdio.h>
#include <string.h>

static void render_gatt_screen(const dashboard_state_t *st)
{
    char line[32];
    const char *target_label = "TARGET";
    if (st->nearby_count > 0U &&
        st->selected_idx < st->nearby_count &&
        st->selected_idx < PROTO_MAX_NEARBY_DEVS &&
        st->nearby[st->selected_idx].label[0] != '\0') {
        target_label = st->nearby[st->selected_idx].label;
    }

    if (!st->has_gatt_result) {
        (void)snprintf(line, sizeof(line), "CHK: %.16s", target_label);
        ssd1306_draw_str(0U, 2U, line);
        ssd1306_draw_str(0U, 3U, "Connecting GATT...");
        ssd1306_draw_str(0U, 4U, "Testing unauth read");
        ssd1306_draw_str(0U, 5U, "PA0 short -> back");
        return;
    }

    const char *v = st->last_gatt.verdict;
    /* Strip leading "T<n>:" target prefix when present to expose service type. */
    const char *kind = st->last_gatt.detail;
    const char *colon = strchr(kind, ':');
    if (colon != NULL && colon[1] != '\0') {
        kind = colon + 1;
    }
    if (kind[0] == '\0') {
        kind = "CustomGATT";
    }

    if (strcmp(v, "WARN_CLEARTEXT") == 0) {
        ssd1306_draw_str(0U, 2U, "GRADE F - EXPOSED!");
        (void)snprintf(line, sizeof(line), "Open: %.15s", kind);
        ssd1306_draw_str(0U, 3U, line);
        ssd1306_draw_str(0U, 4U, "No auth/encrypt req!");
        ssd1306_draw_str(0U, 5U, "Fix: Enable LESC+MITM");
    } else if (strcmp(v, "WARN_JUST_WORKS") == 0) {
        ssd1306_draw_str(0U, 2U, "GRADE C - WEAK ENC");
        (void)snprintf(line, sizeof(line), "Weak: %.15s", kind);
        ssd1306_draw_str(0U, 3U, line);
        ssd1306_draw_str(0U, 4U, "Just Works (no MITM)");
        ssd1306_draw_str(0U, 5U, "Fix: Require Passkey");
    } else if (strncmp(v, "PASS_", 5U) == 0) {
        ssd1306_draw_str(0U, 2U, "GRADE A - SAFE");
        ssd1306_draw_str(0U, 3U, "Unauth read blocked");
        ssd1306_draw_str(0U, 4U, "Auth + MITM active");
        ssd1306_draw_str(0U, 5U, "GATT compliant!");
    } else if (strcmp(v, "INFO_NONCONN") == 0) {
        ssd1306_draw_str(0U, 2U, "BEACON (NON-CONN)");
        ssd1306_draw_str(0U, 3U, "No GATT connections");
        ssd1306_draw_str(0U, 4U, "Broadcast-only BLE");
        ssd1306_draw_str(0U, 5U, "Pick an OPN device");
    } else if (strcmp(v, "INFO_NO_CHARS") == 0) {
        ssd1306_draw_str(0U, 2U, "GRADE B - MINIMAL");
        ssd1306_draw_str(0U, 3U, "No open custom chars");
        ssd1306_draw_str(0U, 4U, "Only std GAP/GATT");
        ssd1306_draw_str(0U, 5U, "Low exposure surface");
    } else if (strcmp(v, "ERR_CONNECT") == 0) {
        ssd1306_draw_str(0U, 2U, "CONNECT FAILED");
        (void)snprintf(line, sizeof(line), "Tgt: %.16s", target_label);
        ssd1306_draw_str(0U, 3U, line);
        ssd1306_draw_str(0U, 4U, "Ignored or MAC moved");
        ssd1306_draw_str(0U, 5U, "Pick other OPN dev");
    } else if (strcmp(v, "ERR_DISCONNECT") == 0) {
        ssd1306_draw_str(0U, 2U, "LINK DROPPED");
        (void)snprintf(line, sizeof(line), "Tgt: %.16s", target_label);
        ssd1306_draw_str(0U, 3U, line);
        ssd1306_draw_str(0U, 4U, "RF drop during probe");
        ssd1306_draw_str(0U, 5U, "Wait retry/PA0 back");
    } else {
        (void)snprintf(line, sizeof(line), "RES: %.16s", v);
        ssd1306_draw_str(0U, 2U, line);
        (void)snprintf(line, sizeof(line), "H:%04X SEC:%02X",
                       (unsigned int)st->last_gatt.handle,
                       (unsigned int)st->last_gatt.sec_flags);
        ssd1306_draw_str(0U, 3U, line);
        (void)snprintf(line, sizeof(line), "%.21s", st->last_gatt.detail);
        ssd1306_draw_str(0U, 4U, line);
        ssd1306_draw_str(0U, 5U, "PA0 short -> back");
    }
}

static void render_nearby_screen(const dashboard_state_t *st, char *line, size_t line_cap)
{
    if (st->nearby_count == 0U) {
        ssd1306_draw_str(0U, 2U, "Scanning nearby BLE..");
        ssd1306_draw_str(0U, 3U, "Passive mode active");
        ssd1306_draw_str(0U, 4U, "No devices yet");
        return;
    }

    for (uint8_t i = 0U; i < st->nearby_count && i < PROTO_MAX_NEARBY_DEVS; ++i) {
        const proto_dev_t *d = &st->nearby[i];
        char cursor = (i == st->selected_idx) ? '>' : ' ';
        const char *tag = d->connectable ? "OPN" : "BCN";
        /* 1 + 11 + 1 + 4 + 1 + 3 = 21 chars exact fit across 128 px. */
        (void)snprintf(
            line,
            line_cap,
            "%c%-11.11s %4d %s",
            cursor,
            d->label,
            (int)d->rssi_dbm,
            tag
        );
        ssd1306_draw_str(0U, (uint8_t)(2U + i), line);
    }
}

static void render_summary_screen(const dashboard_state_t *st, char *line, size_t line_cap)
{
    char grd = (st->audit_grade >= 'A' && st->audit_grade <= 'F') ? st->audit_grade : '-';
    (void)snprintf(
        line,
        line_cap,
        "ROOM:%c(%u) BLE:%u",
        grd,
        (unsigned int)st->audit_score,
        (unsigned int)st->last_audit.total_devices
    );
    ssd1306_draw_str(0U, 2U, line);

    (void)snprintf(
        line,
        line_cap,
        "Conn Open: %u",
        (unsigned int)st->last_audit.connectable_devices
    );
    ssd1306_draw_str(0U, 3U, line);

    (void)snprintf(
        line,
        line_cap,
        "Svc UUIDs: %u",
        (unsigned int)st->last_audit.service_uuids
    );
    ssd1306_draw_str(0U, 4U, line);

    if (st->last_audit.total_devices == 0U) {
        ssd1306_draw_str(0U, 5U, "Avg RSSI : -- dBm");
    } else {
        (void)snprintf(
            line,
            line_cap,
            "Avg RSSI : %d dBm",
            (int)st->last_audit.rssi_avg_dbm
        );
        ssd1306_draw_str(0U, 5U, line);
    }
}

void ui_dashboard_render(const dashboard_state_t *st)
{
    if (!ssd1306_is_ready() || st == NULL) {
        return;
    }

    /* Sized generously for worst-case %lu formatting (avoids -Wformat-truncation);
     * ssd1306_draw_str() clips cleanly at 21 columns (128 px). */
    char line[80];
    bool nearby_view = (st->mode == APP_MODE_PASSIVE_AUDIT && st->view_page == 0U);
    ssd1306_clear();

    /* Page 0: Header */
    if (st->mode == APP_MODE_GATT_SEC_CHECK) {
        (void)snprintf(
            line,
            sizeof(line),
            "SEC-CHK   BAT:%u.%02uV",
            (unsigned int)(st->vbat_mv / 1000U),
            (unsigned int)((st->vbat_mv % 1000U) / 10U)
        );
    } else if (nearby_view) {
        char grd = (st->audit_grade >= 'A' && st->audit_grade <= 'F') ? st->audit_grade : '-';
        (void)snprintf(
            line,
            sizeof(line),
            "BLE:%-2u OPN:%-2u GRD:%c",
            (unsigned int)st->last_audit.total_devices,
            (unsigned int)st->last_audit.connectable_devices,
            grd
        );
    } else {
        const char *mode_label = (st->mode == APP_MODE_IDLE) ? "IDLE" : "SUMMARY";
        (void)snprintf(
            line,
            sizeof(line),
            "%-8s  BAT:%u.%02uV",
            mode_label,
            (unsigned int)(st->vbat_mv / 1000U),
            (unsigned int)((st->vbat_mv % 1000U) / 10U)
        );
    }
    ssd1306_draw_str(0U, 0U, line);

    /* Page 1: Divider line */
    for (uint8_t x = 0U; x < SSD1306_WIDTH; ++x) {
        ssd1306_set_pixel(x, 11U, true);
    }

    /* Pages 2..5: View body */
    if (st->mode == APP_MODE_GATT_SEC_CHECK) {
        render_gatt_screen(st);
    } else if (nearby_view) {
        render_nearby_screen(st, line, sizeof(line));
    } else {
        render_summary_screen(st, line, sizeof(line));
    }

    /* Page 6: Low-battery alert, button hint on NEARBY, or UART diagnostics */
    if (st->low_batt_warn) {
        ssd1306_draw_str(0U, 6U, "WARN: LOW BATTERY!");
    } else if (nearby_view) {
        ssd1306_draw_str(0U, 6U, "BOOT:Sel PA0:2s Test");
    } else if (st->uart_errors > 0U) {
        (void)snprintf(
            line,
            sizeof(line),
            "DRP:%lu CRC:%lu E:%lu",
            (unsigned long)st->uart_dropped,
            (unsigned long)st->crc_errors,
            (unsigned long)st->uart_errors
        );
        ssd1306_draw_str(0U, 6U, line);
    } else {
        (void)snprintf(
            line,
            sizeof(line),
            "DRP:%lu CRC:%lu",
            (unsigned long)st->uart_dropped,
            (unsigned long)st->crc_errors
        );
        ssd1306_draw_str(0U, 6U, line);
    }

    /* Page 7: Compact status bar */
    if (nearby_view) {
        (void)snprintf(
            line,
            sizeof(line),
            "DRP:%lu CRC:%lu SD:%s",
            (unsigned long)st->uart_dropped,
            (unsigned long)st->crc_errors,
            st->sd_ready ? "OK" : "NO"
        );
    } else if (st->sd_ready) {
        (void)snprintf(
            line,
            sizeof(line),
            "SD:OK %lums UP:%lus",
            (unsigned long)st->sd_max_stall_ms,
            (unsigned long)st->esp_uptime_s
        );
    } else {
        (void)snprintf(
            line,
            sizeof(line),
            "SD:NO UP:%lus",
            (unsigned long)st->esp_uptime_s
        );
    }
    ssd1306_draw_str(0U, 7U, line);

    (void)ssd1306_flush();
}
