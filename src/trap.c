/* Trap setup and the C-level trap handler, for traps from kernel and user
 * code. */

#include <stddef.h>
#include <stdint.h>

#include "array.h"
#include "console.h"
#include "cpu.h"
#include "csr.h"
#include "irq.h"
#include "fpu.h"
#include "job.h"
#include "lockcheck.h"
#include "panic.h"
#include "syscall.h"
#include "timer.h"
#include "trap.h"

_Static_assert(sizeof(struct trap_frame) == 288, "trapvec.S assumes 288 bytes");
_Static_assert(offsetof(struct trap_frame, sepc) == 256, "sepc offset");
_Static_assert(offsetof(struct trap_frame, scause) == 264, "scause offset");
_Static_assert(offsetof(struct trap_frame, stval) == 272, "stval offset");
_Static_assert(offsetof(struct trap_frame, sstatus) == 280, "sstatus offset");

#define SCAUSE_INTERRUPT (1UL << 63)
#define EXC_ILLEGAL      2
#define EXC_BREAKPOINT   3
#define EXC_ECALL_U      8
#define EXC_LOAD_PF      13
#define EXC_STORE_PF     15
#define TRAP_INDEX       1 /* exit code of an Oberon program that indexed an array out of range */
#define IRQ_S_SOFT       1
#define IRQ_S_TIMER      5
#define IRQ_S_EXTERNAL   9

extern void trap_entry(void);

static const char *const exception_names[16] = {
    [0]  = "instruction address misaligned",
    [1]  = "instruction access fault",
    [2]  = "illegal instruction",
    [3]  = "breakpoint",
    [4]  = "load address misaligned",
    [5]  = "load access fault",
    [6]  = "store/AMO address misaligned",
    [7]  = "store/AMO access fault",
    [8]  = "environment call from U-mode",
    [9]  = "environment call from S-mode",
    [12] = "instruction page fault",
    [13] = "load page fault",
    [15] = "store/AMO page fault",
};

static void halt(void) __attribute__((noreturn));
static void halt(void)
{
    for (;;) {
        __asm__ volatile("wfi");
    }
}

/* Length in bytes of the instruction at addr: 2 if compressed, else 4. */
static unsigned insn_length(uint64_t addr)
{
    uint16_t low = *(volatile uint16_t *)addr;
    return (low & 3) == 3 ? 4 : 2;
}

static void print_field(const char *label, uint64_t value)
{
    kprintf("  " ANSI_GRAY "%-8s" ANSI_RESET " 0x%016lx\n", label, value);
}

static void print_exception(const struct trap_frame *tf)
{
    uint64_t cause = tf->scause;

    if (cause & SCAUSE_INTERRUPT) {
        kprintf("  unexpected interrupt, code %lu\n", cause & ~SCAUSE_INTERRUPT);
    } else {
        const char *name = cause < 16 ? exception_names[cause] : NULL;

        kprintf("  exception: %s\n", name != NULL ? name : "unknown");
    }
    print_field("scause", tf->scause);
    print_field("sepc", tf->sepc);
    print_field("stval", tf->stval);
    print_field("sstatus", tf->sstatus);
    print_field("ra", tf->regs[1]);
    print_field("sp", tf->regs[2]);
}

/* A trap the kernel cannot recover from: report it and stop. */
static void fatal(const struct trap_frame *tf) __attribute__((noreturn));
static void fatal(const struct trap_frame *tf)
{
    panic_begin(); /* the other harts stop; a second hart that gets here parks */
    kprint_ensure_newline();
    kprintf("\n" ANSI_BOLD ANSI_RED "*** KERNEL TRAP ***" ANSI_RESET "\n");
    print_exception(tf);
    kprintf(ANSI_RED "halting." ANSI_RESET "\n");
    halt();
}

void trap_init(void)
{
    /* sscratch = 0 tells trapvec.S that the hart is running kernel code. */
    csr_write(sscratch, 0);

    /* Direct mode: every trap goes to trap_entry (4-byte aligned). */
    csr_write(stvec, (uintptr_t)trap_entry);
}

static void trap_dispatch(struct trap_frame *tf);

void trap_handler(struct trap_frame *tf);

/* A trap from user mode always starts without the kernel lock; take it, and
 * give it back on the way out (a job that exits or is switched out leaves the
 * lock with the scheduler of its hart instead). A trap in kernel mode (an
 * interrupt while the boot code or the idle loop runs) takes it only if this
 * hart does not hold it already. */
void trap_handler(struct trap_frame *tf)
{
    int from_user = (tf->sstatus & SSTATUS_SPP) == 0;

    if (from_user && kernel_lock_held()) {
        panic("trap from user mode while the hart holds the kernel lock");
    }

    int took = !kernel_lock_held();

    if (took) {
        kernel_lock();
    }
    trap_dispatch(tf);
    if (took) {
        kernel_lock_check("trap_handler (leaving)");
        sched_kick(); /* what this trap did may have made jobs runnable for idle harts */
        kernel_unlock();
        if (from_user && kernel_lock_held()) {
            panic("returning to user mode with the kernel lock held");
        }
    }
}

static void trap_dispatch(struct trap_frame *tf)
{
    uint64_t cause = tf->scause;
    int from_user = (tf->sstatus & SSTATUS_SPP) == 0;

    if ((cause & SCAUSE_INTERRUPT) != 0) {
        if ((cause & ~SCAUSE_INTERRUPT) == IRQ_S_TIMER) {
            timer_tick();
#ifdef PANIC_TEST_CPU
            /* A test of stopping all harts: this cpu panics after PANIC_TEST_AFTER ticks
             * of running jobs (make run PANIC_TEST=<cpu>). */
            static unsigned user_ticks;

            if (from_user && cpu()->index == PANIC_TEST_CPU && ++user_ticks == PANIC_TEST_AFTER) {
                panic("test panic on purpose (built with PANIC_TEST)");
            }
#endif
            if (from_user) {
                job_yield(); /* time slice over */
            }
            return;
        }
        if ((cause & ~SCAUSE_INTERRUPT) == IRQ_S_SOFT) {
            /* Another hart woke this one for work it no longer needs to do, or the
             * wake-up arrived while the hart was already busy: nothing to do. */
            csr_clear(sip, 1UL << 1);
            if (panic_in_progress()) {
                cpu_park(); /* the wake-up was a stop order */
            }
            return;
        }
        if ((cause & ~SCAUSE_INTERRUPT) == IRQ_S_EXTERNAL) {
            irq_dispatch(); /* a key was pressed; the job carries on */
            return;
        }
        fatal(tf);
    }

    if (from_user) {
        struct job *job = job_current();

        if (cause == EXC_ECALL_U) {
            tf->sepc += 4; /* resume after the ecall */
            syscall_dispatch(tf);
            return;
        }

        if (cause == EXC_ILLEGAL && fp_enable_on_trap(job, tf)) {
            return; /* first floating-point instruction of this job: retried with the FP unit on */
        }

        /* A page fault in the array window is an access past the end of an array (the pages
         * of a slot beyond the length are not mapped, and a read-only array's pages are not
         * writable): the index trap, which ends the job with the code Oberon uses for it. */
        if ((cause == EXC_LOAD_PF || cause == EXC_STORE_PF) && array_is_window(tf->stval)) {
            kprint_ensure_newline();
            kprintf(ANSI_BOLD ANSI_YELLOW "[job %u: array index out of range]" ANSI_RESET "\n",
                    job != NULL ? job->id : 0U);
            job_exit(TRAP_INDEX);
        }

        /* Any other trap from user code kills the job, not the kernel. */
        kprint_ensure_newline();
        kprintf(ANSI_BOLD ANSI_YELLOW "[job %u killed by a trap]" ANSI_RESET "\n",
                job != NULL ? job->id : 0U);
        print_exception(tf);
        job_exit(-1);
    }

    if (cause == EXC_BREAKPOINT) {
        kprintf(ANSI_YELLOW "[trap] breakpoint at 0x%lx, skipping it" ANSI_RESET "\n",
                tf->sepc);
        tf->sepc += insn_length(tf->sepc);
        return;
    }

    fatal(tf);
}
