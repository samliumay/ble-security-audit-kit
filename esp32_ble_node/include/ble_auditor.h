#ifndef BLE_AUDITOR_H
#define BLE_AUDITOR_H

#include <NimBLEDevice.h>
#include <stdbool.h>
#include <stdint.h>
#include "app_types.h"
#include "lab_config.h"

struct PickEntry {
    NimBLEAddress addr;
    int           rssi;
    bool          connectable;
    char          name[21];
};

typedef void (*ble_poll_fn_t)(void);

void    ble_auditor_init(void);
AppMode ble_auditor_get_mode(void);
void    ble_auditor_apply_mode(AppMode next_mode);

void ble_auditor_rotate_salt(void);
void ble_auditor_emit_audit_window(void);
void ble_auditor_emit_nearby_devices(void);
void ble_auditor_select_next_device(void);
void ble_auditor_run_gatt_check_once(ble_poll_fn_t poll_uart_fn);

/* Runs a 5 s passive scan for the USB console `pick` command. */
uint8_t ble_auditor_run_pick_scan(PickEntry *out_entries, uint8_t max_entries);

#endif /* BLE_AUDITOR_H */
