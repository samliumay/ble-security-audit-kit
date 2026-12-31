/*
 * Host-side integration & state-machine tests for app_main.c, ui_dashboard.c,
 * and ssd1306_i2c3.c using a lightweight HAL mock (tests/mocks/stm32f4xx_hal.h).
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "stm32f4xx_hal.h"
#include "app_main.h"
#include "protocol.h"
#include "ssd1306_i2c3.h"
#include "ui_dashboard.h"

GPIO_TypeDef mock_gpioa;
GPIO_TypeDef mock_gpiod;

static uint32_t          m_tick_ms = 0U;
static GPIO_PinState     m_btn_state = GPIO_PIN_RESET;
static uint16_t          m_led_mask = 0U;
static uint32_t          m_adc_raw = 0U;
static char              m_uart_tx_last[64];
static uint32_t          m_uart_tx_count = 0U;
static uint8_t          *m_uart_rx_buf = NULL;
static bool              m_uart_rx_force_busy = false;
static uint32_t          m_uart_rx_arm_count = 0U;
static int               m_i2c_fail_after = -1;
static int               m_i2c_tx_calls = 0;
static uint32_t          m_oled_flushes = 0U;

uint32_t HAL_GetTick(void)
{
    return m_tick_ms;
}

GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin)
{
    if (port == GPIOA && pin == GPIO_PIN_0) {
        return m_btn_state;
    }
    return GPIO_PIN_RESET;
}

void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state)
{
    if (port == GPIOD) {
        if (state == GPIO_PIN_SET) {
            m_led_mask |= pin;
        } else {
            m_led_mask &= (uint16_t)(~pin);
        }
    }
}

HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *huart, uint8_t *data, uint16_t size, uint32_t timeout)
{
    (void)huart;
    (void)timeout;
    size_t copy = (size < sizeof(m_uart_tx_last) - 1U) ? size : (sizeof(m_uart_tx_last) - 1U);
    memcpy(m_uart_tx_last, data, copy);
    m_uart_tx_last[copy] = '\0';
    m_uart_tx_count++;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *huart, uint8_t *data, uint16_t size)
{
    (void)size;
    if (m_uart_rx_force_busy) {
        huart->RxState = HAL_UART_STATE_READY;
        return HAL_BUSY;
    }
    m_uart_rx_buf = data;
    huart->RxState = HAL_UART_STATE_BUSY_RX;
    m_uart_rx_arm_count++;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I2C_Master_Transmit(I2C_HandleTypeDef *hi2c, uint16_t dev_addr, uint8_t *data, uint16_t size, uint32_t timeout)
{
    (void)hi2c;
    (void)dev_addr;
    (void)timeout;
    if (m_i2c_fail_after >= 0 && m_i2c_tx_calls >= m_i2c_fail_after) {
        return HAL_ERROR;
    }
    m_i2c_tx_calls++;
    if (size == (1U + SSD1306_WIDTH) && data[0] == 0x40U) {
        /* 8 page writes = 1 full OLED flush */
        m_oled_flushes++;
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef *hadc)
{
    (void)hadc;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef *hadc, uint32_t timeout)
{
    (void)hadc;
    (void)timeout;
    return HAL_OK;
}

uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef *hadc)
{
    (void)hadc;
    return m_adc_raw;
}

HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef *hadc)
{
    (void)hadc;
    return HAL_OK;
}

static void reset_mocks(void)
{
    m_tick_ms = 100U;
    m_btn_state = GPIO_PIN_RESET;
    m_led_mask = 0U;
    m_adc_raw = 0U; /* PA1 grounded = USB bench */
    m_uart_tx_last[0] = '\0';
    m_uart_tx_count = 0U;
    m_uart_rx_buf = NULL;
    m_uart_rx_force_busy = false;
    m_uart_rx_arm_count = 0U;
    m_i2c_fail_after = -1;
    m_i2c_tx_calls = 0;
    m_oled_flushes = 0U;
}

static void feed_uart_frame(UART_HandleTypeDef *huart, const char *frame)
{
    for (size_t i = 0U; frame[i] != '\0'; ++i) {
        assert(m_uart_rx_buf != NULL);
        *m_uart_rx_buf = (uint8_t)frame[i];
        huart->RxState = HAL_UART_STATE_READY;
        app_uart_rx_cplt_isr(huart);
    }
}

static uint32_t mv_to_adc_raw(uint32_t mv)
{
    /* Inverse of mv = (raw * 2 * APP_ADC_VREF_MV + 2047) / 4095 */
    return (mv * 4095U) / (2U * APP_ADC_VREF_MV);
}

static void test_ssd1306_init_flush_failure_and_bounds(void)
{
    I2C_HandleTypeDef hi2c = {0};

    /* Fail during initial ssd1306_flush() (after the 23 init command bytes):
     * ssd1306_init() must return false AND leave ssd1306_is_ready() == false! */
    reset_mocks();
    m_i2c_fail_after = 25;
    assert(!ssd1306_init(&hi2c));
    assert(!ssd1306_is_ready());

    /* Normal init succeeds and handles out-of-range chars/coords safely */
    reset_mocks();
    assert(ssd1306_init(&hi2c));
    assert(ssd1306_is_ready());
    ssd1306_set_pixel(200U, 200U, true);
    ssd1306_draw_char(123U, 0U, 'A');
    ssd1306_draw_char(0U, 8U, 'A');
    ssd1306_draw_char(0U, 0U, (char)0xFF);
    ssd1306_draw_char(0U, 0U, '\x01');
    ssd1306_draw_str(0U, 0U, "123456789012345678901234567890"); /* > 21 chars clipped */
    assert(ssd1306_flush());
}

static void test_button_debounce_and_mode_transitions(void)
{
    UART_HandleTypeDef huart = { .RxState = HAL_UART_STATE_READY, .cleared_flags = 0U };
    I2C_HandleTypeDef hi2c = {0};
    ADC_HandleTypeDef hadc = {0};

    reset_mocks();
    app_init(&huart, &hi2c, &hadc);
    /* Boots into Mode 1 (PASSIVE_AUDIT -> orange LED PD13) */
    assert((m_led_mask & GPIO_PIN_13) != 0U);
    assert(strncmp(m_uart_tx_last, "$CMD,MODE,1*", 12U) == 0);

    /* Short glitch (< 50 ms) ignored */
    uint32_t flushes_before = m_oled_flushes;
    m_btn_state = GPIO_PIN_SET;
    m_tick_ms += 10U; app_loop();
    m_btn_state = GPIO_PIN_RESET;
    m_tick_ms += 20U; app_loop();
    assert(m_oled_flushes == flushes_before);

    /* Valid short press toggles Page 0 -> Page 1 and triggers immediate OLED refresh */
    m_btn_state = GPIO_PIN_SET;
    m_tick_ms += 10U; app_loop();
    m_tick_ms += 55U; app_loop();
    m_btn_state = GPIO_PIN_RESET;
    m_tick_ms += 10U; app_loop();
    m_tick_ms += 55U; app_loop();
    assert(m_oled_flushes > flushes_before);
    assert((m_led_mask & GPIO_PIN_13) != 0U);

    /* 2 s long press arms Mode 2 (red LED PD14) and emits $CMD,MODE,2 */
    m_btn_state = GPIO_PIN_SET;
    m_tick_ms += 10U; app_loop();
    m_tick_ms += 60U; app_loop(); /* stable press recorded here */
    m_tick_ms += 1990U; app_loop();
    assert((m_led_mask & GPIO_PIN_13) != 0U); /* not yet 2000 ms */
    m_tick_ms += 15U; app_loop();
    assert((m_led_mask & GPIO_PIN_14) != 0U); /* Mode 2 armed! */
    assert(strncmp(m_uart_tx_last, "$CMD,MODE,2*", 12U) == 0);

    /* Releasing after long press must NOT trigger a short-press back-to-Mode-1 */
    m_btn_state = GPIO_PIN_RESET;
    m_tick_ms += 10U; app_loop();
    m_tick_ms += 60U; app_loop();
    assert((m_led_mask & GPIO_PIN_14) != 0U);

    /* Short press in Mode 2 disarms back to Mode 1 */
    m_btn_state = GPIO_PIN_SET;
    m_tick_ms += 10U; app_loop();
    m_tick_ms += 60U; app_loop();
    m_btn_state = GPIO_PIN_RESET;
    m_tick_ms += 10U; app_loop();
    m_tick_ms += 60U; app_loop();
    assert((m_led_mask & GPIO_PIN_13) != 0U);
    assert(strncmp(m_uart_tx_last, "$CMD,MODE,1*", 12U) == 0);
}

static void test_tel_dev_shrink_and_uart_recovery(void)
{
    UART_HandleTypeDef huart = { .RxState = HAL_UART_STATE_READY, .cleared_flags = 0U };
    I2C_HandleTypeDef hi2c = {0};
    ADC_HandleTypeDef hadc = {0};

    reset_mocks();
    app_init(&huart, &hi2c, &hadc);

    /* Populate 3 nearby devices with idx=2 selected */
    char frame[PROTO_MAX_LINE_LEN];
    proto_dev_t d0 = { .idx = 0U, .count = 3U, .selected = false, .rssi_dbm = -55, .connectable = true,  .label = "DevZero" };
    proto_dev_t d1 = { .idx = 1U, .count = 3U, .selected = false, .rssi_dbm = -62, .connectable = false, .label = "Beacon1" };
    proto_dev_t d2 = { .idx = 2U, .count = 3U, .selected = true,  .rssi_dbm = -70, .connectable = true,  .label = "DevTwo" };

    assert(proto_format_tel_dev(frame, sizeof(frame), &d0) > 0);
    feed_uart_frame(&huart, frame);
    assert(proto_format_tel_dev(frame, sizeof(frame), &d1) > 0);
    feed_uart_frame(&huart, frame);
    assert(proto_format_tel_dev(frame, sizeof(frame), &d2) > 0);
    feed_uart_frame(&huart, frame);
    m_tick_ms += 260U;
    app_loop();

    /* Now list shrinks to count=1 without selected=true yet -> selected_idx clamps to 0, stale slots cleared */
    proto_dev_t d_shrink = { .idx = 0U, .count = 1U, .selected = false, .rssi_dbm = -50, .connectable = true, .label = "SoloDev" };
    assert(proto_format_tel_dev(frame, sizeof(frame), &d_shrink) > 0);
    feed_uart_frame(&huart, frame);
    m_tick_ms += 260U;
    app_loop();

    /* List shrinks to count=0 sentinel */
    proto_dev_t d_empty = { .idx = 0U, .count = 0U, .selected = false, .rssi_dbm = 0, .connectable = false, .label = "-" };
    assert(proto_format_tel_dev(frame, sizeof(frame), &d_empty) > 0);
    feed_uart_frame(&huart, frame);
    m_tick_ms += 260U;
    app_loop();

    /* Simulate HAL_BUSY during RX ISR (lock contention with HAL_UART_Transmit) */
    m_uart_rx_force_busy = true;
    uint32_t arm_before = m_uart_rx_arm_count;
    *m_uart_rx_buf = (uint8_t)'\n';
    app_uart_rx_cplt_isr(&huart);
    assert(huart.RxState == HAL_UART_STATE_READY);

    /* Next app_loop() must automatically re-arm RX IT once HAL_BUSY clears */
    m_uart_rx_force_busy = false;
    m_tick_ms += 10U;
    app_loop();
    assert(huart.RxState == HAL_UART_STATE_BUSY_RX);
    assert(m_uart_rx_arm_count == arm_before + 1U);

    /* Error ISR clears all four flags and re-arms RX IT */
    huart.cleared_flags = 0U;
    app_uart_error_isr(&huart);
    assert(huart.cleared_flags == 0x0FU);
    assert(huart.RxState == HAL_UART_STATE_BUSY_RX);

    /* NULL huart guard */
    app_uart_rx_cplt_isr(NULL);
    app_uart_error_isr(NULL);
}

static void test_battery_hysteresis_and_sudden_dip_disarm(void)
{
    UART_HandleTypeDef huart = { .RxState = HAL_UART_STATE_READY, .cleared_flags = 0U };
    I2C_HandleTypeDef hi2c = {0};
    ADC_HandleTypeDef hadc = {0};

    reset_mocks();
    m_adc_raw = mv_to_adc_raw(3900U); /* Healthy 18650 cell */
    app_init(&huart, &hi2c, &hadc);
    assert((m_led_mask & GPIO_PIN_13) != 0U);

    /* Arm Mode 2 via 2 s long press */
    m_btn_state = GPIO_PIN_SET;
    m_tick_ms += 10U; app_loop();
    m_tick_ms += 60U; app_loop();
    m_tick_ms += 2010U; app_loop();
    m_btn_state = GPIO_PIN_RESET;
    m_tick_ms += 10U; app_loop();
    m_tick_ms += 60U; app_loop();
    assert((m_led_mask & GPIO_PIN_14) != 0U);

    /* Sudden dip directly below shutdown threshold (3150 mV, sample 1/3):
     * MUST immediately disarm Mode 2 back to Mode 1 (not stay armed!) */
    m_adc_raw = mv_to_adc_raw(3150U);
    m_tick_ms += 1050U; app_loop();
    assert((m_led_mask & GPIO_PIN_13) != 0U);
    assert((m_led_mask & GPIO_PIN_14) == 0U);

    /* 2nd and 3rd consecutive samples < 3200 mV latch shutdown -> Mode 0 (IDLE, green LED PD12) */
    m_tick_ms += 1050U; app_loop();
    assert((m_led_mask & GPIO_PIN_13) != 0U);
    m_tick_ms += 1050U; app_loop();
    assert((m_led_mask & GPIO_PIN_12) != 0U);
    assert(strncmp(m_uart_tx_last, "$CMD,MODE,0*", 12U) == 0);

    /* Open-circuit cell voltage rebounds to 3800 mV, but shutdown remains latched */
    m_adc_raw = mv_to_adc_raw(3800U);
    m_tick_ms += 1050U; app_loop();
    m_btn_state = GPIO_PIN_SET;
    m_tick_ms += 10U; app_loop();
    m_tick_ms += 60U; app_loop();
    m_btn_state = GPIO_PIN_RESET;
    m_tick_ms += 10U; app_loop();
    m_tick_ms += 60U; app_loop();
    assert((m_led_mask & GPIO_PIN_12) != 0U);
}

static void test_ui_dashboard_all_views_and_verdicts(void)
{
    I2C_HandleTypeDef hi2c = {0};
    reset_mocks();
    assert(ssd1306_init(&hi2c));

    dashboard_state_t st;
    memset(&st, 0, sizeof(st));
    st.mode = APP_MODE_PASSIVE_AUDIT;
    st.vbat_mv = 3850U;
    st.audit_grade = 'B';
    st.audit_score = 76U;
    st.last_audit.total_devices = 12U;
    st.last_audit.connectable_devices = 4U;
    st.last_audit.service_uuids = 6U;
    st.last_audit.rssi_avg_dbm = -68;
    st.sd_ready = true;
    st.sd_max_stall_ms = 24U;
    st.esp_uptime_s = 1234U;
    st.uart_dropped = 99999UL;
    st.crc_errors = 12345UL;
    st.uart_errors = 42UL;

    /* Page 0 (empty + populated NEARBY) */
    st.view_page = 0U;
    ui_dashboard_render(&st);

    st.nearby_count = 2U;
    st.selected_idx = 1U;
    strcpy(st.nearby[0].label, "LongName123");
    st.nearby[0].rssi_dbm = -100;
    st.nearby[0].connectable = true;
    strcpy(st.nearby[1].label, "#A1B2");
    st.nearby[1].rssi_dbm = -58;
    st.nearby[1].connectable = false;
    ui_dashboard_render(&st);

    /* Page 1 (SUMMARY with devices & with zero devices) */
    st.view_page = 1U;
    ui_dashboard_render(&st);
    st.last_audit.total_devices = 0U;
    ui_dashboard_render(&st);

    /* Mode 2 (SEC-CHK pending + every Mode 2 verdict including INFO_NONCONN) */
    st.mode = APP_MODE_GATT_SEC_CHECK;
    st.has_gatt_result = false;
    ui_dashboard_render(&st);

    const char *verdicts[] = {
        "WARN_CLEARTEXT", "WARN_JUST_WORKS", "PASS_COMPLIANT",
        "INFO_NONCONN", "INFO_NO_CHARS", "ERR_CONNECT", "ERR_DISCONNECT", "WAIT_TARGET"
    };
    st.has_gatt_result = true;
    for (size_t i = 0U; i < sizeof(verdicts) / sizeof(verdicts[0]); ++i) {
        strcpy(st.last_gatt.verdict, verdicts[i]);
        st.last_gatt.handle = 0x0015U;
        st.last_gatt.sec_flags = 0x03U;
        strcpy(st.last_gatt.detail, "T1:Battery:85%");
        ui_dashboard_render(&st);
    }

    /* Out-of-bounds selected_idx + empty detail defensive render */
    st.nearby_count = 10U;
    st.selected_idx = 9U;
    strcpy(st.last_gatt.verdict, "WARN_CLEARTEXT");
    st.last_gatt.detail[0] = '\0';
    ui_dashboard_render(&st);
}

int main(void)
{
    test_ssd1306_init_flush_failure_and_bounds();
    test_button_debounce_and_mode_transitions();
    test_tel_dev_shrink_and_uart_recovery();
    test_battery_hysteresis_and_sudden_dip_disarm();
    test_ui_dashboard_all_views_and_verdicts();

    printf("ALL APP/UI/SSD1306 HOST INTEGRATION TESTS PASSED (5/5 groups).\n");
    return 0;
}
