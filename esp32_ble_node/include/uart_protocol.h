#ifndef UART_PROTOCOL_H
#define UART_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include "app_types.h"

typedef void (*uart_mode_callback_t)(AppMode next_mode);

int     uart_hex_nibble(char c);
uint8_t uart_proto_crc8(const uint8_t *data, size_t len);

void uart_emit_tel_audit(uint16_t total, uint16_t conn, uint16_t uuids, int16_t rssi_avg);
void uart_emit_tel_dev(uint8_t idx, uint8_t count, bool selected, int16_t rssi,
                       bool connectable, const char *label);
void uart_emit_tel_gatt(const char *verdict, uint16_t handle, uint8_t sec_flags, const char *detail);
void uart_emit_tel_stat(uint8_t state, uint32_t uptime_s);

void uart_poll_commands(uart_mode_callback_t on_mode_change);

#endif /* UART_PROTOCOL_H */
