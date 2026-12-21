/*
 * Board setup for the STM32F407G-DISC1 host (what CubeMX would generate from
 * CUBEMX_CONFIG.md): 168 MHz clock, USART2, I2C3, SPI2, ADC1, button and LEDs.
 */
#ifndef MAIN_H
#define MAIN_H

#include "stm32f4xx_hal.h"

#define SD_CS_Pin       GPIO_PIN_12
#define SD_CS_GPIO_Port GPIOB

extern UART_HandleTypeDef huart2;
extern I2C_HandleTypeDef hi2c3;
extern SPI_HandleTypeDef hspi2;
extern ADC_HandleTypeDef hadc1;

void Error_Handler(void);

#endif /* MAIN_H */
