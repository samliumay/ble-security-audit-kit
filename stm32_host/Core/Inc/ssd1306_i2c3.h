#ifndef SSD1306_I2C3_H
#define SSD1306_I2C3_H

#include <stdbool.h>
#include <stdint.h>
#include "stm32f4xx_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SSD1306_I2C_ADDR  (0x3CU << 1)
#define SSD1306_WIDTH     128U
#define SSD1306_HEIGHT    64U
#define SSD1306_PAGES     (SSD1306_HEIGHT / 8U)
#define SSD1306_BUF_SIZE  (SSD1306_WIDTH * SSD1306_PAGES)

bool ssd1306_init(I2C_HandleTypeDef *hi2c);
bool ssd1306_is_ready(void);
void ssd1306_clear(void);
void ssd1306_set_pixel(uint8_t x, uint8_t y, bool on);
void ssd1306_draw_char(uint8_t x, uint8_t page, char c);
void ssd1306_draw_str(uint8_t x, uint8_t page, const char *str);
bool ssd1306_flush(void);

#ifdef __cplusplus
}
#endif

#endif /* SSD1306_I2C3_H */
