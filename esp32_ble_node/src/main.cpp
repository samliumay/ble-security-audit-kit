#include <Arduino.h>

#include "allowlist_nvs.h"
#include "app_types.h"
#include "ble_auditor.h"
#include "lab_config.h"
#include "uart_protocol.h"
#include "usb_console.h"

/* Onboard ESP32 BOOT button (GPIO0, active-LOW) advances OLED nearby cursor. */
static constexpr uint8_t  kEspBootBtnPin  = 0;
static constexpr uint32_t kBtnDebounceMs  = 50UL;

static uint32_t s_last_salt_rotate_ms = 0;
static uint32_t s_last_audit_emit_ms  = 0;
static uint32_t s_last_stat_emit_ms   = 0;
static uint32_t s_last_gatt_audit_ms  = 0;
static bool     s_gatt_audit_due      = false;

static bool     s_boot_prev_raw  = false;
static bool     s_boot_stable    = false;
static uint32_t s_boot_change_ms = 0;

static void poll_esp_boot_button(uint32_t now_ms)
{
    bool raw_pressed = (digitalRead(kEspBootBtnPin) == LOW);
    if (raw_pressed != s_boot_prev_raw) {
        s_boot_prev_raw  = raw_pressed;
        s_boot_change_ms = now_ms;
    }
    if ((now_ms - s_boot_change_ms) < kBtnDebounceMs) {
        return;
    }
    if (raw_pressed != s_boot_stable) {
        s_boot_stable = raw_pressed;
        if (s_boot_stable && ble_auditor_get_mode() == MODE_PASSIVE_AUDIT) {
            ble_auditor_select_next_device();
        }
    }
}

static void on_stm32_mode_command(AppMode next_mode)
{
    AppMode prev = ble_auditor_get_mode();
    ble_auditor_apply_mode(next_mode);
    if (next_mode == MODE_GATT_SEC_CHECK && prev != MODE_GATT_SEC_CHECK) {
        s_gatt_audit_due = true;
    }
}

static void poll_stm32_uart(void)
{
    uart_poll_commands(on_stm32_mode_command);
}

void setup()
{
    pinMode(kEspBootBtnPin, INPUT_PULLUP);
    Serial.begin(115200);
    Serial2.begin(UART_LINK_BAUD, SERIAL_8N1, UART_LINK_RX_PIN, UART_LINK_TX_PIN);

    Serial.println("\n=== CMPE 453 ESP32 Defensive BLE Security Auditor ===");
    Serial.printf("UART2 link: %d Bd (RX=GPIO%d, TX=GPIO%d)\n",
                  UART_LINK_BAUD, UART_LINK_RX_PIN, UART_LINK_TX_PIN);

    allowlist_load();
    allowlist_print();
    usb_console_print_help();

    ble_auditor_init();

    uint32_t now = millis();
    s_last_salt_rotate_ms = now;
    s_last_audit_emit_ms  = now;
    s_last_stat_emit_ms   = now;
    s_last_gatt_audit_ms  = now;
    s_boot_prev_raw       = (digitalRead(kEspBootBtnPin) == LOW);
    s_boot_stable         = s_boot_prev_raw;
    s_boot_change_ms      = now;
}

void loop()
{
    poll_stm32_uart();
    usb_console_poll();

    uint32_t now = millis();
    poll_esp_boot_button(now);

    AppMode mode = ble_auditor_get_mode();

    /* Mode 1: Emit 1-second anonymized exposure summary + live OLED nearby list. */
    if (mode == MODE_PASSIVE_AUDIT && (now - s_last_audit_emit_ms) >= AUDIT_WINDOW_MS) {
        s_last_audit_emit_ms = now;
        ble_auditor_emit_audit_window();
        ble_auditor_emit_nearby_devices();
    }

    /* Rotate RAM-only privacy salt every 60 s (after closing any due audit window). */
    if ((now - s_last_salt_rotate_ms) >= AUDIT_HASH_ROTATE_MS) {
        s_last_salt_rotate_ms = now;
        ble_auditor_rotate_salt();
    }

    /* Mode 2: Periodic defensive GATT compliance probe with true post-check cooldown. */
    if (mode == MODE_GATT_SEC_CHECK &&
        (s_gatt_audit_due || (now - s_last_gatt_audit_ms) >= GATT_AUDIT_INTERVAL_MS)) {
        s_gatt_audit_due = false;
        ble_auditor_run_gatt_check_once(poll_stm32_uart);
        s_last_gatt_audit_ms = millis();
    }

    now = millis();
    if ((now - s_last_stat_emit_ms) >= STAT_HEARTBEAT_MS) {
        s_last_stat_emit_ms = now;
        uart_emit_tel_stat(static_cast<uint8_t>(ble_auditor_get_mode()), now / 1000UL);
    }

    delay(10);
}
