#include "uart_protocol.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>

/* Wire limits synchronized with stm32_host/Core/Inc/protocol.h */
static constexpr size_t  kProtoMaxLineLen   = 128U;
static constexpr size_t  kProtoVerdictLen   = 20U;
static constexpr size_t  kProtoDetailLen    = 32U;
static constexpr size_t  kProtoDevLabelLen  = 12U;
static constexpr int16_t kProtoRssiMin      = -128;
static constexpr int16_t kProtoRssiMax      = 20;

static char   s_cmd_buf[kProtoMaxLineLen];
static size_t s_cmd_len     = 0;
static bool   s_cmd_discard = false;

int uart_hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    return -1;
}

/* CRC-8/SMBUS: poly 0x07 (x^8 + x^2 + x + 1), init 0x00, matching stm32_host/protocol.c. */
uint8_t uart_proto_crc8(const uint8_t *data, size_t len)
{
    if (data == nullptr) {
        return 0x00U;
    }

    uint8_t crc = 0x00U;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (uint8_t b = 0; b < 8U; ++b) {
            if ((crc & 0x80U) != 0U) {
                crc = static_cast<uint8_t>((crc << 1U) ^ 0x07U);
            } else {
                crc = static_cast<uint8_t>(crc << 1U);
            }
        }
    }
    return crc;
}

static int16_t clamp_rssi(int16_t rssi)
{
    if (rssi < kProtoRssiMin) return kProtoRssiMin;
    if (rssi > kProtoRssiMax) return kProtoRssiMax;
    return rssi;
}

static void sanitize_token(char *dst, size_t dst_cap, const char *src, const char *fallback)
{
    if (dst == nullptr || dst_cap == 0U) {
        return;
    }

    size_t j = 0;
    if (src != nullptr) {
        for (size_t i = 0; src[i] != '\0' && (j + 1U) < dst_cap; ++i) {
            unsigned char ch = static_cast<unsigned char>(src[i]);
            if (ch >= 0x20U && ch <= 0x7EU && ch != ',' && ch != '*' && ch != '$') {
                dst[j++] = static_cast<char>(ch);
            } else {
                dst[j++] = '_';
            }
        }
    }

    if (j == 0 && fallback != nullptr) {
        for (size_t i = 0; fallback[i] != '\0' && (j + 1U) < dst_cap; ++i) {
            dst[j++] = fallback[i];
        }
    }
    dst[j] = '\0';
}

static void send_framed_body(const char *body)
{
    if (body == nullptr || body[0] == '\0') {
        return;
    }

    size_t  len = strlen(body);
    uint8_t crc = uart_proto_crc8(reinterpret_cast<const uint8_t *>(body), len);

    char frame[kProtoMaxLineLen];
    int n = snprintf(frame, sizeof(frame), "$%s*%02X\n", body, static_cast<unsigned int>(crc));
    if (n > 0 && static_cast<size_t>(n) < sizeof(frame)) {
        Serial2.write(reinterpret_cast<const uint8_t *>(frame), static_cast<size_t>(n));
        Serial.print("[TX->STM32] ");
        Serial.print(frame);
    }
}

void uart_emit_tel_audit(uint16_t total, uint16_t conn, uint16_t uuids, int16_t rssi_avg)
{
    char body[96];
    int n = snprintf(
        body,
        sizeof(body),
        "TEL,AUDIT,%u,%u,%u,%d",
        static_cast<unsigned int>(total),
        static_cast<unsigned int>(conn),
        static_cast<unsigned int>(uuids),
        static_cast<int>(clamp_rssi(rssi_avg))
    );
    if (n > 0 && static_cast<size_t>(n) < sizeof(body)) {
        send_framed_body(body);
    }
}

void uart_emit_tel_dev(uint8_t idx, uint8_t count, bool selected, int16_t rssi,
                       bool connectable, const char *label)
{
    char safe_label[kProtoDevLabelLen];
    sanitize_token(safe_label, sizeof(safe_label), label, "-");

    char body[96];
    int n = snprintf(
        body,
        sizeof(body),
        "TEL,DEV,%u,%u,%u,%d,%u,%s",
        static_cast<unsigned int>(idx),
        static_cast<unsigned int>(count),
        selected ? 1U : 0U,
        static_cast<int>(clamp_rssi(rssi)),
        connectable ? 1U : 0U,
        safe_label
    );
    if (n > 0 && static_cast<size_t>(n) < sizeof(body)) {
        send_framed_body(body);
    }
}

void uart_emit_tel_gatt(const char *verdict, uint16_t handle, uint8_t sec_flags, const char *detail)
{
    char safe_verdict[kProtoVerdictLen];
    char safe_detail[kProtoDetailLen];
    sanitize_token(safe_verdict, sizeof(safe_verdict), verdict, "ERR_INTERNAL");
    sanitize_token(safe_detail, sizeof(safe_detail), detail, "-");

    char body[112];
    int n = snprintf(
        body,
        sizeof(body),
        "TEL,GATT,%s,%04X,%02X,%s",
        safe_verdict,
        static_cast<unsigned int>(handle),
        static_cast<unsigned int>(sec_flags),
        safe_detail
    );
    if (n > 0 && static_cast<size_t>(n) < sizeof(body)) {
        send_framed_body(body);
    }
}

void uart_emit_tel_stat(uint8_t state, uint32_t uptime_s)
{
    char body[64];
    int n = snprintf(
        body,
        sizeof(body),
        "TEL,STAT,%u,%lu",
        static_cast<unsigned int>(state),
        static_cast<unsigned long>(uptime_s)
    );
    if (n > 0 && static_cast<size_t>(n) < sizeof(body)) {
        send_framed_body(body);
    }
}

static void parse_stm32_command(const char *line, uart_mode_callback_t on_mode_change)
{
    if (line == nullptr || line[0] != '$') {
        return;
    }

    const char *body = line + 1;
    const char *star = strchr(body, '*');
    if (star == nullptr) {
        return;
    }

    size_t body_len = static_cast<size_t>(star - body);
    if (body_len == 0 || star[1] == '\0' || star[2] == '\0' || star[3] != '\0') {
        return;
    }

    int hi = uart_hex_nibble(star[1]);
    int lo = uart_hex_nibble(star[2]);
    if (hi < 0 || lo < 0) {
        return;
    }

    uint8_t expected_crc = static_cast<uint8_t>((hi << 4) | lo);
    uint8_t computed_crc = uart_proto_crc8(reinterpret_cast<const uint8_t *>(body), body_len);
    if (expected_crc != computed_crc) {
        Serial.println("[RX<-STM32] Bad CRC frame ignored");
        return;
    }

    if (on_mode_change != nullptr && strncmp(body, "CMD,MODE,", 9) == 0 && body_len == 10) {
        char m = body[9];
        if (m == '0')      on_mode_change(MODE_IDLE);
        else if (m == '1') on_mode_change(MODE_PASSIVE_AUDIT);
        else if (m == '2') on_mode_change(MODE_GATT_SEC_CHECK);
    }
}

void uart_poll_commands(uart_mode_callback_t on_mode_change)
{
    while (Serial2.available() > 0) {
        char ch = static_cast<char>(Serial2.read());
        if (ch == '\r') {
            continue;
        }
        /* '$' cannot appear inside a valid frame body; resync immediately on noise or truncation. */
        if (ch == '$') {
            s_cmd_discard = false;
            s_cmd_len     = 0;
            s_cmd_buf[s_cmd_len++] = ch;
            continue;
        }
        if (ch == '\n') {
            if (s_cmd_discard) {
                s_cmd_discard = false;
                s_cmd_len = 0;
            } else if (s_cmd_len > 0) {
                s_cmd_buf[s_cmd_len] = '\0';
                parse_stm32_command(s_cmd_buf, on_mode_change);
                s_cmd_len = 0;
            }
        } else if (s_cmd_discard) {
            continue;
        } else if ((s_cmd_len + 1U) < sizeof(s_cmd_buf)) {
            s_cmd_buf[s_cmd_len++] = ch;
        } else {
            s_cmd_len = 0;
            s_cmd_discard = true;
        }
    }
}
