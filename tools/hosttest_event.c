/* Host-side test of events (src/event.c with src/jobtab.c): opening and sharing
 * by name, normal and counting events, waking waiters, timeouts, handle and
 * table limits, cleanup when jobs end, and a random comparison with a simple
 * model. The blocking switch itself (job_event_wait) is in job.c and is not
 * tested here; what it relies on (ev_take, the wake-up functions) is. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "event.h"
#include "jobtab.h"

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define EQ(a, b) do { long long x_ = (long long)(a), y_ = (long long)(b); \
    if (x_ != y_) { printf("FAIL line %d: %s is %lld, wanted %lld\n", __LINE__, #a, x_, y_); failures++; } } while (0)

static struct job *make(uint32_t id)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        if (job_table[i].state == JOB_FREE) {
            memset(&job_table[i], 0, sizeof job_table[i]);
            job_table[i].id = id;
            job_table[i].state = JOB_RUNNING;
            return &job_table[i];
        }
    }
    printf("harness: table full\n");
    exit(2);
}

static void end_job(struct job *j)
{
    ev_release_all(j);
    j->state = JOB_FREE;
}

/* wait the way job_event_wait does, up to the point of switching away */
static int try_wait(struct job *j, uint64_t h, uint64_t wake_at)
{
    uint32_t idx = 0;
    int r = ev_take(j, h, &idx);

    if (r == 0) {
        jobtab_block_event(j, idx, wake_at);
    }
    return r;
}

static void test_basic(void)
{
    struct job *a = make(1), *b = make(2);

    EQ(ev_in_use(), 0);
    EQ(ev_open(a, "x", 0), E_NOENT);                   /* no such event, no CREATE */
    EQ(ev_open(a, "x", EVENT_CREATE), 0);
    EQ(ev_in_use(), 1);
    EQ(ev_open(b, "x", 0), 0);                         /* b finds it by name */
    EQ(ev_open(b, "x", 0), 1);                         /* a second handle to it */
    EQ(ev_in_use(), 1);
    EQ(ev_open(b, "x", EVENT_COUNTING), E_INVAL);      /* the other kind */
    EQ(ev_open(a, "x", EVENT_CREATE | EVENT_COUNTING), E_INVAL);
    EQ(ev_open(a, "y", EVENT_CREATE | EVENT_COUNTING), 1);
    EQ(ev_open(a, "y", EVENT_COUNTING), 2);
    EQ(ev_open(a, "y", 0), E_INVAL);

    /* bad names and flags */
    EQ(ev_open(a, "", EVENT_CREATE), E_INVAL);
    EQ(ev_open(a, "bad\tname", EVENT_CREATE), E_INVAL);
    EQ(ev_open(a, "0123456789012345678901234567890", EVENT_CREATE), 3); /* 31 characters */
    EQ(ev_open(a, "01234567890123456789012345678901", EVENT_CREATE), E_INVAL); /* 32 */
    EQ(ev_open(a, "z", 0x80), E_INVAL);
    EQ(ev_open(a, "with space and ./", EVENT_CREATE), 4);  /* any printable name */

    /* names are case sensitive */
    EQ(ev_open(a, "X", EVENT_CREATE), 5);
    EQ(ev_in_use(), 5);

    /* bad handles */
    EQ(ev_close(a, 9), E_BADH);
    EQ(ev_cause(a, 99), E_BADH);
    EQ(ev_reset(a, 6), E_BADH);
    EQ(ev_probe(a, 7), E_BADH);
    {
        uint32_t i;

        EQ(ev_take(a, 7, &i), E_BADH);
    }
    EQ(ev_close(a, 0), 0);
    EQ(ev_close(a, 0), E_BADH);                        /* closed */
    EQ(ev_probe(a, 0), E_BADH);

    end_job(a);
    end_job(b);
    EQ(ev_in_use(), 0);
}

static void test_normal(void)
{
    struct job *a = make(1);
    uint32_t i;

    EQ(ev_open(a, "e", EVENT_CREATE), 0);
    EQ(ev_probe(a, 0), 0);
    EQ(ev_take(a, 0, &i), 0);                          /* not happened: must wait */
    a->state = JOB_RUNNING;
    EQ(ev_cause(a, 0), 0);
    EQ(ev_probe(a, 0), 1);
    EQ(ev_take(a, 0, &i), 1);                          /* happened... */
    EQ(ev_take(a, 0, &i), 1);                          /* ...and stays so */
    EQ(ev_cause(a, 0), 0);                             /* again: still just happened */
    EQ(ev_probe(a, 0), 1);
    EQ(ev_reset(a, 0), 0);
    EQ(ev_probe(a, 0), 0);
    EQ(ev_take(a, 0, &i), 0);
    end_job(a);
}

static void test_counting(void)
{
    struct job *a = make(1);
    uint32_t i;

    EQ(ev_open(a, "s", EVENT_CREATE | EVENT_COUNTING), 0);
    EQ(ev_take(a, 0, &i), 0);
    ev_cause(a, 0);
    ev_cause(a, 0);
    ev_cause(a, 0);
    EQ(ev_probe(a, 0), 3);
    EQ(ev_take(a, 0, &i), 1);
    EQ(ev_probe(a, 0), 2);
    EQ(ev_take(a, 0, &i), 1);
    EQ(ev_take(a, 0, &i), 1);
    EQ(ev_take(a, 0, &i), 0);
    EQ(ev_probe(a, 0), 0);
    ev_cause(a, 0);
    ev_cause(a, 0);
    EQ(ev_reset(a, 0), 0);
    EQ(ev_probe(a, 0), 0);
    end_job(a);
}

static void test_waking(void)
{
    struct job *a = make(1), *b = make(2), *c = make(3), *d = make(4);

    EQ(ev_open(a, "p", EVENT_CREATE), 0);
    EQ(ev_open(b, "p", 0), 0);
    EQ(ev_open(c, "q", EVENT_CREATE), 0);
    EQ(ev_open(d, "p", 0), 0);

    /* b and d wait for p, c for q */
    EQ(try_wait(b, 0, 0), 0);
    EQ(try_wait(c, 0, 0), 0);
    EQ(try_wait(d, 0, 0), 0);
    EQ(jobtab_blocked_count(), 3);
    CHECK(b->state == JOB_BLOCKED && b->waiting_for == WAIT_EVENT);
    EQ(jobtab_timed_waiters(), 0);

    /* causing p wakes b and d, not c; c is blocked on q */
    EQ(ev_cause(a, 0), 0);
    CHECK(b->state == JOB_RUNNABLE);
    CHECK(d->state == JOB_RUNNABLE);
    CHECK(c->state == JOB_BLOCKED);
    EQ(try_wait(b, 0, 0), 1);                          /* it looks again and finds it happened */
    EQ(try_wait(d, 0, 0), 1);

    /* a waiter with a time limit */
    b->state = JOB_RUNNING;
    ev_reset(a, 0);
    EQ(try_wait(b, 0, 50), 0);
    EQ(jobtab_timed_waiters(), 1);
    EQ(jobtab_wake_expired(49), 0);
    CHECK(b->state == JOB_BLOCKED);
    EQ(jobtab_wake_expired(50), 1);                    /* due */
    CHECK(b->state == JOB_RUNNABLE);
    EQ(b->wake_at, 0);
    EQ(jobtab_wake_expired(1000), 0);                  /* once only */
    EQ(jobtab_timed_waiters(), 0);

    /* a timed waiter woken by the event is no longer timed */
    b->state = JOB_RUNNING;
    EQ(try_wait(b, 0, 500), 0);
    ev_cause(a, 0);
    CHECK(b->state == JOB_RUNNABLE);
    EQ(b->wake_at, 0);
    EQ(jobtab_wake_expired(10000), 0);

    /* a waiter for a child is not touched by events or by expiry */
    d->state = JOB_BLOCKED;
    d->waiting_for = 99;
    d->wake_at = 0;
    ev_cause(a, 0);
    EQ(jobtab_wake_expired(1ULL << 60), 0);
    CHECK(d->state == JOB_BLOCKED);

    /* counting: every waiter wakes, the first to look takes the count */
    end_job(a);
    end_job(b);
    end_job(c);
    end_job(d);
    a = make(1);
    b = make(2);
    c = make(3);
    EQ(ev_open(a, "sem", EVENT_CREATE | EVENT_COUNTING), 0);
    EQ(ev_open(b, "sem", EVENT_COUNTING), 0);
    EQ(ev_open(c, "sem", EVENT_COUNTING), 0);
    EQ(try_wait(b, 0, 0), 0);
    EQ(try_wait(c, 0, 0), 0);
    ev_cause(a, 0);
    CHECK(b->state == JOB_RUNNABLE && c->state == JOB_RUNNABLE);
    EQ(try_wait(b, 0, 0), 1);                          /* b takes the one count */
    EQ(try_wait(c, 0, 0), 0);                          /* c goes back to waiting */
    CHECK(c->state == JOB_BLOCKED);
    ev_cause(a, 0);
    EQ(try_wait(c, 0, 0), 1);

    end_job(a);
    end_job(b);
    end_job(c);
    EQ(ev_in_use(), 0);
}

static void test_limits_and_cleanup(void)
{
    struct job *a = make(1), *b = make(2);
    char name[16];

    /* a job holds at most SYS_MAX_EVENTS handles */
    for (int i = 0; i < SYS_MAX_EVENTS; i++) {
        snprintf(name, sizeof name, "h%d", i);
        EQ(ev_open(a, name, EVENT_CREATE), i);
    }
    EQ(ev_open(a, "extra", EVENT_CREATE), E_NOHANDLE);
    EQ(ev_open(a, "h0", 0), E_NOHANDLE);                /* also for an existing one */
    EQ(ev_in_use(), SYS_MAX_EVENTS);
    EQ(ev_close(a, 3), 0);
    EQ(ev_in_use(), SYS_MAX_EVENTS - 1);               /* the last holder closed it: gone */
    EQ(ev_open(a, "h3", 0), E_NOENT);
    EQ(ev_open(a, "again", EVENT_CREATE), 3);          /* the freed handle is reused */

    /* the system holds at most MAX_EVENTS events */
    end_job(a);
    EQ(ev_in_use(), 0);
    a = make(1);
    int made = 0;

    for (int k = 0; k < MAX_EVENTS + 4; k++) {
        struct job *who = k % 2 == 0 ? a : b;

        snprintf(name, sizeof name, "m%d", k);
        int64_t r = ev_open(who, name, EVENT_CREATE);

        if (r >= 0) {
            made++;
        } else if (r == E_NOHANDLE) {
            continue;
        } else {
            EQ(r, E_NOMEM);
        }
    }
    CHECK(made <= MAX_EVENTS);
    EQ(ev_in_use(), made);
    CHECK(made == 2 * SYS_MAX_EVENTS || made == MAX_EVENTS);

    /* ending a job closes its handles; an event two jobs hold lives on */
    end_job(a);
    end_job(b);
    EQ(ev_in_use(), 0);
    a = make(1);
    b = make(2);
    ev_open(a, "shared", EVENT_CREATE);
    ev_open(b, "shared", 0);
    end_job(a);
    EQ(ev_in_use(), 1);
    ev_cause(b, 0);
    EQ(ev_probe(b, 0), 1);                              /* the state stayed */
    end_job(b);
    EQ(ev_in_use(), 0);
    a = make(1);
    EQ(ev_open(a, "shared", 0), E_NOENT);              /* gone with its last holder */
    ev_open(a, "shared", EVENT_CREATE);
    EQ(ev_probe(a, 0), 0);                              /* a new one starts clean */
    end_job(a);
}

/* ---- the random comparison ---- */

struct mev { int used, counting; long value; int refs; char name[8]; };
struct mjob { int handle[SYS_MAX_EVENTS]; };            /* index into model events, or -1 */

static uint64_t rng = 0x9e3779b97f4a7c15ULL;

static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

static void test_random(void)
{
    enum { JOBS = 3, NAMES = 6 };
    struct job *js[JOBS];
    struct mjob mj[JOBS];
    struct mev me[NAMES];
    int alive[JOBS];
    static const char *const names[NAMES] = { "a", "b", "A", "ab", "x y", "n" };

    memset(me, 0, sizeof me);
    for (int i = 0; i < JOBS; i++) {
        js[i] = make((uint32_t)(i + 1));
        alive[i] = 1;
        for (int k = 0; k < SYS_MAX_EVENTS; k++) {
            mj[i].handle[k] = -1;
        }
    }
    for (long step = 0; step < 300000; step++) {
        int w = (int)(rnd() % JOBS);
        unsigned op = rnd() % 100;
        uint64_t h = rnd() % (SYS_MAX_EVENTS + 2);

        if (!alive[w]) {
            js[w] = make((uint32_t)(w + 1));
            alive[w] = 1;
            for (int k = 0; k < SYS_MAX_EVENTS; k++) {
                mj[w].handle[k] = -1;
            }
        }
        struct job *j = js[w];
        int mh = h < SYS_MAX_EVENTS ? mj[w].handle[h] : -1;

        if (op < 25) { /* open */
            int n = (int)(rnd() % NAMES);
            int create = (int)(rnd() % 3 != 0), counting = (int)(rnd() % 2);
            uint64_t flags = (create ? EVENT_CREATE : 0) | (counting ? EVENT_COUNTING : 0);
            int64_t got = ev_open(j, names[n], flags);
            int64_t want;
            int slot = -1, ex = -1;

            for (int k = 0; k < NAMES; k++) {
                if (me[k].used && strcmp(me[k].name, names[n]) == 0) {
                    ex = k;
                }
            }
            for (int k = 0; k < SYS_MAX_EVENTS; k++) {
                if (mj[w].handle[k] < 0) {
                    slot = k;
                    break;
                }
            }
            if (ex >= 0 && me[ex].counting != counting) {
                want = E_INVAL;
            } else if (ex < 0 && !create) {
                want = E_NOENT;
            } else if (slot < 0) {
                want = E_NOHANDLE;
            } else {
                if (ex < 0) {
                    for (int k = 0; k < NAMES; k++) {
                        if (!me[k].used) {
                            ex = k;
                            break;
                        }
                    }
                    me[ex].used = 1;
                    me[ex].counting = counting;
                    me[ex].value = 0;
                    me[ex].refs = 0;
                    strcpy(me[ex].name, names[n]);
                }
                me[ex].refs++;
                mj[w].handle[slot] = ex;
                want = slot;
            }
            if (got != want) {
                printf("FAIL random step %ld: open %s flags %llu gave %lld, wanted %lld\n", step,
                       names[n], (unsigned long long)flags, (long long)got, (long long)want);
                failures++;
                exit(1);
            }
        } else if (op < 40) { /* close */
            int64_t got = ev_close(j, h);
            int64_t want = mh < 0 ? E_BADH : 0;

            if (mh >= 0) {
                mj[w].handle[h] = -1;
                if (--me[mh].refs == 0) {
                    me[mh].used = 0;
                }
            }
            EQ(got, want);
        } else if (op < 60) { /* cause */
            int64_t got = ev_cause(j, h);

            if (mh >= 0) {
                if (me[mh].counting) {
                    me[mh].value++;
                } else {
                    me[mh].value = 1;
                }
            }
            EQ(got, mh < 0 ? E_BADH : 0);
        } else if (op < 75) { /* wait (take) */
            uint32_t idx;
            int got = ev_take(j, h, &idx);
            int want;

            if (mh < 0) {
                want = E_BADH;
            } else if (me[mh].value == 0) {
                want = 0;
            } else {
                want = 1;
                if (me[mh].counting) {
                    me[mh].value--;
                }
            }
            EQ(got, want);
        } else if (op < 82) {
            int64_t got = ev_reset(j, h);

            if (mh >= 0) {
                me[mh].value = 0;
            }
            EQ(got, mh < 0 ? E_BADH : 0);
        } else if (op < 92) {
            EQ(ev_probe(j, h), mh < 0 ? E_BADH : me[mh].value);
        } else if (op < 94) { /* the job ends */
            end_job(j);
            alive[w] = 0;
            for (int k = 0; k < SYS_MAX_EVENTS; k++) {
                if (mj[w].handle[k] >= 0) {
                    if (--me[mj[w].handle[k]].refs == 0) {
                        me[mj[w].handle[k]].used = 0;
                    }
                    mj[w].handle[k] = -1;
                }
            }
        }
        unsigned used = 0;

        for (int k = 0; k < NAMES; k++) {
            used += me[k].used != 0;
        }
        if (ev_in_use() != used) {
            printf("FAIL random step %ld: %u events, model has %u\n", step, ev_in_use(), used);
            failures++;
            exit(1);
        }
        if (failures) {
            printf("(random step %ld)\n", step);
            exit(1);
        }
    }
    for (int i = 0; i < JOBS; i++) {
        if (alive[i]) {
            end_job(js[i]);
        }
    }
    EQ(ev_in_use(), 0);
}

int main(void)
{
    test_basic();
    test_normal();
    test_counting();
    test_waking();
    test_limits_and_cleanup();
    test_random();
    if (failures == 0) {
        printf("event host test: all checks passed\n");
        return 0;
    }
    printf("event host test: %d failure(s)\n", failures);
    return 1;
}
