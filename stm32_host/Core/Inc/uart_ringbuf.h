#ifndef UART_RINGBUF_H
#define UART_RINGBUF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Must be a power of two for lock-free mask wrapping. */
#define UART_RINGBUF_SIZE 4096U  /* holds one worst-case Mode 2 burst (~1.2 kB) plus a ~0.25 s SD stall at 115200 Bd */
#define UART_RINGBUF_MASK (UART_RINGBUF_SIZE - 1U)

typedef struct {
    uint8_t           buf[UART_RINGBUF_SIZE];
    volatile uint16_t head;
    volatile uint16_t tail;
    volatile uint32_t dropped;
} uart_ringbuf_t;

void     ringbuf_init(uart_ringbuf_t *rb);
bool     ringbuf_push_isr(uart_ringbuf_t *rb, uint8_t byte);
bool     ringbuf_pop(uart_ringbuf_t *rb, uint8_t *out_byte);
uint16_t ringbuf_available(const uart_ringbuf_t *rb);
uint32_t ringbuf_dropped_count(const uart_ringbuf_t *rb);
void     ringbuf_reset_stats(uart_ringbuf_t *rb);

#ifdef __cplusplus
}
#endif

#endif /* UART_RINGBUF_H */
