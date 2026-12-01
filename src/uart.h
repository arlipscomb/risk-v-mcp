#ifndef UART_H
#define UART_H

#include <stdint.h>

/* Output has two paths.
 *
 * The kernel's own messages (kprintf, panics) use uart_putc, which waits for
 * the UART byte by byte. It first sends anything still queued, so the two
 * paths never reorder output.
 *
 * Jobs' output goes through the transmit queue: uart_tx_put never waits, and
 * the UART's "transmitter empty" interrupt (uart_tx_isr, see irq.h) feeds the
 * bytes out. A writer that finds the queue short of room blocks instead of
 * spinning (see console_reserve in sysfile.h). */
#define UART_TX_RING_SIZE 4096 /* a power of two */

void uart_putc(char c);

/* Use the UART at this address and with this interrupt source (both from the
 * device tree) instead of the QEMU virt defaults. Call before irq_init. */
void uart_configure(uint64_t base, uint32_t irq);
uint32_t uart_irq_source(void);

/* Queue one byte for sending. Returns 0, or -1 if the queue is full. */
int uart_tx_put(uint8_t b);

/* Free places in the transmit queue. */
unsigned uart_tx_space(void);

/* Called from the interrupt handler: move queued bytes to the UART. Returns
 * how many were moved (0 if the UART was not ready or nothing was queued). */
int uart_tx_isr(void);

/* Send everything queued, waiting for the UART. */
void uart_flush(void);

/* The next received byte, or -1 if none is waiting. Never blocks. Bytes get
 * here from the receive interrupt (see uart_rx_isr and irq.h). */
int uart_getc(void);

/* Turn on the UART's receive interrupt. The PLIC and sie must be set up too
 * (irq_init does all of it). */
void uart_rx_init(void);

/* Called from the interrupt handler: move every byte the UART has received
 * into the receive queue. Returns how many. */
int uart_rx_isr(void);

/* Connect the UART's transmitter to its receiver, so that what is sent is
 * received (and raises the receive interrupt). For the boot self-test only:
 * while it is on, nothing reaches the terminal. */
void uart_set_loopback(int on);

/* For diagnostics: the interrupt enable, line status and interrupt
 * identification registers. Reading the identification register can clear a
 * pending transmit interrupt, so call this only when reporting a failure. */
void uart_debug_regs(uint8_t *ier, uint8_t *lsr, uint8_t *iir);
void uart_puts(const char *s);
void uart_puthex(uint64_t v);
void uart_putdec(uint64_t v);

/* Physical address of the UART this driver uses. */
uint64_t uart_base(void);

#endif /* UART_H */
