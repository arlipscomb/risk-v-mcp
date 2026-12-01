/* Queue of received console bytes. See rxring.h. */

#include <stdint.h>

#include "rxring.h"

_Static_assert((RX_RING_SIZE & (RX_RING_SIZE - 1)) == 0, "RX_RING_SIZE must be a power of two");

static uint8_t ring[RX_RING_SIZE];
static unsigned head; /* next byte to pop */
static unsigned tail; /* next free place; counts up, wraps via the mask */

int rx_push(uint8_t b)
{
    if (tail - head == RX_RING_SIZE) {
        return -1;
    }
    ring[tail % RX_RING_SIZE] = b;
    tail++;
    return 0;
}

int rx_pop(void)
{
    if (tail == head) {
        return -1;
    }
    uint8_t b = ring[head % RX_RING_SIZE];

    head++;
    return b;
}

unsigned rx_count(void)
{
    return tail - head;
}

void rx_clear(void)
{
    head = tail;
}
