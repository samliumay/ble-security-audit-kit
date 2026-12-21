#include "protocol.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* CRC-8/SMBUS: poly 0x07 (x^8 + x^2 + x + 1), init 0x00, no reflection/XOR. */
uint8_t proto_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0x00U;
    if (data == NULL) {
        return 0x00U;
    }

    for (size_t i = 0U; i < len; ++i) {
        crc ^= data[i];
        for (uint8_t bit = 0U; bit < 8U; ++bit) {
            if ((crc & 0x80U) != 0U) {
                crc = (uint8_t)((crc << 1U) ^ 0x07U);
            } else {
                crc = (uint8_t)(crc << 1U);
            }
        }
    }
    return crc;
}

void proto_framer_init(proto_line_framer_t *framer)
{
    if (framer == NULL) {
        return;
    }
    framer->len = 0U;
    framer->discarding = false;
    framer->buf[0] = '\0';
}

proto_framer_status_t proto_framer_feed(proto_line_framer_t *framer, uint8_t byte)
{
    if (framer == NULL) {
        return PROTO_FRAME_NONE;
    }
    if (byte == (uint8_t)'\r') {
        return PROTO_FRAME_NONE;
    }
    if (byte == (uint8_t)'\n') {
        if (framer->discarding) {
            framer->discarding = false;
            framer->len = 0U;
            return PROTO_FRAME_NONE;
        }
        if (framer->len == 0U) {
            return PROTO_FRAME_NONE;
        }
        framer->buf[framer->len] = '\0';
        framer->len = 0U;
        return PROTO_FRAME_READY;
    }
    if (framer->discarding) {
        return PROTO_FRAME_NONE;
    }
    if ((framer->len + 1U) < sizeof(framer->buf)) {
        framer->buf[framer->len++] = (char)byte;
        return PROTO_FRAME_NONE;
    }

    /* Overlong line: drop buffered prefix and ignore remaining bytes until '\n'. */
    framer->len = 0U;
    framer->discarding = true;
    return PROTO_FRAME_OVERFLOW;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    return -1;
}

static int finalize_frame(char *out, size_t out_cap, const char *body)
{
    size_t body_len = strlen(body);
    /* '$' + body + '*' + 2 hex + '\n' + '\0' */
    if (out == NULL || body_len == 0U || (body_len + 6U) > out_cap) {
        return -1;
    }

    uint8_t crc = proto_crc8((const uint8_t *)body, body_len);
    int n = snprintf(out, out_cap, "$%s*%02X\n", body, (unsigned int)crc);
    if (n < 0 || (size_t)n >= out_cap) {
        return -1;
    }
    return n;
}

static void sanitize_token(char *dst, size_t dst_cap, const char *src)
{
    if (dst == NULL || dst_cap == 0U) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }

    size_t j = 0U;
    for (size_t i = 0U; src[i] != '\0' && j + 1U < dst_cap; ++i) {
        unsigned char ch = (unsigned char)src[i];
        if (ch >= 0x20U && ch <= 0x7EU && ch != ',' && ch != '*' && ch != '$') {
            dst[j++] = (char)ch;
        } else {
            dst[j++] = '_';
        }
    }
    dst[j] = '\0';
}

int proto_format_cmd_mode(char *out, size_t out_cap, app_mode_t mode)
{
    unsigned int m = (unsigned int)mode;
    if (m > (unsigned int)APP_MODE_GATT_SEC_CHECK) {
        return -1;
    }

    char body[PROTO_MAX_LINE_LEN];
    int n = snprintf(body, sizeof(body), "CMD,MODE,%u", m);
    if (n <= 0 || (size_t)n >= sizeof(body)) {
        return -1;
    }
    return finalize_frame(out, out_cap, body);
}

int proto_format_tel_audit(char *out, size_t out_cap, const proto_audit_t *audit)
{
    if (audit == NULL) {
        return -1;
    }

    char body[PROTO_MAX_LINE_LEN];
    int n = snprintf(
        body,
        sizeof(body),
        "TEL,AUDIT,%u,%u,%u,%d",
        (unsigned int)audit->total_devices,
        (unsigned int)audit->connectable_devices,
        (unsigned int)audit->service_uuids,
        (int)audit->rssi_avg_dbm
    );
    if (n <= 0 || (size_t)n >= sizeof(body)) {
        return -1;
    }
    return finalize_frame(out, out_cap, body);
}

/* Wire range limits matching esp32_ble_node/src/uart_protocol.cpp. */
#define PROTO_RSSI_MIN_DBM (-128)
#define PROTO_RSSI_MAX_DBM 20

static bool dev_slot_valid(uint32_t idx, uint32_t count)
{
    if (count > PROTO_MAX_NEARBY_DEVS) {
        return false;
    }
    /* Empty-list sentinel uses (idx=0, count=0); otherwise idx must index [0, count-1]. */
    return (count == 0U) ? (idx == 0U) : (idx < count);
}

int proto_format_tel_dev(char *out, size_t out_cap, const proto_dev_t *dev)
{
    if (dev == NULL || !dev_slot_valid(dev->idx, dev->count)) {
        return -1;
    }

    char label_safe[PROTO_DEV_LABEL_LEN];
    sanitize_token(label_safe, sizeof(label_safe), dev->label);
    if (label_safe[0] == '\0') {
        label_safe[0] = '-';
        label_safe[1] = '\0';
    }

    char body[PROTO_MAX_LINE_LEN];
    int n = snprintf(
        body,
        sizeof(body),
        "TEL,DEV,%u,%u,%u,%d,%u,%s",
        (unsigned int)dev->idx,
        (unsigned int)dev->count,
        dev->selected ? 1U : 0U,
        (int)dev->rssi_dbm,
        dev->connectable ? 1U : 0U,
        label_safe
    );
    if (n <= 0 || (size_t)n >= sizeof(body)) {
        return -1;
    }
    return finalize_frame(out, out_cap, body);
}

int proto_format_tel_gatt(char *out, size_t out_cap, const proto_gatt_check_t *gatt)
{
    if (gatt == NULL) {
        return -1;
    }

    char verdict_safe[PROTO_VERDICT_LEN];
    char detail_safe[PROTO_DETAIL_LEN];
    sanitize_token(verdict_safe, sizeof(verdict_safe), gatt->verdict);
    sanitize_token(detail_safe, sizeof(detail_safe), gatt->detail);

    if (verdict_safe[0] == '\0') {
        return -1;
    }

    char body[PROTO_MAX_LINE_LEN];
    int n = snprintf(
        body,
        sizeof(body),
        "TEL,GATT,%s,%04X,%02X,%s",
        verdict_safe,
        (unsigned int)gatt->handle,
        (unsigned int)gatt->sec_flags,
        detail_safe
    );
    if (n <= 0 || (size_t)n >= sizeof(body)) {
        return -1;
    }
    return finalize_frame(out, out_cap, body);
}

int proto_format_tel_stat(char *out, size_t out_cap, const proto_stat_t *stat)
{
    if (stat == NULL) {
        return -1;
    }

    char body[PROTO_MAX_LINE_LEN];
    int n = snprintf(
        body,
        sizeof(body),
        "TEL,STAT,%u,%lu",
        (unsigned int)stat->state,
        (unsigned long)stat->uptime_s
    );
    if (n <= 0 || (size_t)n >= sizeof(body)) {
        return -1;
    }
    return finalize_frame(out, out_cap, body);
}

static bool parse_u32_base(const char *s, int base, uint32_t *out_val)
{
    if (s == NULL || *s == '\0' || out_val == NULL) {
        return false;
    }

    /* Require pure digits (rejects leading whitespace, signs, and "0x" hex prefixes). */
    for (const char *p = s; *p != '\0'; ++p) {
        unsigned char ch = (unsigned char)*p;
        if (base == 16) {
            if (!isxdigit(ch)) {
                return false;
            }
        } else if (!isdigit(ch)) {
            return false;
        }
    }

    errno = 0;
    char *end = NULL;
    unsigned long val = strtoul(s, &end, base);
    if (errno == ERANGE || end == s || *end != '\0' || val > UINT32_MAX) {
        return false;
    }
    *out_val = (uint32_t)val;
    return true;
}

static bool parse_i32_dec(const char *s, int32_t *out_val)
{
    if (s == NULL || *s == '\0' || out_val == NULL) {
        return false;
    }

    const char *p = s;
    if (*p == '-') {
        ++p;
        if (*p == '\0') {
            return false;
        }
    }
    for (; *p != '\0'; ++p) {
        if (!isdigit((unsigned char)*p)) {
            return false;
        }
    }

    errno = 0;
    char *end = NULL;
    long val = strtol(s, &end, 10);
    if (errno == ERANGE || end == s || *end != '\0' || val < INT32_MIN || val > INT32_MAX) {
        return false;
    }
    *out_val = (int32_t)val;
    return true;
}

/* Split buf in-place on ','. Returns max_fields + 1 if more fields remain. */
static size_t split_csv(char *buf, char *fields[], size_t max_fields)
{
    size_t count = 0U;
    char *p = buf;

    for (;;) {
        if (count >= max_fields) {
            return max_fields + 1U;
        }
        fields[count++] = p;
        char *comma = strchr(p, ',');
        if (comma == NULL) {
            break;
        }
        *comma = '\0';
        p = comma + 1;
    }
    return count;
}

bool proto_parse_line(const char *line, proto_message_t *out_msg)
{
    if (line == NULL || out_msg == NULL) {
        return false;
    }

    memset(out_msg, 0, sizeof(*out_msg));

    /* Skip leading CR/LF or whitespace. */
    while (*line == '\r' || *line == '\n' || *line == ' ') {
        ++line;
    }

    if (*line != '$') {
        return false;
    }

    const char *body_start = line + 1;
    const char *star = strchr(body_start, '*');
    if (star == NULL) {
        return false;
    }

    size_t body_len = (size_t)(star - body_start);
    if (body_len == 0U || body_len >= PROTO_MAX_LINE_LEN) {
        return false;
    }

    /* Validate 2 hex CRC digits followed only by optional CR/LF/NUL. */
    if (star[1] == '\0' || star[2] == '\0') {
        return false;
    }
    int hi = hex_nibble(star[1]);
    int lo = hex_nibble(star[2]);
    if (hi < 0 || lo < 0) {
        return false;
    }
    const char *tail = star + 3;
    while (*tail == '\r' || *tail == '\n') {
        ++tail;
    }
    if (*tail != '\0') {
        return false;
    }

    uint8_t expected_crc = (uint8_t)((hi << 4) | lo);
    uint8_t computed_crc = proto_crc8((const uint8_t *)body_start, body_len);
    if (expected_crc != computed_crc) {
        return false;
    }

    char work[PROTO_MAX_LINE_LEN];
    memcpy(work, body_start, body_len);
    work[body_len] = '\0';

    char *fields[8];
    size_t nfields = split_csv(work, fields, 8U);
    if (nfields < 3U) {
        return false;
    }

    if (strcmp(fields[0], "CMD") == 0 && strcmp(fields[1], "MODE") == 0) {
        uint32_t m = 0U;
        if (nfields != 3U || !parse_u32_base(fields[2], 10, &m) || m > (uint32_t)APP_MODE_GATT_SEC_CHECK) {
            return false;
        }
        out_msg->type = PROTO_MSG_CMD_MODE;
        out_msg->data.cmd_mode = (app_mode_t)m;
        return true;
    }

    if (strcmp(fields[0], "TEL") == 0 && strcmp(fields[1], "AUDIT") == 0) {
        uint32_t total = 0U;
        uint32_t conn = 0U;
        uint32_t uuids = 0U;
        int32_t rssi = 0;

        if (nfields != 6U) {
            return false;
        }
        if (!parse_u32_base(fields[2], 10, &total) || total > 65535U ||
            !parse_u32_base(fields[3], 10, &conn)  || conn > 65535U ||
            !parse_u32_base(fields[4], 10, &uuids) || uuids > 65535U ||
            !parse_i32_dec(fields[5], &rssi)       ||
            rssi < PROTO_RSSI_MIN_DBM || rssi > PROTO_RSSI_MAX_DBM) {
            return false;
        }

        out_msg->type = PROTO_MSG_TEL_AUDIT;
        out_msg->data.audit.total_devices = (uint16_t)total;
        out_msg->data.audit.connectable_devices = (uint16_t)conn;
        out_msg->data.audit.service_uuids = (uint16_t)uuids;
        out_msg->data.audit.rssi_avg_dbm = (int16_t)rssi;
        return true;
    }

    if (strcmp(fields[0], "TEL") == 0 && strcmp(fields[1], "DEV") == 0) {
        uint32_t idx = 0U;
        uint32_t count = 0U;
        uint32_t sel = 0U;
        int32_t  rssi = 0;
        uint32_t conn = 0U;

        if (nfields != 8U || fields[7][0] == '\0') {
            return false;
        }
        if (!parse_u32_base(fields[2], 10, &idx)   ||
            !parse_u32_base(fields[3], 10, &count) || !dev_slot_valid(idx, count) ||
            !parse_u32_base(fields[4], 10, &sel)   || sel > 1U ||
            !parse_i32_dec(fields[5], &rssi)       ||
            rssi < PROTO_RSSI_MIN_DBM || rssi > PROTO_RSSI_MAX_DBM ||
            !parse_u32_base(fields[6], 10, &conn)  || conn > 1U) {
            return false;
        }

        out_msg->type = PROTO_MSG_TEL_DEV;
        out_msg->data.dev.idx = (uint8_t)idx;
        out_msg->data.dev.count = (uint8_t)count;
        out_msg->data.dev.selected = (sel != 0U);
        out_msg->data.dev.rssi_dbm = (int16_t)rssi;
        out_msg->data.dev.connectable = (conn != 0U);
        sanitize_token(out_msg->data.dev.label, PROTO_DEV_LABEL_LEN, fields[7]);
        return true;
    }

    if (strcmp(fields[0], "TEL") == 0 && strcmp(fields[1], "GATT") == 0) {
        uint32_t handle = 0U;
        uint32_t sec_flags = 0U;

        if (nfields != 6U || fields[2][0] == '\0') {
            return false;
        }
        if (!parse_u32_base(fields[3], 16, &handle) || handle > 0xFFFFU ||
            !parse_u32_base(fields[4], 16, &sec_flags) || sec_flags > 0xFFU) {
            return false;
        }

        out_msg->type = PROTO_MSG_TEL_GATT;
        sanitize_token(out_msg->data.gatt.verdict, PROTO_VERDICT_LEN, fields[2]);
        out_msg->data.gatt.handle = (uint16_t)handle;
        out_msg->data.gatt.sec_flags = (uint8_t)sec_flags;
        sanitize_token(out_msg->data.gatt.detail, PROTO_DETAIL_LEN, fields[5]);
        return true;
    }

    if (strcmp(fields[0], "TEL") == 0 && strcmp(fields[1], "STAT") == 0) {
        uint32_t state = 0U;
        uint32_t uptime = 0U;

        if (nfields != 4U) {
            return false;
        }
        if (!parse_u32_base(fields[2], 10, &state) || state > 255U ||
            !parse_u32_base(fields[3], 10, &uptime)) {
            return false;
        }

        out_msg->type = PROTO_MSG_TEL_STAT;
        out_msg->data.stat.state = (uint8_t)state;
        out_msg->data.stat.uptime_s = uptime;
        return true;
    }

    return false;
}

char proto_score_to_grade(uint8_t score)
{
    if (score >= 85U) {
        return 'A';
    }
    if (score >= 70U) {
        return 'B';
    }
    if (score >= 55U) {
        return 'C';
    }
    if (score >= 40U) {
        return 'D';
    }
    return 'F';
}

char proto_compute_audit_grade(const proto_audit_t *audit, uint8_t *out_score)
{
    if (audit == NULL) {
        if (out_score != NULL) {
            *out_score = 0U;
        }
        return '-';
    }

    int32_t score = 100;
    if (audit->total_devices > 0U) {
        /* Up to -35 pts for high fraction of connectable advertisers */
        uint32_t conn_capped = (audit->connectable_devices > audit->total_devices)
                                   ? (uint32_t)audit->total_devices
                                   : (uint32_t)audit->connectable_devices;
        int32_t conn_pen = (int32_t)((conn_capped * 35U) / (uint32_t)audit->total_devices);
        score -= conn_pen;

        /* Up to -35 pts for abundant advertised service UUIDs (3 pts each) */
        int32_t uuid_pen = (int32_t)audit->service_uuids * 3;
        if (uuid_pen > 35) {
            uuid_pen = 35;
        }
        score -= uuid_pen;

        /* Up to -10 pts for dense nearby connectable footprint (avg RSSI > -60 dBm) */
        if (audit->rssi_avg_dbm > -60 && audit->connectable_devices >= 3U) {
            score -= 10;
        }
    }

    if (score < 0) {
        score = 0;
    }
    if (score > 100) {
        score = 100;
    }

    uint8_t u_score = (uint8_t)score;
    if (out_score != NULL) {
        *out_score = u_score;
    }
    return proto_score_to_grade(u_score);
}

char proto_compute_gatt_grade(const proto_gatt_check_t *gatt, uint8_t *out_score)
{
    if (gatt == NULL || gatt->verdict[0] == '\0') {
        if (out_score != NULL) {
            *out_score = 0U;
        }
        return '-';
    }

    const char *v = gatt->verdict;
    uint8_t score = 0U;

    if (strncmp(v, "WAIT_", 5U) == 0 || strncmp(v, "ERR_", 4U) == 0 ||
        strcmp(v, "INFO_NONCONN") == 0) {
        if (out_score != NULL) {
            *out_score = 0U;
        }
        return '-';
    }

    if (strcmp(v, "PASS_AUTH_MITM") == 0) {
        score = 96U;
    } else if (strcmp(v, "PASS_COMPLIANT") == 0) {
        score = 92U;
    } else if (strcmp(v, "PASS_AUTH_REQ") == 0) {
        score = 86U;
    } else if (strncmp(v, "PASS_", 5U) == 0) {
        score = 85U;
    } else if (strncmp(v, "INFO_", 5U) == 0) {
        score = 78U;
    } else if (strcmp(v, "WARN_JUST_WORKS") == 0) {
        /* Encrypted link but no MITM protection (Just Works pairing) */
        score = 60U;
    } else if (strcmp(v, "WARN_CLEARTEXT") == 0) {
        /* Unauthenticated cleartext custom GATT read exposed */
        score = 25U;
    } else if (strncmp(v, "WARN_", 5U) == 0) {
        score = 48U;
    } else if (strncmp(v, "FAIL_", 5U) == 0) {
        score = 15U;
    } else {
        score = 50U;
    }

    if (out_score != NULL) {
        *out_score = score;
    }
    return proto_score_to_grade(score);
}
