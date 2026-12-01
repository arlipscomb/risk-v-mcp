#ifndef IRQ_H
#define IRQ_H

#include <stdint.h>

/* Device interrupts: the UART's receive and transmit interrupts, through the PLIC.
 *
 * How input reaches a job. A byte typed at the terminal makes the UART raise
 * its interrupt, the PLIC passes it to the hart, and irq_dispatch moves the
 * byte into the receive queue (rxring.h) and wakes every job waiting for the
 * console (conin.c). A job that calls read on the console with nothing typed
 * does not poll: it is blocked, and the scheduler runs something else, or
 * sleeps if nothing else can run (irq_idle).
 *
 * Output works the other way round. A job's console output is put in the UART's
 * transmit queue (uart.h) and the UART's "transmitter empty" interrupt, handled
 * in irq_dispatch too, feeds it to the hardware. A job that finds the queue
 * short of room blocks like a reader does, and is woken by that interrupt.
 *
 * The interrupt reaches irq_dispatch in two ways: as a trap while a job runs
 * in user mode (the kernel itself runs with interrupts off), or, when the
 * scheduler has nothing to run, from irq_idle, which looks for pending
 * interrupts after waking from wfi. */

/* Take the UART's address and interrupt number and the PLIC's address and
 * context for this hart from the device tree (dt_init must have run), instead
 * of the QEMU virt values built into the drivers. Call before irq_init.
 * Returns 0, or the OR of IRQ_DT_* for what the tree did not say (those parts
 * keep their defaults). */
#define IRQ_DT_NO_UART    1
#define IRQ_DT_NO_PLIC    2
#define IRQ_DT_NO_CONTEXT 4
int irq_configure_from_dt(uint64_t hartid);

/* Set up the PLIC and the UART's receive interrupt, and enable supervisor
 * external interrupts. Call after the trap vector is installed. */
void irq_init(uint64_t hartid);

/* Handle every device interrupt now pending. Safe to call when none is. */
void irq_dispatch(void);

/* Used by the scheduler when no job can run but some are waiting for the
 * console: handle a pending timer tick or device interrupt, or, if there is
 * none, sleep until one arrives. Call with interrupts off. */
void irq_idle(void);

/* Boot-time test of the whole receive path, using the UART's loopback mode. */
void irq_selftest(void);

#endif /* IRQ_H */
