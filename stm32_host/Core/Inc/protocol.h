#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PROTO_MAX_LINE_LEN   128U
#define PROTO_VERDICT_LEN    20U
#define PROTO_DETAIL_LEN     32U
#define PROTO_DEV_LABEL_LEN  12U
#define PROTO_MAX_NEARBY_DEVS 4U

typedef enum {
    APP_MODE_IDLE = 0,
    APP_MODE_PASSIVE_AUDIT = 1,
    APP_MODE_GATT_SEC_CHECK = 2
} app_mode_t;

typedef enum {
    PROTO_MSG_NONE = 0,
    PROTO_MSG_CMD_MODE,
    PROTO_MSG_TEL_AUDIT,
    PROTO_MSG_TEL_DEV,
    PROTO_MSG_TEL_GATT,
    PROTO_MSG_TEL_STAT
} proto_msg_type_t;

typedef struct {
    uint8_t idx;
    uint8_t count;
    bool    selected;
    int16_t rssi_dbm;
    bool    connectable;
    char    label[PROTO_DEV_LABEL_LEN];
} proto_dev_t;

typedef struct {
    uint16_t total_devices;
    uint16_t connectable_devices;
    uint16_t service_uuids;
    int16_t  rssi_avg_dbm;
} proto_audit_t;

typedef struct {
    char     verdict[PROTO_VERDICT_LEN];
    uint16_t handle;
    uint8_t  sec_flags;
    char     detail[PROTO_DETAIL_LEN];
} proto_gatt_check_t;

typedef struct {
    uint8_t  state;
    uint32_t uptime_s;
} proto_stat_t;

typedef struct {
    proto_msg_type_t type;
    union {
        app_mode_t         cmd_mode;
        proto_audit_t      audit;
        proto_dev_t        dev;
        proto_gatt_check_t gatt;
        proto_stat_t       stat;
    } data;
} proto_message_t;

typedef struct {
    char   buf[PROTO_MAX_LINE_LEN];
    size_t len;
    bool   discarding;
} proto_line_framer_t;

typedef enum {
    PROTO_FRAME_NONE = 0,
    PROTO_FRAME_READY,
    PROTO_FRAME_OVERFLOW
} proto_framer_status_t;

/**
 * Compute CRC-8/SMBUS (polynomial 0x07, init 0x00, no reflection, no final XOR)
 * over a byte buffer.
 */
uint8_t proto_crc8(const uint8_t *data, size_t len);

/**
 * Initialize a byte-at-a-time line framer that discards overlong lines until '\n'.
 */
void proto_framer_init(proto_line_framer_t *framer);

/**
 * Feed one received byte into the line framer.
 * Returns PROTO_FRAME_READY when a complete NUL-terminated line is available in
 * framer->buf, PROTO_FRAME_OVERFLOW once when an overlong line begins discarding,
 * or PROTO_FRAME_NONE otherwise.
 */
proto_framer_status_t proto_framer_feed(proto_line_framer_t *framer, uint8_t byte);

/**
 * Format "$CMD,MODE,<mode>*XX\n".
 * Returns length written (excluding NUL) on success, or -1 on error.
 */
int proto_format_cmd_mode(char *out, size_t out_cap, app_mode_t mode);

/**
 * Format "$TEL,AUDIT,<total>,<conn>,<uuids>,<rssi_avg>*XX\n".
 * Returns length written (excluding NUL) on success, or -1 on error.
 */
int proto_format_tel_audit(char *out, size_t out_cap, const proto_audit_t *audit);

/**
 * Format "$TEL,DEV,<idx>,<count>,<sel>,<rssi>,<conn>,<label>*XX\n".
 * Returns length written (excluding NUL) on success, or -1 on error.
 */
int proto_format_tel_dev(char *out, size_t out_cap, const proto_dev_t *dev);

/**
 * Format "$TEL,GATT,<verdict>,<handle_hex>,<sec_flags_hex>,<detail>*XX\n".
 * Returns length written (excluding NUL) on success, or -1 on error.
 */
int proto_format_tel_gatt(char *out, size_t out_cap, const proto_gatt_check_t *gatt);

/**
 * Format "$TEL,STAT,<state>,<uptime_s>*XX\n".
 * Returns length written (excluding NUL) on success, or -1 on error.
 */
int proto_format_tel_stat(char *out, size_t out_cap, const proto_stat_t *stat);

/**
 * Validate CRC-8 and parse a single framed line into out_msg.
 * Leading/trailing CR and LF characters are tolerated.
 * Returns true if the frame is well-formed and CRC matches.
 */
bool proto_parse_line(const char *line, proto_message_t *out_msg);

/**
 * Convert a 0..100 BLE security hygiene score into a letter grade ('A'..'F').
 */
char proto_score_to_grade(uint8_t score);

/**
 * Compute an ambient BLE exposure grade ('A'..'F') and 0..100 score from
 * anonymized passive audit counters (Mode 1).
 */
char proto_compute_audit_grade(const proto_audit_t *audit, uint8_t *out_score);

/**
 * Compute a GATT compliance grade ('A'..'F', or '-' when pending/error) and
 * 0..100 score from a Mode 2 GATT check verdict.
 */
char proto_compute_gatt_grade(const proto_gatt_check_t *gatt, uint8_t *out_score);

#ifdef __cplusplus
}
#endif

#endif /* PROTOCOL_H */
