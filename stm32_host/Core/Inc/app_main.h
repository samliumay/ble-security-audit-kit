#ifndef APP_MAIN_H
#define APP_MAIN_H

#include <stdint.h>
#include "stm32f4xx_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * STM32F407G-DISC1 ADC reference voltage in mV.
 * Note: On MB997D DISC1 boards powered via 5V -> LD3985 -> BAT60J Schottky,
 * VDD/VDDA is typically ~3000 mV (verify with a multimeter on the 3V pin or
 * calibrate against internal VREFIN_CAL). Change to 3300 if your board VDD
 * measures 3.30 V.
 */
#ifndef APP_ADC_VREF_MV
#define APP_ADC_VREF_MV 3000U
#endif

#define APP_VBAT_PRESENT_MV  1500U
#define APP_VBAT_WARN_MV     3400U
#define APP_VBAT_SHUTDOWN_MV 3200U
#define APP_VBAT_HYST_MV     50U
#define APP_VBAT_LOW_CONSEC  3U

void app_init(UART_HandleTypeDef *huart, I2C_HandleTypeDef *hi2c, ADC_HandleTypeDef *hadc);
void app_loop(void);
void app_uart_rx_byte_isr(uint8_t byte);
void app_uart_rx_cplt_isr(UART_HandleTypeDef *huart);
void app_uart_error_isr(UART_HandleTypeDef *huart);

#ifdef __cplusplus
}
#endif

#endif /* APP_MAIN_H */
