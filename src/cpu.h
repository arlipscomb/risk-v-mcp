#ifndef CPU_H
#define CPU_H

#include <stdint.h>

#include "job.h"

/* Per-hart state, and the one kernel lock.
 *
 * Each hart has a struct cpu; the tp register points at it whenever the hart
 * runs kernel code. (User code may use tp for itself: trapvec.S reloads it on
 * every trap from user mode, from the word at the top of the job's kernel
 * stack, which the scheduler fills in when it starts the job.)
 *
 * The kernel lock (the "big lock") protects every kernel data structure. The
 * rules:
 *   - A hart holds it whenever it runs kernel code with interrupts off:
 *     from a trap out of user mode until the return to user mode, and in the
 *     scheduler loop.
 *   - It is released only while the hart is in user mode or waiting in wfi.
 *   - It belongs to the hart, not to a stack: a job that traps, the
 *     scheduler it switches to, and the next job that scheduler starts all
 *     run under the same hold.
 *   - A trap taken in kernel mode takes it only if the hart does not hold it
 *     already (see trap_handler).
 *
 * A job that was switched out may resume on another hart. So never keep the
 * pointer from cpu() across a kctx_switch: call cpu() again afterwards. */

#define CPU_MAX 8 /* harts the kernel will use */

struct cpu {
    uint32_t index;          /* 0 for the boot hart; also the place in cpu_table */
    uint64_t hartid;         /* the hart's own id (mhartid), as firmware numbers it */
    uint64_t stack_top;      /* kernel stack a secondary hart starts on (entry.S reads it
                                at offset 16: cpu.c checks) */
    struct job *current;     /* the job this hart is running, or NULL */
    struct kcontext sched_ctx; /* the scheduler loop of this hart */

    /* Written by a secondary hart as it starts, read by the boot hart (smp.c). */
    uint32_t online;         /* 1 once the hart runs kernel code with the MMU on */
    uint32_t tp_ok;          /* its tp pointed at this structure */
    uint64_t satp;           /* its satp when it came online */

    /* Scheduler state, kept under the kernel lock (see sched.h). */
    uint8_t active;          /* runs the scheduler loop */
    uint8_t idle;            /* waiting for work with the lock released (irq_idle) */
    uint8_t kicked;          /* sent a wake-up interrupt it has not acted on yet */
    uint32_t parked;         /* stopped for good because another hart panicked */
};

extern struct cpu cpu_table[CPU_MAX];

/* The cpu structure of the hart running this code. */
static inline struct cpu *cpu(void)
{
#ifdef __riscv
    struct cpu *c;

    __asm__ volatile("mv %0, tp" : "=r"(c));
    return c;
#else
    return &cpu_table[0]; /* host tests: one pretend hart */
#endif
}

/* Fill in the boot hart's entry (entry.S has already pointed tp at it). */
void cpu_boot_init(uint64_t hartid);

/* Wake up to `wanted` idle harts with an inter-processor interrupt, so that they
 * look for jobs to run. Call with the kernel lock held. */
void cpu_kick_for(unsigned wanted);

/* Stop this hart for good: interrupts off, waiting forever. Used by the harts that
 * are told to stop when one hart panics. */
void cpu_park(void) __attribute__((noreturn));

void kernel_lock(void);
void kernel_unlock(void);
int kernel_lock_held(void); /* does this hart hold it? */

#endif /* CPU_H */
