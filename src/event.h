#ifndef EVENT_H
#define EVENT_H

#include <stdint.h>

#include "job.h"

/* Events: named kernel objects jobs use to wait for each other (see the
 * SYS_EVENT_* calls in syscall.h for what they mean). This file keeps the
 * event table and the per-job handles; the blocking itself is job_event_wait
 * in job.c, built on ev_take and the jobtab_*_event functions. No assembly or
 * CSR access here, so it can be tested natively (tools/hosttest_event.c). */

#define MAX_EVENTS 32

/* Each takes the calling job and the raw arguments, and returns the result for
 * a0 (negative = E_* error). name is a NUL-terminated copy of the user's name. */
int64_t ev_open(struct job *j, const char *name, uint64_t flags);
int64_t ev_close(struct job *j, uint64_t h);
int64_t ev_cause(struct job *j, uint64_t h);
int64_t ev_reset(struct job *j, uint64_t h);
int64_t ev_probe(struct job *j, uint64_t h);

/* The look-and-take step of a wait. Returns 1 if the wait is over (a normal
 * event had happened, or a count of a counting event was taken), 0 if the job
 * must wait, or E_BADH. *index is the event's table index, for blocking on. */
int ev_take(struct job *j, uint64_t h, uint32_t *index);

/* The job is ending: close all its event handles. */
void ev_release_all(struct job *j);

/* A new job has no events. */
void ev_init_job(struct job *j);

/* Events in existence (for tests and leak checks). */
unsigned ev_in_use(void);

#endif /* EVENT_H */
