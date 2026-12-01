#include <stdint.h>

#include "console.h"
#include "cpu.h"
#include "csr.h"
#include "dt.h"
#include "lock.h"
#include "panic.h"
#include "sbi.h"

static uint32_t panic_flag; /* claimed by the first hart to panic */

int panic_in_progress(void)
{
    return __atomic_load_n(&panic_flag, __ATOMIC_ACQUIRE) != 0;
}

unsigned panic_begin(void)
{
    if (!klock_claim_once(&panic_flag)) {
        cpu_park(); /* another hart is panicking: leave the console to it */
    }
    klock_stop_waiters(); /* harts waiting for the kernel lock stop waiting */

    for (unsigned i = 0; i < CPU_MAX; i++) {
        if (i != cpu()->index && __atomic_load_n(&cpu_table[i].online, __ATOMIC_ACQUIRE) != 0) {
            (void)sbi_send_ipi(1UL, cpu_table[i].hartid); /* wakes it, in user mode or in wfi */
        }
    }

    /* Give the harts that run jobs a moment to stop: one that is in the middle of
     * kernel code stops when that code returns to user mode or goes idle. About
     * 50 ms; the time counter's frequency is the device tree's, if it is known yet. */
    uint64_t hz = dt_timebase_hz();
    uint64_t deadline = csr_read(0xc01) + hz / 20;
    unsigned running = 0;

    do {
        running = 0;
        for (unsigned i = 0; i < CPU_MAX; i++) {
            if (i != cpu()->index && cpu_table[i].active &&
                __atomic_load_n(&cpu_table[i].parked, __ATOMIC_ACQUIRE) == 0) {
                running++;
            }
        }
    } while (running != 0 && csr_read(0xc01) < deadline);
    return running;
}

void panic(const char *msg)
{
    unsigned running = panic_begin();

    kprint_ensure_newline();
    kprintf("\n" ANSI_BOLD ANSI_RED "*** PANIC: %s ***" ANSI_RESET "\n", msg);
    if (running != (unsigned)-1) {
        kprintf("  on cpu %u; the other harts are stopped%s\n", cpu()->index,
                running == 0 ? "" : " (not all of them: some did not answer in time)");
    }

    for (;;) {
        __asm__ volatile("wfi");
    }
}
