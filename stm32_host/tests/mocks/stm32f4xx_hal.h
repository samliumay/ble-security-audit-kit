#ifndef STM32F4XX_HAL_H
#define STM32F4XX_HAL_H

/* Minimal host-test mock of STM32F4 HAL types and functions used by
 * app_main.c, ssd1306_i2c3.c, and ui_dashboard.c. */

#include <stdint.h>

typedef enum {
    HAL_OK      = 0x00U,
    HAL_ERROR   = 0x01U,
    HAL_BUSY    = 0x02U,
    HAL_TIMEOUT = 0x03U
} HAL_StatusTypeDef;

typedef enum {
    GPIO_PIN_RESET = 0U,
    GPIO_PIN_SET   = 1U
} GPIO_PinState;

typedef struct {
    uint32_t dummy;
} GPIO_TypeDef;

extern GPIO_TypeDef mock_gpioa;
extern GPIO_TypeDef mock_gpiod;

#define GPIOA (&mock_gpioa)
#define GPIOD (&mock_gpiod)

#define GPIO_PIN_0  ((uint16_t)0x0001U)
#define GPIO_PIN_12 ((uint16_t)0x1000U)
#define GPIO_PIN_13 ((uint16_t)0x2000U)
#define GPIO_PIN_14 ((uint16_t)0x4000U)
#define GPIO_PIN_15 ((uint16_t)0x8000U)

typedef enum {
    HAL_UART_STATE_READY   = 0x20U,
    HAL_UART_STATE_BUSY_RX = 0x22U
} HAL_UART_StateTypeDef;

typedef struct {
    volatile HAL_UART_StateTypeDef RxState;
    uint32_t cleared_flags;
} UART_HandleTypeDef;

typedef struct {
    int dummy;
} I2C_HandleTypeDef;

typedef struct {
    int dummy;
} ADC_HandleTypeDef;

#define __HAL_UART_CLEAR_OREFLAG(huart) ((huart)->cleared_flags |= 0x01U)
#define __HAL_UART_CLEAR_FEFLAG(huart)  ((huart)->cleared_flags |= 0x02U)
#define __HAL_UART_CLEAR_NEFLAG(huart)  ((huart)->cleared_flags |= 0x04U)
#define __HAL_UART_CLEAR_PEFLAG(huart)  ((huart)->cleared_flags |= 0x08U)

uint32_t          HAL_GetTick(void);
GPIO_PinState     HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin);
void              HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state);
HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *huart, uint8_t *data, uint16_t size, uint32_t timeout);
HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *huart, uint8_t *data, uint16_t size);
HAL_StatusTypeDef HAL_I2C_Master_Transmit(I2C_HandleTypeDef *hi2c, uint16_t dev_addr, uint8_t *data, uint16_t size, uint32_t timeout);
HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef *hadc);
HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef *hadc, uint32_t timeout);
uint32_t          HAL_ADC_GetValue(ADC_HandleTypeDef *hadc);
HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef *hadc);

#endif /* STM32F4XX_HAL_H */
