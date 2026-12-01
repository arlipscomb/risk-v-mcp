/* The job table. See jobtab.h. */

#include <stddef.h>
#include <stdint.h>

#include "jobtab.h"
#include "lockcheck.h"

struct job job_table[MAX_JOBS];

struct job *jobtab_find(uint32_t id)
{
    if (id == 0) {
        return NULL;
    }
    for (int i = 0; i < MAX_JOBS; i++) {
        if (job_table[i].state != JOB_FREE && job_table[i].id == id) {
            return &job_table[i];
        }
    }
    return NULL;
}

void jobtab_exited(struct job *j)
{
    LOCK_CHECK();
    for (int i = 0; i < MAX_JOBS; i++) {
        struct job *c = &job_table[i];

        if (c == j || c->state == JOB_FREE || c->parent != j->id) {
            continue;
        }
        if (c->state == JOB_EXITED) {
            c->state = JOB_FREE; /* nobody is left to collect it */
        } else {
            c->parent = 0;
        }
    }

    struct job *p = jobtab_find(j->parent);

    if (p == NULL) {
        j->parent = 0;
        j->state = JOB_FREE;
        return;
    }
    j->state = JOB_EXITED;
    if (p->state == JOB_BLOCKED && p->waiting_for == j->id) {
        p->state = JOB_RUNNABLE;
        p->wake_at = 0;
    }
}

int jobtab_collect(struct job *me, uint32_t id, int64_t *code)
{
    LOCK_CHECK();
    struct job *c = jobtab_find(id);

    if (c == NULL || c == me || c->parent != me->id) {
        return -1;
    }
    if (c->state == JOB_EXITED) {
        *code = c->exit_code;
        c->state = JOB_FREE;
        c->parent = 0;
        return 0;
    }
    me->state = JOB_BLOCKED;
    me->waiting_for = id;
    me->wake_at = 0;
    return 1;
}

void jobtab_block_console(struct job *me)
{
    LOCK_CHECK();
    me->state = JOB_BLOCKED;
    me->waiting_for = WAIT_CONSOLE;
    me->wake_at = 0;
}

void jobtab_block_event(struct job *me, uint32_t index, uint64_t wake_at)
{
    LOCK_CHECK();
    me->state = JOB_BLOCKED;
    me->waiting_for = WAIT_EVENT;
    me->wait_event = index;
    me->wake_at = wake_at;
}

int jobtab_wake_event(uint32_t index)
{
    LOCK_CHECK();
    int n = 0;

    for (int i = 0; i < MAX_JOBS; i++) {
        struct job *j = &job_table[i];

        if (j->state == JOB_BLOCKED && j->waiting_for == WAIT_EVENT && j->wait_event == index) {
            j->state = JOB_RUNNABLE;
            j->wake_at = 0;
            n++;
        }
    }
    return n;
}

int jobtab_wake_expired(uint64_t now)
{
    LOCK_CHECK();
    int n = 0;

    for (int i = 0; i < MAX_JOBS; i++) {
        struct job *j = &job_table[i];

        if (j->state == JOB_BLOCKED && j->wake_at != 0 && j->wake_at <= now) {
            j->state = JOB_RUNNABLE;
            j->wake_at = 0;
            n++;
        }
    }
    return n;
}

int jobtab_timed_waiters(void)
{
    int n = 0;

    for (int i = 0; i < MAX_JOBS; i++) {
        if (job_table[i].state == JOB_BLOCKED && job_table[i].wake_at != 0) {
            n++;
        }
    }
    return n;
}

int jobtab_blocked_count(void)
{
    int n = 0;

    for (int i = 0; i < MAX_JOBS; i++) {
        if (job_table[i].state == JOB_BLOCKED) {
            n++;
        }
    }
    return n;
}

int jobtab_wake_console(void)
{
    LOCK_CHECK();
    int n = 0;

    for (int i = 0; i < MAX_JOBS; i++) {
        struct job *j = &job_table[i];

        if (j->state == JOB_BLOCKED && j->waiting_for == WAIT_CONSOLE) {
            j->state = JOB_RUNNABLE;
            j->wake_at = 0;
            n++;
        }
    }
    return n;
}

int jobtab_console_waiters(void)
{
    int n = 0;

    for (int i = 0; i < MAX_JOBS; i++) {
        if (job_table[i].state == JOB_BLOCKED && job_table[i].waiting_for == WAIT_CONSOLE) {
            n++;
        }
    }
    return n;
}
