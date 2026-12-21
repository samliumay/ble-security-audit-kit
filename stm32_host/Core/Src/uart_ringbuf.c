#include "uart_ringbuf.h"

#include <limits.h>
#include <string.h>

/*
 * Lock-free SPSC ring buffer invariant:
 * - Single producer (USART2 RX ISR) is the sole writer of `head`, `buf[head]`,
 *   and `dropped`.
 * - Single consumer (main super-loop) is the sole writer of `tail` and reader
 *   of `buf[tail]`.
 * - One slot is left unused so `head == tail` unambiguously means empty and
 *   `((head + 1) & MASK) == tail` means full (capacity = UART_RINGBUF_SIZE - 1).
 * - `__DMB()` enforces memory ordering between payload access and index
 *   publication on Arm Cortex-M cores (and acts as a compiler barrier).
 */
#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
_Static_assert((UART_RINGBUF_SIZE >= 2U) &&
               (UART_RINGBUF_SIZE <= 32768U) &&
               ((UART_RINGBUF_SIZE & (UART_RINGBUF_SIZE - 1U)) == 0U),
               "UART_RINGBUF_SIZE must be a power of two in [2, 32768]");
#endif

#if defined(__ARM_ARCH)
#include "stm32f4xx.h"
#define RINGBUF_DMB() __DMB()
#else
#define RINGBUF_DMB() ((void)0)
#endif

void ringbuf_init(uart_ringbuf_t *rb)
{
    if (rb == NULL) {
        return;
    }
    memset(rb->buf, 0, sizeof(rb->buf));
    rb->head = 0U;
    rb->tail = 0U;
    rb->dropped = 0U;
    RINGBUF_DMB();
}

bool ringbuf_push_isr(uart_ringbuf_t *rb, uint8_t byte)
{
    if (rb == NULL) {
        return false;
    }

    uint16_t head = rb->head;
    uint16_t next_head = (uint16_t)((head + 1U) & UART_RINGBUF_MASK);

    if (next_head == rb->tail) {
        uint32_t dropped = rb->dropped;
        if (dropped < UINT32_MAX) {
            rb->dropped = dropped + 1U;
        }
        return false;
    }

    rb->buf[head] = byte;
    RINGBUF_DMB();
    rb->head = next_head;
    return true;
}

bool ringbuf_pop(uart_ringbuf_t *rb, uint8_t *out_byte)
{
    if (rb == NULL || out_byte == NULL) {
        return false;
    }

    uint16_t tail = rb->tail;
    if (tail == rb->head) {
        return false;
    }

    RINGBUF_DMB();
    *out_byte = rb->buf[tail];
    RINGBUF_DMB();
    rb->tail = (uint16_t)((tail + 1U) & UART_RINGBUF_MASK);
    return true;
}

uint16_t ringbuf_available(const uart_ringbuf_t *rb)
{
    if (rb == NULL) {
        return 0U;
    }

    uint16_t head = rb->head;
    uint16_t tail = rb->tail;
    return (uint16_t)(((uint32_t)head - (uint32_t)tail) & UART_RINGBUF_MASK);
}

uint32_t ringbuf_dropped_count(const uart_ringbuf_t *rb)
{
    if (rb == NULL) {
        return 0U;
    }
    return rb->dropped;
}

void ringbuf_reset_stats(uart_ringbuf_t *rb)
{
    if (rb == NULL) {
        return;
    }
    /* Single 32-bit store on Cortex-M4; call with RX quiesced for exact reset. */
    rb->dropped = 0U;
}
