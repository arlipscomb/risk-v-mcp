#ifndef SCHED_H
#define SCHED_H

#include <stdint.h>

/* The scheduler's decisions, kept apart from the code that switches stacks so
 * that they can be tested on the host (with threads standing in for harts). */

enum sched_action {
    SCHED_RUN,           /* run the job that was picked */
    SCHED_IDLE,          /* nothing to run now: sleep until something happens */
    SCHED_STOP_DEADLOCK, /* stop the blocked jobs: nothing could ever wake them */
    SCHED_EXIT           /* the system has no jobs left: leave the scheduler */
};

/* What a hart's scheduler loop does next.
 *   have_job          a runnable job was picked
 *   console_waiters   jobs waiting for console input or room in the output queue
 *   timed_waiters     jobs waiting with a timeout
 *   running           jobs running on any hart right now
 *   blocked           jobs blocked for any reason
 *   main_hart         the boot hart's scheduler, which returns when everything is
 *                     done; the other harts' schedulers never return
 *
 * Blocked jobs are stopped as a deadlock only when no job is running anywhere:
 * a running job may yet wake them. */
enum sched_action sched_decide(int have_job, unsigned console_waiters, unsigned timed_waiters,
                               unsigned running, unsigned blocked, int main_hart);

/* Which blocked jobs to stop when nothing can wake any of them. kind[i] says what
 * slot i is: SCHED_NOT_BLOCKED, SCHED_ON_EVENT (waiting for an event) or
 * SCHED_ON_OTHER (waiting for a child, for example). Sets victim[i] to 1 for the
 * jobs to stop and returns how many.
 *
 * The jobs waiting for events are the cause of the deadlock; a job waiting for a
 * child (the shell, say, waiting for the program it started) is only stuck behind
 * them and goes on once they are stopped. So only the event waiters are chosen,
 * and, if there are none (so something else is wrong), every blocked job. */
#define SCHED_NOT_BLOCKED 0
#define SCHED_ON_EVENT    1
#define SCHED_ON_OTHER    2
unsigned sched_deadlock_victims(const uint8_t *kind, unsigned n, uint8_t *victim);

/* Round robin: the first slot after `last` (wrapping) for which runnable(ctx, i)
 * is true, or -1 if there is none. */
int sched_pick(int last, int n, int (*runnable)(void *ctx, int index), void *ctx);

/* Which idle harts to wake with an interrupt. Entries are indexed by cpu number. */
struct sched_cpu {
    uint8_t active; /* runs the scheduler */
    uint8_t idle;   /* waiting for work, with the kernel lock released */
    uint8_t kicked; /* already sent a wake-up it has not acted on yet */
};

/* Chooses up to `wanted` harts, other than `self`, that are active, idle and not
 * yet kicked, in index order; stores their indices in out and returns how many. */
unsigned sched_choose_kicks(const struct sched_cpu *c, unsigned n, unsigned self,
                            unsigned wanted, unsigned *out);

#endif /* SCHED_H */
