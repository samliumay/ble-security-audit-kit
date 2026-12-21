#include "sd_logger.h"

#include <stdio.h>
#include <string.h>

#ifdef USE_FATFS
#include "ff.h"
#include "stm32f4xx_hal.h"

static FATFS s_fs;
static FIL   s_file;
static bool  s_file_open = false;
static uint32_t s_last_sync_ms = 0U;
#endif

static sd_logger_stats_t s_stats;

const char *sd_logger_csv_header(void)
{
    return "uptime_ms,event_type,field1,field2,field3,field4,vbat_mv,sd_stall_ms,sd_max_stall_ms\r\n";
}

int sd_logger_format_audit_csv(char *out, size_t out_cap, uint32_t uptime_ms,
                               const proto_audit_t *audit, uint16_t vbat_mv,
                               uint32_t last_stall_ms, uint32_t max_stall_ms)
{
    if (out == NULL || out_cap == 0U || audit == NULL) {
        return -1;
    }
    int n = snprintf(
        out,
        out_cap,
        "%lu,AUDIT,%u,%u,%u,%d,%u,%lu,%lu\r\n",
        (unsigned long)uptime_ms,
        (unsigned int)audit->total_devices,
        (unsigned int)audit->connectable_devices,
        (unsigned int)audit->service_uuids,
        (int)audit->rssi_avg_dbm,
        (unsigned int)vbat_mv,
        (unsigned long)last_stall_ms,
        (unsigned long)max_stall_ms
    );
    if (n <= 0 || (size_t)n >= out_cap) {
        return -1;
    }
    return n;
}

int sd_logger_format_gatt_csv(char *out, size_t out_cap, uint32_t uptime_ms,
                              const proto_gatt_check_t *gatt, uint16_t vbat_mv,
                              uint32_t last_stall_ms, uint32_t max_stall_ms)
{
    if (out == NULL || out_cap == 0U || gatt == NULL) {
        return -1;
    }
    int n = snprintf(
        out,
        out_cap,
        "%lu,GATT_CHK,%s,0x%04X,0x%02X,%s,%u,%lu,%lu\r\n",
        (unsigned long)uptime_ms,
        gatt->verdict,
        (unsigned int)gatt->handle,
        (unsigned int)gatt->sec_flags,
        gatt->detail,
        (unsigned int)vbat_mv,
        (unsigned long)last_stall_ms,
        (unsigned long)max_stall_ms
    );
    if (n <= 0 || (size_t)n >= out_cap) {
        return -1;
    }
    return n;
}

int sd_logger_format_grade_csv(char *out, size_t out_cap, uint32_t uptime_ms,
                               const char *scope, char grade, uint8_t score,
                               uint16_t vbat_mv, uint32_t last_stall_ms,
                               uint32_t max_stall_ms)
{
    if (out == NULL || out_cap == 0U || scope == NULL || scope[0] == '\0') {
        return -1;
    }
    int n = snprintf(
        out,
        out_cap,
        "%lu,GRADE,%s,%c,%u,0,%u,%lu,%lu\r\n",
        (unsigned long)uptime_ms,
        scope,
        grade,
        (unsigned int)score,
        (unsigned int)vbat_mv,
        (unsigned long)last_stall_ms,
        (unsigned long)max_stall_ms
    );
    if (n <= 0 || (size_t)n >= out_cap) {
        return -1;
    }
    return n;
}

#ifdef USE_FATFS
static void record_stall(uint32_t elapsed_ms)
{
    s_stats.last_stall_ms = elapsed_ms;
    if (elapsed_ms > s_stats.max_stall_ms) {
        s_stats.max_stall_ms = elapsed_ms;
    }
}

static bool write_raw_line(const char *line, bool count_row)
{
    if (!s_stats.mounted || !s_file_open || line == NULL) {
        return false;
    }

    UINT written = 0U;
    size_t len = strlen(line);
    uint32_t t0 = HAL_GetTick();
    FRESULT fr = f_write(&s_file, line, (UINT)len, &written);
    record_stall(HAL_GetTick() - t0);

    if (fr != FR_OK || written != (UINT)len) {
        s_stats.write_errors++;
        return false;
    }

    if (count_row) {
        s_stats.rows_written++;
    }

    /* Periodic sync every 10 s to balance data durability and SD busy stalls. */
    if ((HAL_GetTick() - s_last_sync_ms) >= 10000U) {
        return sd_logger_flush();
    }

    return true;
}

static bool write_csv_line(const char *line)
{
    return write_raw_line(line, true);
}
#endif

bool sd_logger_init(void)
{
    memset(&s_stats, 0, sizeof(s_stats));

#ifdef USE_FATFS
    s_file_open = false;
    if (f_mount(&s_fs, "0:", 1) != FR_OK) {
        s_stats.mounted = false;
        return false;
    }

    FRESULT fr = f_open(&s_file, "0:/ble_audit.csv", FA_OPEN_ALWAYS | FA_WRITE);
    if (fr != FR_OK) {
        (void)f_mount(NULL, "0:", 0);
        s_stats.mounted = false;
        return false;
    }

    s_stats.mounted = true;
    s_file_open = true;
    s_last_sync_ms = HAL_GetTick();

    if (f_size(&s_file) == 0U) {
        if (!write_raw_line(sd_logger_csv_header(), false) || !sd_logger_flush()) {
            sd_logger_close();
            return false;
        }
    } else if (f_lseek(&s_file, f_size(&s_file)) != FR_OK) {
        sd_logger_close();
        return false;
    }

    return true;
#else
    /* Compiled without FatFs enabled (Stages 1 to 3 display-only bring-up). */
    s_stats.mounted = false;
    return false;
#endif
}

bool sd_logger_log_audit(uint32_t uptime_ms, const proto_audit_t *audit, uint16_t vbat_mv)
{
    if (audit == NULL) {
        return false;
    }

#ifdef USE_FATFS
    char line[160];
    if (sd_logger_format_audit_csv(line, sizeof(line), uptime_ms, audit, vbat_mv,
                                   s_stats.last_stall_ms, s_stats.max_stall_ms) < 0) {
        return false;
    }
    return write_csv_line(line);
#else
    (void)uptime_ms;
    (void)vbat_mv;
    return false;
#endif
}

bool sd_logger_log_gatt(uint32_t uptime_ms, const proto_gatt_check_t *gatt, uint16_t vbat_mv)
{
    if (gatt == NULL) {
        return false;
    }

#ifdef USE_FATFS
    char line[192];
    if (sd_logger_format_gatt_csv(line, sizeof(line), uptime_ms, gatt, vbat_mv,
                                  s_stats.last_stall_ms, s_stats.max_stall_ms) < 0) {
        return false;
    }
    return write_csv_line(line);
#else
    (void)uptime_ms;
    (void)vbat_mv;
    return false;
#endif
}

bool sd_logger_log_grade(uint32_t uptime_ms, const char *scope, char grade, uint8_t score, uint16_t vbat_mv)
{
    if (scope == NULL) {
        return false;
    }

#ifdef USE_FATFS
    char line[160];
    if (sd_logger_format_grade_csv(line, sizeof(line), uptime_ms, scope, grade, score, vbat_mv,
                                   s_stats.last_stall_ms, s_stats.max_stall_ms) < 0) {
        return false;
    }
    return write_csv_line(line);
#else
    (void)uptime_ms;
    (void)grade;
    (void)score;
    (void)vbat_mv;
    return false;
#endif
}

bool sd_logger_flush(void)
{
#ifdef USE_FATFS
    if (!s_stats.mounted || !s_file_open) {
        return false;
    }
    uint32_t t0 = HAL_GetTick();
    FRESULT fr = f_sync(&s_file);
    record_stall(HAL_GetTick() - t0);
    if (fr != FR_OK) {
        s_stats.write_errors++;
        return false;
    }
    s_last_sync_ms = HAL_GetTick();
    return true;
#else
    return false;
#endif
}

void sd_logger_close(void)
{
#ifdef USE_FATFS
    if (s_file_open) {
        (void)sd_logger_flush();
        (void)f_close(&s_file);
        s_file_open = false;
    }
    if (s_stats.mounted) {
        (void)f_mount(NULL, "0:", 0);
        s_stats.mounted = false;
    }
#endif
}

void sd_logger_get_stats(sd_logger_stats_t *out_stats)
{
    if (out_stats == NULL) {
        return;
    }
    *out_stats = s_stats;
}
