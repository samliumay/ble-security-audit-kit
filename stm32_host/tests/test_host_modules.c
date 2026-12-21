#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "protocol.h"
#include "sd_logger.h"
#include "uart_ringbuf.h"

static void test_crc8_vectors(void)
{
    const char *sample = "CMD,MODE,1";
    uint8_t c1 = proto_crc8((const uint8_t *)sample, strlen(sample));
    uint8_t c2 = proto_crc8((const uint8_t *)sample, strlen(sample));
    assert(c1 == c2);

    const char *sample_diff = "CMD,MODE,2";
    uint8_t c3 = proto_crc8((const uint8_t *)sample_diff, strlen(sample_diff));
    assert(c1 != c3);

    /* Standard CRC-8/SMBUS check value for "123456789" is 0xF4 */
    const char *std_vec = "123456789";
    assert(proto_crc8((const uint8_t *)std_vec, 9U) == 0xF4U);
}

static void test_protocol_cmd_mode(void)
{
    char buf[64];
    int n = proto_format_cmd_mode(buf, sizeof(buf), APP_MODE_PASSIVE_AUDIT);
    assert(n > 0);
    assert(buf[0] == '$');
    assert(buf[n - 1] == '\n');

    proto_message_t msg;
    assert(proto_parse_line(buf, &msg));
    assert(msg.type == PROTO_MSG_CMD_MODE);
    assert(msg.data.cmd_mode == APP_MODE_PASSIVE_AUDIT);

    /* Invalid mode rejected by formatter */
    assert(proto_format_cmd_mode(buf, sizeof(buf), (app_mode_t)9) == -1);

    /* Buffer too small rejected */
    assert(proto_format_cmd_mode(buf, 8U, APP_MODE_IDLE) == -1);
}

static void test_protocol_tel_audit(void)
{
    proto_audit_t in = {
        .total_devices = 42U,
        .connectable_devices = 19U,
        .service_uuids = 11U,
        .rssi_avg_dbm = -67
    };

    char buf[PROTO_MAX_LINE_LEN];
    int n = proto_format_tel_audit(buf, sizeof(buf), &in);
    assert(n > 0);

    proto_message_t msg;
    assert(proto_parse_line(buf, &msg));
    assert(msg.type == PROTO_MSG_TEL_AUDIT);
    assert(msg.data.audit.total_devices == 42U);
    assert(msg.data.audit.connectable_devices == 19U);
    assert(msg.data.audit.service_uuids == 11U);
    assert(msg.data.audit.rssi_avg_dbm == -67);

    /* Boundary RSSI values (-128 and +20 dBm) */
    in.rssi_avg_dbm = -128;
    assert(proto_format_tel_audit(buf, sizeof(buf), &in) > 0);
    assert(proto_parse_line(buf, &msg));
    assert(msg.data.audit.rssi_avg_dbm == -128);

    in.rssi_avg_dbm = 20;
    assert(proto_format_tel_audit(buf, sizeof(buf), &in) > 0);
    assert(proto_parse_line(buf, &msg));
    assert(msg.data.audit.rssi_avg_dbm == 20);
}

static void test_protocol_tel_dev(void)
{
    char buf[PROTO_MAX_LINE_LEN];
    proto_message_t msg;

    /* Normal nearby connectable device with negative RSSI */
    proto_dev_t in = {
        .idx = 2U,
        .count = 4U,
        .selected = true,
        .rssi_dbm = -73,
        .connectable = true,
        .label = "LabSensor1"
    };
    int n = proto_format_tel_dev(buf, sizeof(buf), &in);
    assert(n > 0);
    assert(proto_parse_line(buf, &msg));
    assert(msg.type == PROTO_MSG_TEL_DEV);
    assert(msg.data.dev.idx == 2U);
    assert(msg.data.dev.count == 4U);
    assert(msg.data.dev.selected == true);
    assert(msg.data.dev.rssi_dbm == -73);
    assert(msg.data.dev.connectable == true);
    assert(strcmp(msg.data.dev.label, "LabSensor1") == 0);

    /* Empty-list sentinel (matches ESP32 uart_emit_tel_dev(0, 0, false, 0, false, "-")) */
    proto_dev_t empty = {
        .idx = 0U,
        .count = 0U,
        .selected = false,
        .rssi_dbm = 0,
        .connectable = false,
        .label = ""
    };
    n = proto_format_tel_dev(buf, sizeof(buf), &empty);
    assert(n > 0);
    assert(proto_parse_line(buf, &msg));
    assert(msg.type == PROTO_MSG_TEL_DEV);
    assert(msg.data.dev.idx == 0U);
    assert(msg.data.dev.count == 0U);
    assert(strcmp(msg.data.dev.label, "-") == 0);

    /* Delimiter sanitization inside device label */
    proto_dev_t dirty = {
        .idx = 0U,
        .count = 1U,
        .selected = true,
        .rssi_dbm = -58,
        .connectable = false,
        .label = "A,B*C$D"
    };
    n = proto_format_tel_dev(buf, sizeof(buf), &dirty);
    assert(n > 0);
    assert(proto_parse_line(buf, &msg));
    assert(strcmp(msg.data.dev.label, "A_B_C_D") == 0);

    /* Out-of-range idx/count invariants rejected by formatter */
    proto_dev_t bad_idx = dirty;
    bad_idx.idx = 1U;
    bad_idx.count = 1U; /* idx >= count */
    assert(proto_format_tel_dev(buf, sizeof(buf), &bad_idx) == -1);

    bad_idx.idx = 1U;
    bad_idx.count = 0U; /* non-zero idx with count == 0 */
    assert(proto_format_tel_dev(buf, sizeof(buf), &bad_idx) == -1);

    bad_idx.idx = 0U;
    bad_idx.count = PROTO_MAX_NEARBY_DEVS + 1U;
    assert(proto_format_tel_dev(buf, sizeof(buf), &bad_idx) == -1);
}

static void test_protocol_tel_gatt(void)
{
    proto_gatt_check_t in;
    memset(&in, 0, sizeof(in));
    strcpy(in.verdict, "PASS_AUTH_REQ");
    in.handle = 0x002AU;
    in.sec_flags = 0x07U;
    strcpy(in.detail, "ATT_ERR_AUTHEN");

    char buf[PROTO_MAX_LINE_LEN];
    int n = proto_format_tel_gatt(buf, sizeof(buf), &in);
    assert(n > 0);

    proto_message_t msg;
    assert(proto_parse_line(buf, &msg));
    assert(msg.type == PROTO_MSG_TEL_GATT);
    assert(strcmp(msg.data.gatt.verdict, "PASS_AUTH_REQ") == 0);
    assert(msg.data.gatt.handle == 0x002AU);
    assert(msg.data.gatt.sec_flags == 0x07U);
    assert(strcmp(msg.data.gatt.detail, "ATT_ERR_AUTHEN") == 0);

    /* Sanitize delimiters inside detail */
    strcpy(in.detail, "BAD,CHAR*TEST$");
    n = proto_format_tel_gatt(buf, sizeof(buf), &in);
    assert(n > 0);
    assert(proto_parse_line(buf, &msg));
    assert(strcmp(msg.data.gatt.detail, "BAD_CHAR_TEST_") == 0);
}

static void test_protocol_tel_stat(void)
{
    proto_stat_t in = {
        .state = 2U,
        .uptime_s = 123456UL
    };

    char buf[PROTO_MAX_LINE_LEN];
    int n = proto_format_tel_stat(buf, sizeof(buf), &in);
    assert(n > 0);

    /* Ensure CRLF handling works cleanly */
    char crlf[PROTO_MAX_LINE_LEN + 8U];
    snprintf(crlf, sizeof(crlf), "\r\n%.*s\r\n", n - 1, buf);

    proto_message_t msg;
    assert(proto_parse_line(crlf, &msg));
    assert(msg.type == PROTO_MSG_TEL_STAT);
    assert(msg.data.stat.state == 2U);
    assert(msg.data.stat.uptime_s == 123456UL);
}

static void test_protocol_malformed_rejection(void)
{
    proto_audit_t in = {10U, 5U, 3U, -55};
    char buf[PROTO_MAX_LINE_LEN];
    int n = proto_format_tel_audit(buf, sizeof(buf), &in);
    assert(n > 0);

    proto_message_t msg;

    /* Flip one payload character -> CRC must fail */
    char bad_crc[PROTO_MAX_LINE_LEN];
    strcpy(bad_crc, buf);
    bad_crc[11] = (bad_crc[11] == '1') ? '2' : '1';
    assert(!proto_parse_line(bad_crc, &msg));

    /* Missing leading '$' */
    assert(!proto_parse_line(buf + 1, &msg));

    /* Missing '*' checksum delimiter */
    assert(!proto_parse_line("$CMD,MODE,1\n", &msg));

    /* Truncated checksum (including exact trailing '*' for OOB safety) */
    assert(!proto_parse_line("$CMD,MODE,1*", &msg));
    assert(!proto_parse_line("$CMD,MODE,1*\n", &msg));
    assert(!proto_parse_line("$CMD,MODE,1*A", &msg));
    assert(!proto_parse_line("$CMD,MODE,1*A\n", &msg));

    /* Leading whitespace or ERANGE overflow in numeric fields (with valid CRC) */
    const char *ws_body = "TEL,STAT, 1,10";
    uint8_t ws_crc = proto_crc8((const uint8_t *)ws_body, strlen(ws_body));
    char ws_frame[64];
    snprintf(ws_frame, sizeof(ws_frame), "$%s*%02X\n", ws_body, (unsigned int)ws_crc);
    assert(!proto_parse_line(ws_frame, &msg));

    const char *ovf_body = "TEL,STAT,1,99999999999999999999999";
    uint8_t ovf_crc = proto_crc8((const uint8_t *)ovf_body, strlen(ovf_body));
    char ovf_frame[80];
    snprintf(ovf_frame, sizeof(ovf_frame), "$%s*%02X\n", ovf_body, (unsigned int)ovf_crc);
    assert(!proto_parse_line(ovf_frame, &msg));

    /* Trailing garbage after checksum */
    char trailing[PROTO_MAX_LINE_LEN + 8U];
    snprintf(trailing, sizeof(trailing), "%.*sX\n", n - 1, buf);
    assert(!proto_parse_line(trailing, &msg));

    /* Unknown message type with valid CRC */
    const char *unk_body = "TEL,UNKNOWN,1,2";
    uint8_t crc = proto_crc8((const uint8_t *)unk_body, strlen(unk_body));
    char unk_frame[64];
    snprintf(unk_frame, sizeof(unk_frame), "$%s*%02X\n", unk_body, (unsigned int)crc);
    assert(!proto_parse_line(unk_frame, &msg));

    /* Extra 9th CSV field in TEL,DEV must be rejected (even with valid CRC) */
    const char *extra_dev = "TEL,DEV,0,1,1,-60,1,My,Name";
    crc = proto_crc8((const uint8_t *)extra_dev, strlen(extra_dev));
    char bad_frame[80];
    snprintf(bad_frame, sizeof(bad_frame), "$%s*%02X\n", extra_dev, (unsigned int)crc);
    assert(!proto_parse_line(bad_frame, &msg));

    /* Out-of-range idx >= count and count == 0 with idx != 0 in TEL,DEV */
    const char *oob_dev1 = "TEL,DEV,2,2,1,-60,1,Dev";
    crc = proto_crc8((const uint8_t *)oob_dev1, strlen(oob_dev1));
    snprintf(bad_frame, sizeof(bad_frame), "$%s*%02X\n", oob_dev1, (unsigned int)crc);
    assert(!proto_parse_line(bad_frame, &msg));

    const char *oob_dev2 = "TEL,DEV,1,0,0,0,0,-";
    crc = proto_crc8((const uint8_t *)oob_dev2, strlen(oob_dev2));
    snprintf(bad_frame, sizeof(bad_frame), "$%s*%02X\n", oob_dev2, (unsigned int)crc);
    assert(!proto_parse_line(bad_frame, &msg));

    /* Out-of-range RSSI and leading '+' in signed fields rejected */
    const char *bad_rssi1 = "TEL,AUDIT,5,2,1,-129";
    crc = proto_crc8((const uint8_t *)bad_rssi1, strlen(bad_rssi1));
    snprintf(bad_frame, sizeof(bad_frame), "$%s*%02X\n", bad_rssi1, (unsigned int)crc);
    assert(!proto_parse_line(bad_frame, &msg));

    const char *bad_rssi2 = "TEL,AUDIT,5,2,1,+5";
    crc = proto_crc8((const uint8_t *)bad_rssi2, strlen(bad_rssi2));
    snprintf(bad_frame, sizeof(bad_frame), "$%s*%02X\n", bad_rssi2, (unsigned int)crc);
    assert(!proto_parse_line(bad_frame, &msg));

    /* "0x" prefix in TEL,GATT hex fields rejected */
    const char *bad_hex = "TEL,GATT,PASS_COMPLIANT,0x002A,07,OK";
    crc = proto_crc8((const uint8_t *)bad_hex, strlen(bad_hex));
    snprintf(bad_frame, sizeof(bad_frame), "$%s*%02X\n", bad_hex, (unsigned int)crc);
    assert(!proto_parse_line(bad_frame, &msg));
}

static void test_ringbuf_basic_and_overflow(void)
{
    uart_ringbuf_t rb;
    ringbuf_init(&rb);

    uint8_t out = 0U;
    assert(ringbuf_available(&rb) == 0U);
    assert(!ringbuf_pop(&rb, &out));
    assert(ringbuf_dropped_count(&rb) == 0U);

    /* Capacity is UART_RINGBUF_SIZE - 1 (4095 bytes) */
    const uint16_t max_cap = UART_RINGBUF_SIZE - 1U;
    for (uint16_t i = 0U; i < max_cap; ++i) {
        assert(ringbuf_push_isr(&rb, (uint8_t)(i & 0xFFU)));
    }
    assert(ringbuf_available(&rb) == max_cap);

    /* Next 7 pushes must fail and increment dropped counter */
    for (uint16_t i = 0U; i < 7U; ++i) {
        assert(!ringbuf_push_isr(&rb, 0xAAU));
    }
    assert(ringbuf_dropped_count(&rb) == 7U);

    /* Pop all bytes and verify exact FIFO ordering */
    for (uint16_t i = 0U; i < max_cap; ++i) {
        assert(ringbuf_pop(&rb, &out));
        assert(out == (uint8_t)(i & 0xFFU));
    }
    assert(ringbuf_available(&rb) == 0U);
    assert(!ringbuf_pop(&rb, &out));

    ringbuf_reset_stats(&rb);
    assert(ringbuf_dropped_count(&rb) == 0U);
}

static void test_ringbuf_wraparound_bursts(void)
{
    uart_ringbuf_t rb;
    ringbuf_init(&rb);

    /* Exercise multiple full wrap-arounds with uneven chunk sizes */
    uint32_t seq_tx = 0U;
    uint32_t seq_rx = 0U;
    for (int round = 0; round < 50; ++round) {
        for (int i = 0; i < 73; ++i) {
            assert(ringbuf_push_isr(&rb, (uint8_t)(seq_tx++ & 0xFFU)));
        }
        assert(ringbuf_available(&rb) == 73U);
        for (int i = 0; i < 73; ++i) {
            uint8_t b = 0U;
            assert(ringbuf_pop(&rb, &b));
            assert(b == (uint8_t)(seq_rx++ & 0xFFU));
        }
    }
    assert(ringbuf_dropped_count(&rb) == 0U);
    assert(ringbuf_available(&rb) == 0U);

    /* Explicitly verify ringbuf_available() when head has wrapped below tail (head < tail) */
    ringbuf_init(&rb);
    for (uint16_t i = 0U; i < 4000U; ++i) {
        assert(ringbuf_push_isr(&rb, 0x11U));
    }
    for (uint16_t i = 0U; i < 3950U; ++i) {
        uint8_t b = 0U;
        assert(ringbuf_pop(&rb, &b));
    }
    /* Now tail=3950, head=4000; push 200 more so head wraps to 104 < tail */
    for (uint16_t i = 0U; i < 200U; ++i) {
        assert(ringbuf_push_isr(&rb, 0x22U));
    }
    assert(rb.head < rb.tail);
    assert(ringbuf_available(&rb) == 250U);
}

static void test_ble_security_grading(void)
{
    uint8_t score = 0U;

    /* Quiet ambient audit -> Grade A */
    proto_audit_t quiet = { .total_devices = 5U, .connectable_devices = 0U, .service_uuids = 1U, .rssi_avg_dbm = -82 };
    assert(proto_compute_audit_grade(&quiet, &score) == 'A');
    assert(score >= 85U);

    /* Crowded exposed ambient audit -> Grade F */
    proto_audit_t exposed = { .total_devices = 10U, .connectable_devices = 10U, .service_uuids = 15U, .rssi_avg_dbm = -50 };
    assert(proto_compute_audit_grade(&exposed, &score) == 'F');
    assert(score < 40U);

    /* GATT security verdicts -> all Mode 2 outcomes */
    proto_gatt_check_t gatt;
    memset(&gatt, 0, sizeof(gatt));

    strcpy(gatt.verdict, "PASS_AUTH_MITM");
    assert(proto_compute_gatt_grade(&gatt, &score) == 'A');
    assert(score == 96U);

    strcpy(gatt.verdict, "PASS_COMPLIANT");
    assert(proto_compute_gatt_grade(&gatt, &score) == 'A');
    assert(score == 92U);

    strcpy(gatt.verdict, "PASS_AUTH_REQ");
    assert(proto_compute_gatt_grade(&gatt, &score) == 'A');
    assert(score == 86U);

    strcpy(gatt.verdict, "INFO_NO_CHARS");
    assert(proto_compute_gatt_grade(&gatt, &score) == 'B');
    assert(score == 78U);

    strcpy(gatt.verdict, "INFO_NONCONN");
    assert(proto_compute_gatt_grade(&gatt, &score) == '-');
    assert(score == 0U);

    strcpy(gatt.verdict, "WARN_JUST_WORKS");
    assert(proto_compute_gatt_grade(&gatt, &score) == 'C');
    assert(score == 60U);

    strcpy(gatt.verdict, "WARN_CLEARTEXT");
    assert(proto_compute_gatt_grade(&gatt, &score) == 'F');
    assert(score == 25U);

    strcpy(gatt.verdict, "FAIL_WEAK_KEY");
    assert(proto_compute_gatt_grade(&gatt, &score) == 'F');
    assert(score == 15U);

    strcpy(gatt.verdict, "WAIT_TARGET");
    assert(proto_compute_gatt_grade(&gatt, &score) == '-');
    assert(score == 0U);

    strcpy(gatt.verdict, "ERR_CONNECT");
    assert(proto_compute_gatt_grade(&gatt, &score) == '-');
    assert(score == 0U);

    strcpy(gatt.verdict, "ERR_ALLOWLIST");
    assert(proto_compute_gatt_grade(&gatt, &score) == '-');
    assert(score == 0U);
}

static void test_overlong_line_discard(void)
{
    proto_line_framer_t framer;
    proto_framer_init(&framer);

    /* Feed an overlong 200-byte garbage line whose tail looks like a valid frame. */
    char valid[64];
    int vlen = proto_format_cmd_mode(valid, sizeof(valid), APP_MODE_IDLE);
    assert(vlen > 0);

    int overflows = 0;
    int readies = 0;
    for (int i = 0; i < 160; ++i) {
        proto_framer_status_t st = proto_framer_feed(&framer, (uint8_t)'A');
        if (st == PROTO_FRAME_OVERFLOW) {
            overflows++;
        } else if (st == PROTO_FRAME_READY) {
            readies++;
        }
    }
    /* Append a valid frame BEFORE the newline: must still be discarded! */
    for (int i = 0; i < vlen - 1; ++i) {
        proto_framer_status_t st = proto_framer_feed(&framer, (uint8_t)valid[i]);
        assert(st == PROTO_FRAME_NONE);
    }
    assert(proto_framer_feed(&framer, (uint8_t)'\n') == PROTO_FRAME_NONE);
    assert(overflows == 1);
    assert(readies == 0);

    /* Next normal frame after '\n' must be framed and parsed cleanly. */
    proto_framer_status_t final_st = PROTO_FRAME_NONE;
    for (int i = 0; i < vlen; ++i) {
        final_st = proto_framer_feed(&framer, (uint8_t)valid[i]);
    }
    assert(final_st == PROTO_FRAME_READY);
    proto_message_t msg;
    assert(proto_parse_line(framer.buf, &msg));
    assert(msg.type == PROTO_MSG_CMD_MODE);
    assert(msg.data.cmd_mode == APP_MODE_IDLE);
}

static void test_sd_logger_csv_stall_format(void)
{
    const char *hdr = sd_logger_csv_header();
    assert(strstr(hdr, "sd_stall_ms,sd_max_stall_ms") != NULL);

    char row[192];
    proto_audit_t audit = { .total_devices = 12U, .connectable_devices = 4U, .service_uuids = 6U, .rssi_avg_dbm = -71 };
    int n = sd_logger_format_audit_csv(row, sizeof(row), 10000UL, &audit, 3850U, 14UL, 42UL);
    assert(n > 0);
    assert(strcmp(row, "10000,AUDIT,12,4,6,-71,3850,14,42\r\n") == 0);

    proto_gatt_check_t gatt;
    memset(&gatt, 0, sizeof(gatt));
    strcpy(gatt.verdict, "WARN_CLEARTEXT");
    gatt.handle = 0x0015U;
    gatt.sec_flags = 0x00U;
    strcpy(gatt.detail, "T1:OPEN_UNAUTH_READ");
    n = sd_logger_format_gatt_csv(row, sizeof(row), 15000UL, &gatt, 3820U, 8UL, 42UL);
    assert(n > 0);
    assert(strcmp(row, "15000,GATT_CHK,WARN_CLEARTEXT,0x0015,0x00,T1:OPEN_UNAUTH_READ,3820,8,42\r\n") == 0);

    uint8_t score = 0U;
    char grade = proto_compute_audit_grade(&audit, &score);
    n = sd_logger_format_grade_csv(row, sizeof(row), 10000UL, "AUDIT", grade, score, 3850U, 14UL, 42UL);
    assert(n > 0);
    assert(strstr(row, ",GRADE,AUDIT,") != NULL);
    assert(strstr(row, ",3850,14,42\r\n") != NULL);

    /* Empty scope and undersized buffers rejected */
    assert(sd_logger_format_grade_csv(row, sizeof(row), 10000UL, "", grade, score, 3850U, 0UL, 0UL) == -1);
    assert(sd_logger_format_audit_csv(row, 8U, 10000UL, &audit, 3850U, 0UL, 0UL) == -1);
}

int main(void)
{
    test_crc8_vectors();
    test_protocol_cmd_mode();
    test_protocol_tel_audit();
    test_protocol_tel_dev();
    test_protocol_tel_gatt();
    test_protocol_tel_stat();
    test_protocol_malformed_rejection();
    test_overlong_line_discard();
    test_ringbuf_basic_and_overflow();
    test_ringbuf_wraparound_bursts();
    test_ble_security_grading();
    test_sd_logger_csv_stall_format();

    printf("ALL HOST MODULE UNIT TESTS PASSED (12/12 groups).\n");
    return 0;
}
