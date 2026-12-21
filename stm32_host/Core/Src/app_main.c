#include "app_main.h"
#include "protocol.h"
#include "sd_logger.h"
#include "ssd1306_i2c3.h"
#include "uart_ringbuf.h"
#include "ui_dashboard.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* STM32F407G-DISC1 onboard button (PA0, active-HIGH with board pull-down) & LEDs */
#define BTN_PORT       GPIOA
#define BTN_PIN        GPIO_PIN_0

#define LED_PORT       GPIOD
#define LED_GREEN_PIN  GPIO_PIN_12  /* IDLE */
#define LED_ORANGE_PIN GPIO_PIN_13  /* PASSIVE_AUDIT */
#define LED_RED_PIN    GPIO_PIN_14  /* GATT_SECURITY_CHECK armed */
#define LED_BLUE_PIN   GPIO_PIN_15  /* UART/SD activity or low-battery blink */

#define BTN_DEBOUNCE_MS   50U
#define BTN_LONG_PRESS_MS 2000U
#define OLED_REFRESH_MS   250U
#define ADC_SAMPLE_MS     1000U
#define BLUE_PULSE_MS     80U

static UART_HandleTypeDef *s_huart = NULL;
static ADC_HandleTypeDef  *s_hadc = NULL;
static uint8_t             s_rx_byte = 0U;
static volatile uint32_t   s_uart_errors = 0U;
/*
 * Set from USART2 RX/Error ISR if HAL_UART_Receive_IT() returns HAL_BUSY
 * (e.g., while main-loop HAL_UART_Transmit() holds huart->Lock). Main loop
 * immediately re-arms RX IT so the link can never silently lock up.
 */
static volatile bool       s_uart_rx_rearm_needed = false;

static uart_ringbuf_t      s_ringbuf;
static dashboard_state_t   s_dash;
static proto_line_framer_t s_framer;

static uint32_t s_last_oled_ms = 0U;
static uint32_t s_last_adc_ms = 0U;
static uint32_t s_blue_start_ms = 0U;
static bool     s_blue_active = false;
static bool     s_oled_dirty = false;
static bool     s_low_batt_shutdown = false;
static uint8_t  s_low_batt_consec = 0U;

/* PA0 button debounce and 2 s long-press state machine */
static bool     s_btn_raw_prev = false;
static bool     s_btn_stable = false;
static bool     s_btn_long_fired = false;
static uint32_t s_btn_change_ms = 0U;
static uint32_t s_btn_press_ms = 0U;

static void pulse_blue_led(uint32_t now_ms)
{
    s_blue_start_ms = now_ms;
    s_blue_active = true;
}

static void ensure_uart_rx_armed(void)
{
    if (s_huart == NULL) {
        return;
    }
    if (s_uart_rx_rearm_needed || s_huart->RxState == HAL_UART_STATE_READY) {
        /* Clear before arming so a new ISR failure is never clobbered. */
        s_uart_rx_rearm_needed = false;
        if (HAL_UART_Receive_IT(s_huart, &s_rx_byte, 1U) != HAL_OK) {
            s_uart_rx_rearm_needed = true;
        }
    }
}

static void send_mode_command(app_mode_t mode)
{
    if (s_huart == NULL) {
        return;
    }

    char frame[32];
    int len = proto_format_cmd_mode(frame, sizeof(frame), mode);
    if (len > 0) {
        (void)HAL_UART_Transmit(s_huart, (uint8_t *)frame, (uint16_t)len, 50U);
        ensure_uart_rx_armed();
        pulse_blue_led(HAL_GetTick());
    }
}

static void set_mode(app_mode_t next_mode)
{
    if (s_low_batt_shutdown && next_mode != APP_MODE_IDLE) {
        return;
    }
    if (s_dash.low_batt_warn && next_mode == APP_MODE_GATT_SEC_CHECK) {
        return;
    }

    app_mode_t prev_mode = s_dash.mode;
    s_dash.mode = next_mode;

    if (next_mode == APP_MODE_GATT_SEC_CHECK) {
        /* Clear previous Mode 2 result so OLED shows live "Connecting" state. */
        memset(&s_dash.last_gatt, 0, sizeof(s_dash.last_gatt));
        s_dash.has_gatt_result = false;
        s_dash.gatt_grade = '-';
        s_dash.gatt_score = 0U;
    } else if (prev_mode == APP_MODE_GATT_SEC_CHECK || prev_mode == APP_MODE_IDLE) {
        s_dash.view_page = 0U;
    }

    s_oled_dirty = true;
    send_mode_command(next_mode);
}

static void update_leds(uint32_t now_ms)
{
    HAL_GPIO_WritePin(LED_PORT, LED_GREEN_PIN,
                      (s_dash.mode == APP_MODE_IDLE) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(LED_PORT, LED_ORANGE_PIN,
                      (s_dash.mode == APP_MODE_PASSIVE_AUDIT) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(LED_PORT, LED_RED_PIN,
                      (s_dash.mode == APP_MODE_GATT_SEC_CHECK) ? GPIO_PIN_SET : GPIO_PIN_RESET);

    bool blue_on = false;
    if (s_dash.low_batt_warn || s_low_batt_shutdown) {
        /* 4 Hz fault blink on low battery */
        blue_on = (((now_ms / 125U) & 1U) != 0U);
    } else if (s_blue_active) {
        if ((uint32_t)(now_ms - s_blue_start_ms) < BLUE_PULSE_MS) {
            blue_on = true;
        } else {
            s_blue_active = false;
        }
    }
    HAL_GPIO_WritePin(LED_PORT, LED_BLUE_PIN, blue_on ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

/*
 * PA0 interaction contract:
 * - Short press (< 2 s, fired on release):
 *     Mode 2 / IDLE -> return to Mode 1 Page 0 (NEARBY)
 *     Mode 1        -> toggle Page 0 (NEARBY) <-> Page 1 (SUMMARY)
 * - Long press (>= 2 s, fired while held):
 *     Mode 2        -> disarm back to Mode 1 Page 0
 *     Mode 1 / IDLE -> arm Mode 2 (GATT security check), unless low-batt blocked
 */
static void poll_button(uint32_t now_ms)
{
    bool raw = (HAL_GPIO_ReadPin(BTN_PORT, BTN_PIN) == GPIO_PIN_SET);
    if (raw != s_btn_raw_prev) {
        s_btn_raw_prev = raw;
        s_btn_change_ms = now_ms;
    }

    if ((now_ms - s_btn_change_ms) < BTN_DEBOUNCE_MS) {
        return;
    }

    if (raw != s_btn_stable) {
        s_btn_stable = raw;
        if (s_btn_stable) {
            s_btn_press_ms = now_ms;
            s_btn_long_fired = false;
        } else if (!s_btn_long_fired) {
            if (s_dash.mode == APP_MODE_PASSIVE_AUDIT) {
                s_dash.view_page = (s_dash.view_page == 0U) ? 1U : 0U;
                s_oled_dirty = true;
            } else {
                set_mode(APP_MODE_PASSIVE_AUDIT);
            }
        }
    }

    if (s_btn_stable && !s_btn_long_fired && (now_ms - s_btn_press_ms) >= BTN_LONG_PRESS_MS) {
        s_btn_long_fired = true;
        if (s_dash.mode == APP_MODE_GATT_SEC_CHECK) {
            set_mode(APP_MODE_PASSIVE_AUDIT);
        } else {
            set_mode(APP_MODE_GATT_SEC_CHECK);
        }
    }
}

/*
 * 18650 cell guard on PA1 (10k/10k divider => V_bat = 2 * V_ref * raw / 4095):
 * - <= 1.50 V: USB bench (PA1 jumpered to GND) -> guard disabled.
 * - <  3.40 V: warn & disarm Mode 2 (clears at >= 3.45 V hysteresis).
 * - <  3.20 V for 3 consecutive samples: latch shutdown -> IDLE & close SD.
 */
static void sample_battery_adc(uint32_t now_ms)
{
    if (s_hadc == NULL || (now_ms - s_last_adc_ms) < ADC_SAMPLE_MS) {
        return;
    }
    s_last_adc_ms = now_ms;

    if (HAL_ADC_Start(s_hadc) == HAL_OK) {
        if (HAL_ADC_PollForConversion(s_hadc, 10U) == HAL_OK) {
            uint32_t raw = HAL_ADC_GetValue(s_hadc);
            uint32_t mv = (raw * 2U * APP_ADC_VREF_MV + 2047U) / 4095U;
            bool prev_warn = s_dash.low_batt_warn;

            s_dash.vbat_mv = (uint16_t)mv;

            /* Once shutdown latches, stay in fault state even if open-circuit voltage rebounds. */
            if (s_low_batt_shutdown) {
                s_dash.low_batt_warn = true;
            } else if (mv > APP_VBAT_PRESENT_MV) {
                if (mv < APP_VBAT_SHUTDOWN_MV) {
                    s_dash.low_batt_warn = true;
                    if (s_low_batt_consec < APP_VBAT_LOW_CONSEC) {
                        s_low_batt_consec++;
                    }
                    if (s_low_batt_consec >= APP_VBAT_LOW_CONSEC) {
                        s_low_batt_shutdown = true;
                        set_mode(APP_MODE_IDLE);
                        sd_logger_close();
                    } else if (s_dash.mode == APP_MODE_GATT_SEC_CHECK) {
                        set_mode(APP_MODE_PASSIVE_AUDIT);
                    }
                } else {
                    if (mv >= (APP_VBAT_SHUTDOWN_MV + APP_VBAT_HYST_MV)) {
                        s_low_batt_consec = 0U;
                    }
                    if (mv < APP_VBAT_WARN_MV) {
                        s_dash.low_batt_warn = true;
                        if (s_dash.mode == APP_MODE_GATT_SEC_CHECK) {
                            set_mode(APP_MODE_PASSIVE_AUDIT);
                        }
                    } else if (mv >= (APP_VBAT_WARN_MV + APP_VBAT_HYST_MV)) {
                        s_dash.low_batt_warn = false;
                    }
                }
            } else {
                s_low_batt_consec = 0U;
                s_dash.low_batt_warn = false;
            }

            if (s_dash.low_batt_warn != prev_warn) {
                s_oled_dirty = true;
            }
        }
        (void)HAL_ADC_Stop(s_hadc);
    }
}

static void handle_nearby_dev_frame(const proto_dev_t *dev)
{
    uint8_t count = (dev->count <= PROTO_MAX_NEARBY_DEVS) ? dev->count : PROTO_MAX_NEARBY_DEVS;
    s_dash.nearby_count = count;

    if (count == 0U) {
        memset(s_dash.nearby, 0, sizeof(s_dash.nearby));
        s_dash.selected_idx = 0U;
        return;
    }

    /* Clear any stale slots beyond the current active count when the list shrinks. */
    for (uint8_t i = count; i < PROTO_MAX_NEARBY_DEVS; ++i) {
        memset(&s_dash.nearby[i], 0, sizeof(s_dash.nearby[i]));
    }

    if (dev->idx < count) {
        s_dash.nearby[dev->idx] = *dev;
        if (dev->selected) {
            s_dash.selected_idx = dev->idx;
        }
    }

    /* Keep cursor strictly within [0, count - 1] even if a selected frame was dropped. */
    if (s_dash.selected_idx >= count) {
        s_dash.selected_idx = 0U;
    }
}

static void handle_parsed_frame(const proto_message_t *msg, uint32_t now_ms)
{
    pulse_blue_led(now_ms);

    switch (msg->type) {
    case PROTO_MSG_TEL_AUDIT:
        s_dash.last_audit = msg->data.audit;
        s_dash.audit_grade = proto_compute_audit_grade(&msg->data.audit, &s_dash.audit_score);
        (void)sd_logger_log_audit(now_ms, &msg->data.audit, s_dash.vbat_mv);
        (void)sd_logger_log_grade(now_ms, "AUDIT", s_dash.audit_grade, s_dash.audit_score, s_dash.vbat_mv);
        break;

    case PROTO_MSG_TEL_DEV:
        handle_nearby_dev_frame(&msg->data.dev);
        break;

    case PROTO_MSG_TEL_GATT:
        s_dash.last_gatt = msg->data.gatt;
        s_dash.has_gatt_result = true;
        s_dash.gatt_grade = proto_compute_gatt_grade(&msg->data.gatt, &s_dash.gatt_score);
        if (s_dash.mode == APP_MODE_GATT_SEC_CHECK) {
            s_oled_dirty = true;
        }
        (void)sd_logger_log_gatt(now_ms, &msg->data.gatt, s_dash.vbat_mv);
        if (s_dash.gatt_grade != '-') {
            (void)sd_logger_log_grade(now_ms, "GATT", s_dash.gatt_grade, s_dash.gatt_score, s_dash.vbat_mv);
        }
        break;

    case PROTO_MSG_TEL_STAT:
        s_dash.esp_uptime_s = msg->data.stat.uptime_s;
        break;

    default:
        break;
    }
}

static void drain_uart_ringbuf(uint32_t now_ms)
{
    uint8_t ch = 0U;
    while (ringbuf_pop(&s_ringbuf, &ch)) {
        proto_framer_status_t st = proto_framer_feed(&s_framer, ch);
        if (st == PROTO_FRAME_READY) {
            proto_message_t msg;
            if (proto_parse_line(s_framer.buf, &msg)) {
                handle_parsed_frame(&msg, now_ms);
            } else {
                s_dash.crc_errors++;
            }
        } else if (st == PROTO_FRAME_OVERFLOW) {
            s_dash.crc_errors++;
        }
    }
}

void app_init(UART_HandleTypeDef *huart, I2C_HandleTypeDef *hi2c, ADC_HandleTypeDef *hadc)
{
    uint32_t now_ms = HAL_GetTick();

    s_huart = huart;
    s_hadc = hadc;

    memset(&s_dash, 0, sizeof(s_dash));
    s_dash.audit_grade = '-';
    s_dash.gatt_grade = '-';
    ringbuf_init(&s_ringbuf);
    proto_framer_init(&s_framer);
    s_uart_errors = 0U;
    s_uart_rx_rearm_needed = false;
    s_blue_active = false;
    s_oled_dirty = false;
    s_low_batt_shutdown = false;
    s_low_batt_consec = 0U;

    /* Sync initial button state so holding PA0 during reset cannot fire an action. */
    s_btn_raw_prev = (HAL_GPIO_ReadPin(BTN_PORT, BTN_PIN) == GPIO_PIN_SET);
    s_btn_stable = s_btn_raw_prev;
    s_btn_long_fired = s_btn_stable;
    s_btn_change_ms = now_ms;
    s_btn_press_ms = now_ms;

    (void)ssd1306_init(hi2c);
    s_dash.sd_ready = sd_logger_init();

    /* Always boot safely into passive BLE exposure audit mode (Mode 1). */
    s_dash.mode = APP_MODE_PASSIVE_AUDIT;
    send_mode_command(s_dash.mode);

    if (s_huart != NULL) {
        s_uart_rx_rearm_needed = true;
        ensure_uart_rx_armed();
    }

    /* Take an immediate battery sample instead of displaying 0.00V for the first second. */
    s_last_adc_ms = now_ms - ADC_SAMPLE_MS;
    sample_battery_adc(now_ms);

    s_last_oled_ms = now_ms;
    s_oled_dirty = false;
    update_leds(now_ms);
    ui_dashboard_render(&s_dash);
}

void app_uart_rx_byte_isr(uint8_t byte)
{
    (void)ringbuf_push_isr(&s_ringbuf, byte);
    if (s_huart != NULL) {
        if (HAL_UART_Receive_IT(s_huart, &s_rx_byte, 1U) != HAL_OK) {
            s_uart_rx_rearm_needed = true;
        }
    }
}

void app_uart_rx_cplt_isr(UART_HandleTypeDef *huart)
{
    if (huart == NULL || huart != s_huart) {
        return;
    }
    app_uart_rx_byte_isr(s_rx_byte);
}

void app_uart_error_isr(UART_HandleTypeDef *huart)
{
    if (huart == NULL || huart != s_huart) {
        return;
    }

    /* Clear ORE/FE/NE/PE flags and re-arm single-byte IT receive to prevent lockup. */
    __HAL_UART_CLEAR_OREFLAG(huart);
    __HAL_UART_CLEAR_FEFLAG(huart);
    __HAL_UART_CLEAR_NEFLAG(huart);
    __HAL_UART_CLEAR_PEFLAG(huart);
    s_uart_errors = s_uart_errors + 1U;
    if (HAL_UART_Receive_IT(s_huart, &s_rx_byte, 1U) != HAL_OK) {
        s_uart_rx_rearm_needed = true;
    }
}

void app_loop(void)
{
    uint32_t now_ms = HAL_GetTick();

    ensure_uart_rx_armed();
    poll_button(now_ms);
    drain_uart_ringbuf(now_ms);
    sample_battery_adc(now_ms);
    update_leds(now_ms);

    if (s_oled_dirty || (now_ms - s_last_oled_ms) >= OLED_REFRESH_MS) {
        s_last_oled_ms = now_ms;
        s_oled_dirty = false;

        sd_logger_stats_t sd_st;
        sd_logger_get_stats(&sd_st);
        s_dash.sd_ready = sd_st.mounted;
        s_dash.sd_max_stall_ms = sd_st.max_stall_ms;
        s_dash.uart_dropped = ringbuf_dropped_count(&s_ringbuf);
        s_dash.uart_errors = s_uart_errors;

        ui_dashboard_render(&s_dash);
    }
}
