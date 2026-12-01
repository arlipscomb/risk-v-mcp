/* Boot-time tests of the console's interrupt paths, using the UART's loopback
 * mode: a byte sent by hand must arrive in the receive queue by way of the
 * receive interrupt, and bytes put in the transmit queue must be sent by the
 * transmit interrupt (and so, through the loopback, received). Needs
 * interrupts enabled (after timer_init). */

#include <stdint.h>

#include "console.h"
#include "csr.h"
#include "irq.h"
#include "kprintf.h"
#include "rxring.h"
#include "timer.h"
#include "uart.h"

void irq_selftest(void)
{
    uint64_t start;
    int got = -1;

    rx_clear();
    start = timer_ticks();

    /* Nothing may be printed while loopback is on: it would not reach the
     * terminal. */
    uart_set_loopback(1);
    uart_putc('~');
    uart_set_loopback(0);

    /* The interrupt normally arrives as a trap, as soon as it is raised. If
     * interrupts are off, collect it by hand. Give it up to 5 ticks. */
    while (rx_count() == 0 && timer_ticks() - start < 5) {
        if ((csr_read(sip) & (1UL << 9)) != 0) {
            irq_dispatch();
        }
    }
    got = rx_pop();
    rx_clear();

    if (got == '~') {
        con_ok("UART receive interrupt reaches the kernel (PLIC)");
    } else {
        con_fail("no UART receive interrupt (got %d): the console cannot be read", got);
    }

    /* the transmit path: more than one FIFO's worth, so the interrupt must
     * come more than once */
    enum { N = 40 };
    int sent = 0, received = 0;
    int ok = 1;

    rx_clear();
    /* QEMU's UART paces loopback like a real one: until the baud divisor is
     * programmed it sends 9600 baud, about 1 ms a byte, so 40 bytes take over
     * 40 ms. The limit is far above that; the loops end as soon as all arrive. */
    enum { LIMIT_TICKS = 50 };
    start = timer_ticks();
    uart_set_loopback(1);
    for (int i = 0; i < N && timer_ticks() - start < LIMIT_TICKS; i++) {
        while (uart_tx_put((uint8_t)('0' + i % 10)) != 0 && timer_ticks() - start < LIMIT_TICKS) {
            if ((csr_read(sip) & (1UL << 9)) != 0) {
                irq_dispatch();
            }
        }
        sent++;
    }
    while (rx_count() < (unsigned)N && timer_ticks() - start < LIMIT_TICKS) {
        if ((csr_read(sip) & (1UL << 9)) != 0) {
            irq_dispatch();
        }
    }
    for (int i = 0; i < N; i++) {
        int b = rx_pop();

        if (b < 0) {
            break;
        }
        received++;
        if (b != '0' + i % 10) {
            ok = 0;
        }
    }
    uint64_t elapsed = timer_ticks() - start;
    unsigned left = UART_TX_RING_SIZE - uart_tx_space(); /* bytes still waiting in the queue */
    uint8_t ier, lsr, iir;

    /* Where does the missing byte stand? Capture the state before touching anything. */
    uart_debug_regs(&ier, &lsr, &iir);
    uint64_t pending = csr_read(sip);

    /* Does it go out when the sender is kicked by hand? (Tells a lost interrupt
     * from a sender that cannot send.) */
    int kicked = 0;

    if (left != 0) {
        kicked = uart_tx_isr();
        for (uint64_t t = timer_ticks(); timer_ticks() - t < 2 && rx_count() < (unsigned)N;) {
            if ((csr_read(sip) & (1UL << 9)) != 0) {
                irq_dispatch();
            }
        }
    }
    int late = (int)rx_count();

    uart_set_loopback(0);
    rx_clear();

    if (sent == N && received == N && ok) {
        con_ok("UART transmit interrupt sends the output queue (%d bytes)", N);
    } else {
        con_fail("transmit queue: %d queued, %d came back%s: console output may stall", sent,
                 received, ok ? "" : ", in the wrong order");
        con_kv("detail", "after %lu ticks: %u bytes left in queue, ier=%02x lsr=%02x iir=%02x sip=%lx",
               elapsed, left, ier, lsr, iir, pending);
        con_kv("detail", "kick by hand sent %d, then %d bytes in the receive queue", kicked, late);
    }
}
