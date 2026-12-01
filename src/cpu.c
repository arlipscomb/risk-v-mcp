#include "cpu.h"

#include <stddef.h>

#include "console.h"
#include "lock.h"
#include "lockcheck.h"
#include "panic.h"
#include "sbi.h"
#include "sched.h"

_Static_assert(offsetof(struct cpu, stack_top) == 16, "entry.S loads the stack from offset 16");

struct cpu cpu_table[CPU_MAX];

static struct klock big_lock = KLOCK_INIT;

void cpu_boot_init(uint64_t hartid)
{
    cpu_table[0].index = 0;
    cpu_table[0].hartid = hartid;
    cpu_table[0].active = 1;
}

void cpu_kick_for(unsigned wanted)
{
    struct sched_cpu view[CPU_MAX];
    unsigned chosen[CPU_MAX];

    for (unsigned i = 0; i < CPU_MAX; i++) {
        view[i].active = cpu_table[i].active;
        view[i].idle = cpu_table[i].idle;
        view[i].kicked = cpu_table[i].kicked;
    }

    unsigned n = sched_choose_kicks(view, CPU_MAX, cpu()->index, wanted, chosen);

    for (unsigned k = 0; k < n; k++) {
        struct cpu *c = &cpu_table[chosen[k]];

        c->kicked = 1; /* cleared by the hart when it wakes (irq_idle) */
        (void)sbi_send_ipi(1UL, c->hartid); /* a mask of one hart: the base itself */
    }
}

void kernel_lock(void)
{
    klock_acquire(&big_lock, cpu()->index + 1);
}

void kernel_lock_check(const char *where)
{
    if (!kernel_lock_held()) {
        kprint_ensure_newline();
        kprintf("kernel lock not held in %s (cpu %u)\n", where, cpu()->index);
        panic("code that needs the kernel lock ran without it");
    }
}

void kernel_unlock(void)
{
    klock_release(&big_lock, cpu()->index + 1);
}

int kernel_lock_held(void)
{
    return klock_held_by(&big_lock, cpu()->index + 1);
}

void cpu_park(void)
{
    __atomic_store_n(&cpu()->parked, 1, __ATOMIC_RELEASE);
    __asm__ volatile("csrc sstatus, %0" ::"r"(2UL)); /* SIE off */
    for (;;) {
        __asm__ volatile("wfi");
    }
}

void klock_halted(void)
{
    cpu_park();
}

void klock_fail(const char *msg)
{
    /* Who has the lock is the first thing to know about a lock that is stuck. */
    uint32_t owner = big_lock.owner;

    kprint_ensure_newline();
    if (owner == 0) {
        kprintf("kernel lock: free; this is cpu %u\n", cpu()->index);
    } else {
        kprintf("kernel lock: held by cpu %u; this is cpu %u\n", owner - 1, cpu()->index);
    }
    panic(msg);
}
