#ifndef SD_LOGGER_H
#define SD_LOGGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     mounted;
    uint32_t rows_written;
    uint32_t write_errors;
    uint32_t last_stall_ms;
    uint32_t max_stall_ms;
} sd_logger_stats_t;

bool sd_logger_init(void);
bool sd_logger_log_audit(uint32_t uptime_ms, const proto_audit_t *audit, uint16_t vbat_mv);
bool sd_logger_log_gatt(uint32_t uptime_ms, const proto_gatt_check_t *gatt, uint16_t vbat_mv);
bool sd_logger_log_grade(uint32_t uptime_ms, const char *scope, char grade, uint8_t score, uint16_t vbat_mv);
bool sd_logger_flush(void);
void sd_logger_close(void);
void sd_logger_get_stats(sd_logger_stats_t *out_stats);

/* Pure CSV row formatters (also unit-tested on host without FatFs). */
const char *sd_logger_csv_header(void);
int sd_logger_format_audit_csv(char *out, size_t out_cap, uint32_t uptime_ms,
                               const proto_audit_t *audit, uint16_t vbat_mv,
                               uint32_t last_stall_ms, uint32_t max_stall_ms);
int sd_logger_format_gatt_csv(char *out, size_t out_cap, uint32_t uptime_ms,
                              const proto_gatt_check_t *gatt, uint16_t vbat_mv,
                              uint32_t last_stall_ms, uint32_t max_stall_ms);
int sd_logger_format_grade_csv(char *out, size_t out_cap, uint32_t uptime_ms,
                               const char *scope, char grade, uint8_t score,
                               uint16_t vbat_mv, uint32_t last_stall_ms,
                               uint32_t max_stall_ms);

#ifdef __cplusplus
}
#endif

#endif /* SD_LOGGER_H */
