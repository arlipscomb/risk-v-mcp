/* Supervisor timer ticks using the Sstc extension (stimecmp). */

#include "csr.h"
#include "dt.h"
#include "timer.h"

#define SIE_STIE (1UL << 5) /* supervisor timer interrupt enable */

/* "time" counts per timer tick: the device tree's timebase frequency divided
 * by TIMER_HZ. Set in timer_init(). */
static uint64_t interval;

/* The clock is the machine's time counter, which every hart reads alike, divided
 * into ticks: it does not depend on any hart having handled its timer interrupt. */
static uint64_t start_time;

/* CSR numbers are written out so the assembler needs no Sstc awareness:
 * 0xc01 = time (read-only), 0x14d = stimecmp. */

static uint64_t time_now(void)
{
    return csr_read(0xc01);
}

static void set_compare(uint64_t when)
{
    csr_write(0x14d, when);
}

void timer_init(void)
{
    interval = dt_timebase_hz() / TIMER_HZ;
    start_time = time_now();

    /* Arm the compare register first: its reset value can be 0, which
     * would make the interrupt pending as soon as it is enabled. */
    set_compare(time_now() + interval);

    csr_set(sie, SIE_STIE);
    csr_set(sstatus, SSTATUS_SIE);
}

/* A secondary hart: its own tick, for time slices and to wake it from idle. It
 * does not enable interrupts globally: the hart takes them in user mode (SPIE)
 * and wakes from wfi on them in the idle loop. The clock is the time counter
 * (see timer_ticks), not a count of interrupts. */
void timer_init_secondary(void)
{
    set_compare(time_now() + interval);
    csr_set(sie, SIE_STIE);
}

void timer_tick(void)
{
    /* Advance from the previous deadline to avoid drift, but resync if
     * we have fallen behind (for example while stopped in a debugger). */
    uint64_t next = csr_read(0x14d) + interval;
    uint64_t now = time_now();
    if (next <= now) {
        next = now + interval;
    }
    set_compare(next);
}

uint64_t timer_ticks(void)
{
    if (interval == 0) {
        return 0; /* before timer_init */
    }
    return (time_now() - start_time) / interval;
}
