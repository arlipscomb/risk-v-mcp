#ifndef RXRING_H
#define RXRING_H

#include <stdint.h>

/* A fixed-size queue of received console bytes. The UART interrupt handler
 * pushes into it; the console reader pops from it. Both run in the kernel with
 * interrupts off, never at the same time, so it needs no locking. */

#define RX_RING_SIZE 256 /* a power of two */

/* Add a byte. Returns 0, or -1 if the queue is full (the byte is dropped). */
int rx_push(uint8_t b);

/* Remove the oldest byte, or return -1 if there is none. */
int rx_pop(void);

/* Bytes waiting. */
unsigned rx_count(void);

/* Throw away everything waiting. */
void rx_clear(void);

#endif /* RXRING_H */
