#ifndef JOBTAB_H
#define JOBTAB_H

#include <stdint.h>

#include "job.h"

/* The table of jobs and the parent and child bookkeeping that goes with it.
 * No assembly or CSR access here, so it can be tested natively (see
 * tools/hosttest_jobtab.c); job.c adds the context switching.
 *
 * A job that exits has its memory freed and then (see jobtab_exited):
 *  - if it has no parent, its slot is freed;
 *  - if its parent is alive, its slot is kept in state JOB_EXITED with its
 *    exit code, until the parent collects it with wait or itself ends;
 *  - when a job ends, its children are orphaned (parent = 0), and any of them
 *    that already exited are freed. */

#define MAX_JOBS 8

extern struct job job_table[MAX_JOBS];

/* The job with this id, or NULL (also for id 0 and for ids of freed slots). */
struct job *jobtab_find(uint32_t id);

/* j has finished and its memory is freed: orphan its children, then free its
 * slot or keep it for the parent, waking the parent if it is waiting for j. */
void jobtab_exited(struct job *j);

/* Try to collect child id for me. Returns:
 *   -1  id is not a child of me (or does not exist);
 *    0  the child had exited: *code is its exit code and its slot is freed;
 *    1  the child is still running: me is now JOB_BLOCKED waiting for it, and
 *       the caller must switch away and call again when woken. */
int jobtab_collect(struct job *me, uint32_t id, int64_t *code);

/* Event waiting (see event.h) and timeouts. */

/* me is about to wait for event number index: mark it JOB_BLOCKED on
 * WAIT_EVENT. wake_at is the timer tick at which it is woken anyway (a wait
 * with a time limit), or 0. The caller must then switch away. */
void jobtab_block_event(struct job *me, uint32_t index, uint64_t wake_at);

/* Make every job waiting for event number index runnable. Returns how many. */
int jobtab_wake_event(uint32_t index);

/* Make every blocked job whose wake_at is not after now runnable. Returns how many. */
int jobtab_wake_expired(uint64_t now);

/* How many blocked jobs have a time limit (so a timer tick will wake one). */
int jobtab_timed_waiters(void);

/* How many jobs are blocked, for whatever reason. */
int jobtab_blocked_count(void);

/* Console waiting (see conin.c and irq.h). */

/* me is about to wait for console input: mark it JOB_BLOCKED on WAIT_CONSOLE.
 * The caller must then switch away. */
void jobtab_block_console(struct job *me);

/* Make every job waiting for the console runnable again. Returns how many. */
int jobtab_wake_console(void);

/* How many jobs are waiting for the console. */
int jobtab_console_waiters(void);

#endif /* JOBTAB_H */
