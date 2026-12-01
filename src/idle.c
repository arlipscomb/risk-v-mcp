/* The parts of interrupt handling that touch CSRs: setting up, and what the
 * scheduler does when it has nothing to run. See irq.h. (Kept apart from
 * irq.c so that irq.c can be tested on the host.) */

#include <stddef.h>
#include <stdint.h>

#include "cpu.h"
#include "csr.h"
#include "dt.h"
#include "irq.h"
#include "panic.h"
#include "plic.h"
#include "timer.h"
#include "uart.h"

#define SIE_SEIE (1UL << 9) /* supervisor external interrupt enable */
#define SIP_SSIP (1UL << 1) /* supervisor software interrupt: another hart woke us */
#define SIP_STIP (1UL << 5)
#define SIP_SEIP (1UL << 9)

int irq_configure_from_dt(uint64_t hartid)
{
    int missing = 0;
    const struct dt_device *uart = dt_find_compatible("ns16550a", 0);
    const struct dt_device *plic = dt_find_compatible("sifive,plic-1.0.0", 0);

    if (plic == NULL) {
        plic = dt_find_compatible("riscv,plic0", 0);
    }
    if (uart != NULL && uart->irq != 0) {
        uart_configure(uart->base, uart->irq);
    } else {
        missing |= IRQ_DT_NO_UART;
    }
    if (plic != NULL) {
        int64_t context = dt_plic_context(plic, hartid);

        plic_configure(plic->base, context);
        if (context < 0) {
            missing |= IRQ_DT_NO_CONTEXT;
        }
    } else {
        missing |= IRQ_DT_NO_PLIC | IRQ_DT_NO_CONTEXT;
    }
    return missing;
}

void irq_init(uint64_t hartid)
{
    plic_init(hartid);
    uart_rx_init();
    plic_enable(uart_irq_source());
    csr_set(sie, SIE_SEIE);
}

void irq_idle(void)
{
    struct cpu *c = cpu(); /* no context switch happens in here */
    uint64_t pending = csr_read(sip);

    if (panic_in_progress()) {
        cpu_park();
    }

    /* From here until the lock is taken again another hart may send us a wake-up. */
    c->idle = 1;

    /* Interrupts are off here, so a pending interrupt does not trap: handle
     * it by hand. (A pending timer interrupt left alone would make wfi return
     * at once, forever.) */
    if ((pending & SIP_SSIP) != 0) {
        csr_clear(sip, SIP_SSIP); /* another hart has work for us: go and look */
    }
    if ((pending & SIP_STIP) != 0) {
        timer_tick();
    }
    if ((pending & SIP_SEIP) != 0 && c->index == 0) { /* the UART's interrupt goes to the boot hart */
        irq_dispatch();
    }
    if ((pending & (SIP_SSIP | SIP_STIP | SIP_SEIP)) == 0) {
        /* wfi returns when an interrupt that is enabled in sie becomes
         * pending, even with sstatus.SIE clear. If one arrived since we read
         * sip, it returns at once. */
        kernel_unlock(); /* the other harts must not wait for a sleeping one */
        __asm__ volatile("wfi");
        if (panic_in_progress()) {
            cpu_park(); /* woken by the stop order */
        }
        kernel_lock();
        csr_clear(sip, SIP_SSIP);
    }
    c->idle = 0;
    c->kicked = 0;
}
