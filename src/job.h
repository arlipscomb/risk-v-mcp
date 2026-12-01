#ifndef JOB_H
#define JOB_H

#include <stddef.h>
#include <stdint.h>

#include "fpu.h"
#include "loadimg.h"
#include "sysfile.h"
#include "vm.h"

/* Callee-saved state for a kernel context switch; layout shared with
 * swtch.S. */
struct kcontext {
    uint64_t ra;
    uint64_t sp;
    uint64_t s[12];
};

void kctx_switch(struct kcontext *from, struct kcontext *to);

enum job_state {
    JOB_FREE = 0,
    JOB_RUNNABLE, /* ready, waiting for its turn */
    JOB_RUNNING,  /* the job the scheduler last switched to */
    JOB_BLOCKED,  /* waiting for a child to exit (SYS_WAIT), for console input or for an event */
    JOB_ZOMBIE,   /* exiting: the scheduler has yet to free its memory */
    JOB_EXITED    /* memory freed; the slot and exit code are kept until the
                     parent waits for it, or the parent itself ends */
};

/* A job: one address space, one user program, one kernel stack. */
struct job {
    uint32_t id;
    enum job_state state;
    int64_t exit_code;
    uint64_t arg; /* passed to the program in a0 */

    uint32_t parent;      /* id of the job that spawned this one; 0 if none (or gone) */
    uint32_t waiting_for; /* while BLOCKED: the child's id, or WAIT_CONSOLE */
    int privileged;       /* started from a file with the compiler attribute */
    struct handle handles[MAX_HANDLES]; /* open files; handle 0 is the console */
    uint8_t events[SYS_MAX_EVENTS];     /* event handles: an index into the event table + 1, or 0 */
    uint32_t wait_event;                /* while BLOCKED on WAIT_EVENT: the event's table index */
    uint64_t wake_at;                   /* while BLOCKED: the timer tick to wake at anyway, or 0 */
    uint8_t arrays[SYS_MAX_ARRAYS];     /* array handles: an index into the array table + 1, or 0 */
    void *array_desc;                   /* the page of array descriptors mapped for this job, or NULL */

    pagetable_t space;
    struct image img;  /* the user memory mapped into space */
    void *kstack_page; /* kernel stack used while this job traps */

    struct kcontext kctx; /* where the job resumes in the kernel */

    int fp_used;         /* the job has used floating point (see fpu.h) */
    struct fp_state fp;  /* its FP registers while it is not running, valid if fp_used */
};

/* Build a runnable job from a position-independent program image of at most
 * one page. arg arrives in register a0. Returns NULL if memory or job slots
 * run out. */
struct job *job_create(const void *image, size_t size, uint64_t arg);

/* Build a runnable job from a validated program (see load_program, which does
 * the checking): map it, then bind its imports. The file's contents are
 * copied; arg arrives in a0. Returns NULL with a message in *why (not NULL)
 * if memory or job slots run out or an import cannot be resolved. */
struct job *job_create_image(const struct rvcf_file *f, uint64_t arg,
                             const char **why);

/* Exit code of the job that most recently exited. */
int64_t job_last_exit_code(void);

/* Block the calling job until its child id has exited, then collect its exit
 * code and free the child's slot. Returns 0, or -1 if id is not a child of the
 * caller (including one already waited for). Called from a system call. */
int job_wait(uint32_t id, int64_t *code);

/* waiting_for value of a job blocked until console input arrives. Not a job id. */
#define WAIT_CONSOLE 0xFFFFFFFFU

/* waiting_for value of a job blocked on an event (which one is in wait_event). */
#define WAIT_EVENT 0xFFFFFFFEU

/* SYS_EVENT_WAIT: wait for the event under handle h, at most ms milliseconds
 * (EVENT_FOREVER: no limit; 0: do not wait). Returns 0, E_TIMEOUT or E_BADH.
 * Called from a system call; may switch to other jobs. */
int job_event_wait(uint64_t h, int64_t ms);

/* Block the current job until console input may be available (see irq.h), then
 * return. The caller must look again: it may have been woken for nothing. */
void job_block_console(void);

/* The boot hart's scheduler: run every runnable job, round-robin, until none are
 * left anywhere. Jobs are preempted by timer ticks and can give up the CPU with
 * job_yield. Finished jobs are cleaned up here. Returns when all jobs have
 * exited, on any hart. Once smp_release has been called the other harts run jobs
 * too (see sched_secondary). */
void sched_run(void);

/* The same for a secondary hart: runs jobs forever, waiting when there are none.
 * Call with the kernel lock held, interrupts off, after timer_init_secondary. */
void sched_secondary(void) __attribute__((noreturn));

/* Wake idle harts if there are runnable jobs for them. Call with the kernel lock held. */
void sched_kick(void);

/* The cpu number of the hart running the calling job (SYS_CPUID). */
unsigned job_cpu_index(void);

/* Give up the CPU: mark the current job runnable and switch to the
 * scheduler. Returns when the job is next scheduled. */
void job_yield(void);

/* The job whose code is running or trapping right now, or NULL. */
struct job *job_current(void);

/* The trap frame of a job that has started: at the top of its kernel stack. */
struct trap_frame *job_frame(struct job *j);

/* How many jobs have ended with a nonzero code or been killed since boot (for the self-tests). */
uint32_t job_nonzero_exits(void);

/* End the current job. Its resources are released by the scheduler. */
void job_exit(int64_t code) __attribute__((noreturn));

#endif /* JOB_H */
