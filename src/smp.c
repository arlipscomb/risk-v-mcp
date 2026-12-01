/* Starting the secondary harts. See SMP-PLAN.md. */

#include <stdint.h>

#include "console.h"
#include "cpu.h"
#include "cpumap.h"
#include "csr.h"
#include "dt.h"
#include "job.h"
#include "sbi.h"
#include "smp.h"
#include "timer.h"
#include "trap.h"
#include "vm.h"

#define SECONDARY_STACK_SIZE 16384UL
#define START_WAIT_TICKS     100 /* one second: how long to wait for a hart to report in */

static uint8_t secondary_stacks[CPU_MAX][SECONDARY_STACK_SIZE] __attribute__((aligned(16)));

extern void secondary_entry(void); /* entry.S */

#define SIE_SSIE (1UL << 1) /* supervisor software interrupt enable */

static volatile uint32_t release_flag; /* set by smp_release: the secondary harts may start scheduling */

/* Runs on a secondary hart, on its own stack, with tp = its struct cpu, the MMU
 * still off and no interrupts. Until the boot hart calls smp_release it must not
 * take the kernel lock: the boot hart holds it for as long as it runs the boot
 * code, and a waiting hart would trip the stuck-lock check. */
void secondary_main(struct cpu *c);

void secondary_main(struct cpu *c)
{
    trap_init();                      /* stvec and sscratch, as on the boot hart */
    vm_activate(vm_kernel_root());    /* the kernel page table the boot hart built */
    c->satp = csr_read(satp);
    c->tp_ok = cpu() == c;
    __atomic_store_n(&c->online, 1, __ATOMIC_RELEASE);

    /* Parked until smp_release. Only the software interrupt (the release is
     * announced with one) is enabled; wfi wakes on it even with SIE clear, and a
     * wake-up that came before the wfi is still pending. */
    csr_write(sie, SIE_SSIE);
    while (__atomic_load_n(&release_flag, __ATOMIC_ACQUIRE) == 0) {
        __asm__ volatile("wfi");
    }
    csr_clear(sip, SIE_SSIE);

    timer_init_secondary(); /* its own ticks: time slices, and a wake-up from idle */
    kernel_lock();
    c->active = 1;
    sched_secondary();
}

void smp_release(void)
{
    /* The boot hart must be wakeable by another hart's interrupt too (its sie has
     * only the timer and the UART so far). */
    csr_set(sie, SIE_SSIE);
    __atomic_store_n(&release_flag, 1, __ATOMIC_RELEASE);
    for (unsigned i = 1; i < CPU_MAX; i++) {
        if (__atomic_load_n(&cpu_table[i].online, __ATOMIC_ACQUIRE) != 0) {
            (void)sbi_send_ipi(1UL, cpu_table[i].hartid);
        }
    }
}

unsigned smp_online_count(void)
{
    unsigned n = 1; /* the boot hart */

    for (unsigned i = 1; i < CPU_MAX; i++) {
        if (__atomic_load_n(&cpu_table[i].online, __ATOMIC_ACQUIRE) != 0) {
            n++;
        }
    }
    return n;
}

void smp_start(void)
{
    uint64_t listed[16];
    uint64_t order[CPU_MAX];
    unsigned n = dt_cpu_count();
    unsigned skipped = 0;

    if (n > sizeof listed / sizeof listed[0]) {
        n = sizeof listed / sizeof listed[0];
    }
    for (unsigned i = 0; i < n; i++) {
        listed[i] = dt_cpu_hartid(i);
    }

    unsigned count = cpumap_build(cpu_table[0].hartid, listed, n, order, CPU_MAX, &skipped);

    con_section("smp");
    con_kv("harts", "%u in the device tree, %u used", n, count);
    if (skipped != 0) {
        con_warn("%u more harts than the kernel's limit of %d: left stopped", skipped, CPU_MAX);
    }

    for (unsigned i = 1; i < count; i++) {
        struct cpu *c = &cpu_table[i];

        c->index = i;
        c->hartid = order[i];
        c->stack_top = (uint64_t)(uintptr_t)&secondary_stacks[i][SECONDARY_STACK_SIZE];
        c->online = 0;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST); /* the table is written before any hart starts */

    for (unsigned i = 1; i < count; i++) {
        struct cpu *c = &cpu_table[i];
        struct sbiret r = sbi_hart_start(c->hartid, (uint64_t)(uintptr_t)secondary_entry,
                                         (uint64_t)(uintptr_t)c);

        if (r.error != 0) {
            con_warn("hart %lu: the firmware would not start it (SBI error %ld)", c->hartid,
                     (long)r.error);
            continue;
        }

        uint64_t start = timer_ticks();

        while (__atomic_load_n(&c->online, __ATOMIC_ACQUIRE) == 0 &&
               timer_ticks() - start < START_WAIT_TICKS) {
        }
        if (__atomic_load_n(&c->online, __ATOMIC_ACQUIRE) == 0) {
            con_warn("hart %lu did not report in within a second", c->hartid);
        } else if (!c->tp_ok || (c->satp >> 60) != 8) {
            con_fail("hart %lu is up but wrong: tp %s, satp 0x%lx", c->hartid,
                     c->tp_ok ? "ok" : "bad", c->satp);
        } else {
            con_ok("hart %lu online (cpu %u): own stack, tp, Sv39 on", c->hartid, c->index);
        }
    }
    con_kv("online", "%u of %u", smp_online_count(), count);
}
