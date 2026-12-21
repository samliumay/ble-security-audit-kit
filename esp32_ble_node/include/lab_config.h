#ifndef LAB_CONFIG_H
#define LAB_CONFIG_H

/*
 * Defensive BLE Compliance Auditor configuration.
 * Mode 2 connects only as an unauthenticated Central to either the operator's
 * OLED-selected target or an NVS-allowlisted peripheral (managed via USB
 * console `pick` / `allow <#|mac>`). Set TARGET_LAB_PERIPHERAL_MAC to a real
 * MAC only to pre-seed the allowlist at boot; leave zeroed to seed nothing.
 */
#define TARGET_LAB_PERIPHERAL_MAC "00:00:00:00:00:00"
#define LAB_ALLOWLIST_MAX         8U

/* USB console `pick` passive scan parameters */
#define PICK_SCAN_SEC             5U
#define PICK_LIST_MAX             32U

/* STM32F407 USART2 <-> ESP32 UART2 link parameters */
#define UART_LINK_RX_PIN          16   /* STM32 PA2 (USART2_TX) */
#define UART_LINK_TX_PIN          17   /* STM32 PA3 (USART2_RX) */

/* Must match stm32_host/Core/Src/main.c (115200 default; 460800 for bench T4). */
#define UART_LINK_BAUD            115200

/* Mode 1 (PASSIVE_AUDIT) anonymized aggregation parameters */
#define AUDIT_WINDOW_MS           1000UL
#define AUDIT_HASH_ROTATE_MS      60000UL
#define AUDIT_DEDUP_SLOTS         128U

/* Heartbeat & Mode 2 audit cadence */
#define STAT_HEARTBEAT_MS         2000UL
#define GATT_AUDIT_SCAN_SEC       3U
#define GATT_AUDIT_INTERVAL_MS    5000UL

#endif /* LAB_CONFIG_H */
