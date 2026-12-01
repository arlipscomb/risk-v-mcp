/* Jobs and the scheduler.
 *
 * Every job has its own kernel stack and a saved kernel context (kcontext).
 * The scheduler runs in the context that called sched_run. To run a job it
 * switches into the job's saved context; the job gives control back by
 * switching to the scheduler context, either because it yielded (system call
 * or timer tick), or because it exited or was killed.
 *
 * A new job's saved context points at job_start, which builds the first trap
 * frame and returns into user mode. A job that was switched out resumes in
 * the middle of its trap handler, and the normal trap exit takes it back to
 * user mode.
 *
 * The scheduler runs with interrupts off. User mode always takes supervisor
 * interrupts, so timer ticks still reach a running job.
 */

#include <stddef.h>
#include <stdint.h>

#include "array.h"
#include "bind.h"
#include "console.h"
#include "cpu.h"
#include "csr.h"
#include "event.h"
#include "fpu.h"
#include "irq.h"
#include "job.h"
#include "jobtab.h"
#include "load.h"
#include "mem.h"
#include "memlayout.h"
#include "panic.h"
#include "pmm.h"
#include "sched.h"
#include "smp.h"
#include "syscall.h"
#include "timer.h"
#include "trap.h"
#include "uart.h"
#include "vm.h"
#include "lockcheck.h"

_Static_assert(sizeof(struct kcontext) == 112, "swtch.S assumes 112 bytes");

extern void enter_user(struct trap_frame *tf) __attribute__((noreturn));

static uint32_t next_id = 1;
static int last_picked = MAX_JOBS - 1;

/* The running job and the scheduler context are per hart (see cpu.h). Do not
 * hold the cpu pointer across a kctx_switch: a job can resume on another hart. */
#define current   (cpu()->current)
#define sched_ctx (cpu()->sched_ctx)

/* A job's kernel stack: the top 16 bytes hold the cpu pointer of the hart
 * running it (trapvec.S loads tp from there on a trap from user mode), and the
 * trap frame sits just below. KSTACK_TOP is also the value sscratch gets. */
#define KSTACK_TOP(j) ((uintptr_t)(j)->kstack_page + PAGE_SIZE - 16)

struct job *job_current(void)
{
    return current;
}

static int64_t last_exit_code;
static uint32_t nonzero_exits;

uint32_t job_nonzero_exits(void)
{
    return nonzero_exits;
}

struct trap_frame *job_frame(struct job *j)
{
    return (struct trap_frame *)(KSTACK_TOP(j) - sizeof(struct trap_frame));
}

int64_t job_last_exit_code(void)
{
    return last_exit_code;
}

/* Free a job's memory: its user pages, its page tables and its kernel stack.
 * The slot itself is left as it is. */
static void job_release(struct job *j)
{
    ev_release_all(j);
    array_release_all(j);
    image_release(&j->img);
    if (j->space != NULL) {
        vm_free_space(j->space);
        j->space = NULL;
    }
    if (j->kstack_page != NULL) {
        pmm_free(j->kstack_page);
        j->kstack_page = NULL;
    }
}

/* Throw away a job that never ran, or a failed attempt to build one. */
static void job_destroy(struct job *j)
{
    job_release(j);
    j->state = JOB_FREE;
}

/* A free slot with a fresh address space and kernel stack, or NULL. */
static struct job *job_alloc(uint64_t arg)
{
    struct job *j = NULL;

    for (int i = 0; i < MAX_JOBS; i++) {
        if (job_table[i].state == JOB_FREE) {
            j = &job_table[i];
            break;
        }
    }
    if (j == NULL) {
        return NULL;
    }

    memset(j, 0, sizeof *j);
    j->id = next_id++;
    j->arg = arg;
    j->space = vm_new_space();
    j->kstack_page = pmm_alloc();
    if (j->space == NULL || j->kstack_page == NULL) {
        job_destroy(j);
        return NULL;
    }
    image_init(&j->img, j->space);
    sysfile_init(j);
    return j;
}

/* Make a fully loaded job runnable. */
static void job_start(void) __attribute__((noreturn));
static struct job *job_ready(struct job *j)
{
    /* Instruction fetch must see the bytes just written as data. */
    __asm__ volatile("fence.i" ::: "memory");

    /* The first switch into this job lands in job_start, on a stack that
     * begins just below the trap frame job_start will build. */
    j->kctx.ra = (uint64_t)(uintptr_t)job_start;
    j->kctx.sp = KSTACK_TOP(j) - sizeof(struct trap_frame);
    j->state = JOB_RUNNABLE;
    return j;
}

/* First code to run in a new job's kernel context. Builds the trap frame
 * for the user program at the top of the job's kernel stack and returns
 * into user mode. The scheduler has already activated the job's address
 * space. */
static void job_start(void)
{
    struct job *j = current;
    struct trap_frame *tf = (struct trap_frame *)(KSTACK_TOP(j) - sizeof *tf);

    memset(tf, 0, sizeof *tf);
    tf->sepc = j->img.entry;
    tf->regs[2] = USER_STACK_TOP;
    tf->regs[10] = j->arg;
    /* SPP = 0 so sret goes to U-mode, SPIE = 1 so interrupts are on there.
     * SIE stays clear until then: sscratch is armed inside trap_return and
     * an interrupt taken in that window would be misread as a user trap. */
    tf->sstatus = (csr_read(sstatus) & ~(SSTATUS_SPP | SSTATUS_SIE | SSTATUS_FS)) | SSTATUS_SPIE;
    /* (FS is cleared: a job starts with the floating-point unit Off, and gets it, with zeroed
     * registers, when its first FP instruction traps. Copying the hart's FS would hand every
     * job the registers of whichever job ran last.) */

    /* The lock the scheduler held is handed over to this job and ends here:
     * from now until the next trap the hart runs user code. */
    kernel_unlock();
    enter_user(tf);
}

struct job *job_create(const void *image, size_t size, uint64_t arg)
{
    LOCK_CHECK();
    struct job *j = job_alloc(arg);

    if (j == NULL) {
        return NULL;
    }
    if (image_load_blob(&j->img, image, size) != 0) {
        job_destroy(j);
        return NULL;
    }
    return job_ready(j);
}

struct job *job_create_image(const struct rvcf_file *f, uint64_t arg,
                             const char **why)
{
    LOCK_CHECK();
    struct job *j = job_alloc(arg);

    if (j == NULL) {
        *why = LOAD_MSG_NOMEM;
        return NULL;
    }
    if (image_load(&j->img, f) != 0) {
        *why = LOAD_MSG_NOMEM;
        job_destroy(j);
        return NULL;
    }
    if (bind_image(&j->img, f, why) != 0) {
        job_destroy(j);
        return NULL;
    }
    return job_ready(j);
}

static int slot_runnable(void *ctx, int index)
{
    (void)ctx;
    return job_table[index].state == JOB_RUNNABLE;
}

/* Next runnable job after the one picked last, wrapping around. */
static struct job *pick_next(void)
{
    int index = sched_pick(last_picked, MAX_JOBS, slot_runnable, NULL);

    if (index < 0) {
        return NULL;
    }
    last_picked = index;
    return &job_table[index];
}

static unsigned count_state(enum job_state state)
{
    unsigned n = 0;

    for (int i = 0; i < MAX_JOBS; i++) {
        if (job_table[i].state == state) {
            n++;
        }
    }
    return n;
}

void sched_kick(void)
{
    unsigned runnable = count_state(JOB_RUNNABLE);

    if (runnable != 0) {
        cpu_kick_for(runnable);
    }
}

unsigned job_cpu_index(void)
{
    return cpu()->index;
}

/* Nothing can run, nobody is waiting for the console or a timeout, and some jobs
 * are still blocked: they wait for something no job is left to do (an event no
 * one will cause). Stop them, so the system goes on instead of hanging. */
static void stop_deadlocked(void)
{
    uint8_t kind[MAX_JOBS];
    uint8_t victim[MAX_JOBS];

    for (int i = 0; i < MAX_JOBS; i++) {
        const struct job *j = &job_table[i];

        kind[i] = j->state != JOB_BLOCKED ? SCHED_NOT_BLOCKED
                  : j->waiting_for == WAIT_EVENT ? SCHED_ON_EVENT : SCHED_ON_OTHER;
    }
    sched_deadlock_victims(kind, MAX_JOBS, victim);

    for (int i = 0; i < MAX_JOBS; i++) {
        struct job *j = &job_table[i];

        /* (stopping one job can wake its parent: check the state again) */
        if (!victim[i] || j->state != JOB_BLOCKED) {
            continue;
        }
        kprint_ensure_newline();
        kprintf(ANSI_GRAY "[job %u stopped: deadlock, nothing can wake it]" ANSI_RESET "\n", j->id);
        j->exit_code = E_DEADLOCK;
        last_exit_code = E_DEADLOCK;
        job_release(j); /* it never runs again: its kernel stack and memory go */
        jobtab_exited(j);
    }
}

/* The scheduler loop of one hart, with the kernel lock held (it is released only
 * while the hart waits in irq_idle, and while a job runs in user mode). */
static void schedule(int main_hart)
{
    for (;;) {
        if (panic_in_progress()) {
            cpu_park();
        }
        jobtab_wake_expired(timer_ticks()); /* waits that have run out of time */

        struct job *j = pick_next();
        enum sched_action what =
            sched_decide(j != NULL, jobtab_console_waiters(), jobtab_timed_waiters(),
                         count_state(JOB_RUNNING), jobtab_blocked_count(), main_hart);

        if (what == SCHED_EXIT) {
            return;
        }
        if (what == SCHED_IDLE) {
            irq_idle(); /* until a key is pressed, a tick, or another hart has work for us */
            continue;
        }
        if (what == SCHED_STOP_DEADLOCK) {
            stop_deadlocked();
            continue;
        }

        j->state = JOB_RUNNING;
        current = j;
        *(struct cpu **)KSTACK_TOP(j) = cpu(); /* for trapvec.S, see KSTACK_TOP */
        vm_activate(j->space);
        fp_dispatch(j);
        /* The job's code may have been written by another hart. */
        __asm__ volatile("fence.i" ::: "memory");
        sched_kick(); /* more jobs may be waiting, and idle harts to run them */

        kctx_switch(&sched_ctx, &j->kctx);

        /* The job yielded, exited or was killed. (This is the same hart's
         * scheduler again: a job switches back to the hart it runs on.) */
        vm_activate(vm_kernel_root());
        current = NULL;
        fp_leave(j);

        if (j->state == JOB_ZOMBIE) {
            job_release(j);
            jobtab_exited(j); /* frees the slot, or keeps it for the parent */
        }
    }
}

void sched_run(void)
{
    csr_clear(sstatus, SSTATUS_SIE);
    schedule(1);
    csr_set(sstatus, SSTATUS_SIE);
}

void sched_secondary(void)
{
    schedule(0);
    for (;;) {
    }
}

void job_yield(void)
{
    LOCK_CHECK();
    struct job *j = current;

    if (j == NULL) {
        panic("job_yield: no current job");
    }
    j->state = JOB_RUNNABLE;
    kctx_switch(&j->kctx, &sched_ctx);
}

void job_block_console(void)
{
    LOCK_CHECK();
    struct job *me = current;

    if (me == NULL) {
        panic("job_block_console: no current job");
    }
    jobtab_block_console(me);
    kctx_switch(&me->kctx, &sched_ctx);
}

int job_wait(uint32_t id, int64_t *code)
{
    LOCK_CHECK();
    struct job *me = current;
    int r;

    if (me == NULL) {
        panic("job_wait: no current job");
    }
    while ((r = jobtab_collect(me, id, code)) == 1) {
        /* The child is still running: let others run until it exits, which
         * makes this job runnable again. */
        kctx_switch(&me->kctx, &sched_ctx);
    }
    return r;
}

int job_event_wait(uint64_t h, int64_t ms)
{
    LOCK_CHECK();
    struct job *me = current;
    uint64_t deadline = 0;
    int first = 1;

    if (me == NULL) {
        panic("job_event_wait: no current job");
    }
    for (;;) {
        uint32_t index = 0;
        int r = ev_take(me, h, &index);

        if (r < 0) {
            return r;
        }
        if (r == 1) {
            return 0;
        }
        if (ms == 0) {
            return E_TIMEOUT;
        }
        if (ms > 0) {
            if (first) {
                uint64_t ticks = ((uint64_t)ms * TIMER_HZ + 999) / 1000;

                deadline = timer_ticks() + ticks;
                first = 0;
            } else if (timer_ticks() >= deadline) {
                return E_TIMEOUT;
            }
        }
        jobtab_block_event(me, index, ms > 0 ? deadline : 0);
        kctx_switch(&me->kctx, &sched_ctx);
    }
}

void job_exit(int64_t code)
{
    LOCK_CHECK();
    struct job *j = current;

    if (j == NULL) {
        panic("job_exit: no current job");
    }
    j->exit_code = code;
    last_exit_code = code;
    if (code != 0) {
        nonzero_exits++;
    }
    j->state = JOB_ZOMBIE;

    kprint_ensure_newline();
    if (smp_online_count() > 1) {
        kprintf(ANSI_GRAY "[job %u exited, code %ld, cpu %u]" ANSI_RESET "\n", j->id,
                (long)code, cpu()->index);
    } else {
        kprintf(ANSI_GRAY "[job %u exited, code %ld]" ANSI_RESET "\n", j->id,
                (long)code);
    }

    kctx_switch(&j->kctx, &sched_ctx);
    panic("job_exit: a finished job was resumed");
}
