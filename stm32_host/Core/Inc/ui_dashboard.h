#ifndef UI_DASHBOARD_H
#define UI_DASHBOARD_H

#include <stdbool.h>
#include <stdint.h>
#include "protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    app_mode_t         mode;
    uint16_t           vbat_mv;
    bool               low_batt_warn;
    bool               sd_ready;
    uint32_t           sd_max_stall_ms;
    uint32_t           uart_dropped;
    uint32_t           uart_errors;
    uint32_t           crc_errors;
    uint32_t           esp_uptime_s;
    proto_audit_t      last_audit;
    proto_gatt_check_t last_gatt;
    bool               has_gatt_result;
    char               audit_grade;
    uint8_t            audit_score;
    char               gatt_grade;
    uint8_t            gatt_score;
    uint8_t            view_page; /* 0 = Nearby BLE list, 1 = Room summary */
    proto_dev_t        nearby[PROTO_MAX_NEARBY_DEVS];
    uint8_t            nearby_count;
    uint8_t            selected_idx;
} dashboard_state_t;

void ui_dashboard_render(const dashboard_state_t *st);

#ifdef __cplusplus
}
#endif

#endif /* UI_DASHBOARD_H */
