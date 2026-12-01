/* Host test of the scheduler's decisions (src/sched.c), and of the way the harts
 * share them: threads stand in for harts, the real ticket lock stands for the kernel
 * lock, and a small job table with the same states as the kernel's. */

#define KLOCK_SPIN_LIMIT 400000000u

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lock.h"
#include "sched.h"

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

void klock_halted(void)
{
    printf("FAIL: klock_halted\n");
    exit(1);
}

void klock_fail(const char *msg)
{
    printf("FAIL: klock_fail: %s\n", msg);
    exit(1);
}

/* ---- sched_decide against a plain restatement of the rules ---- */

static enum sched_action reference(int have, unsigned cw, unsigned tw, unsigned run, unsigned blk, int main_hart)
{
    if (have) return SCHED_RUN;
    if (cw || tw || run) return SCHED_IDLE;
    if (blk) return SCHED_STOP_DEADLOCK;
    return main_hart ? SCHED_EXIT : SCHED_IDLE;
}

static void test_decide(void)
{
    for (int have = 0; have < 2; have++)
        for (unsigned cw = 0; cw < 3; cw++)
            for (unsigned tw = 0; tw < 3; tw++)
                for (unsigned run = 0; run < 3; run++)
                    for (unsigned blk = 0; blk < 3; blk++)
                        for (int m = 0; m < 2; m++) {
                            enum sched_action a = sched_decide(have, cw, tw, run, blk, m);

                            if (a != reference(have, cw, tw, run, blk, m)) {
                                printf("FAIL decide(%d,%u,%u,%u,%u,%d) = %d\n", have, cw, tw, run, blk, m, a);
                                failures++;
                            }
                        }
    /* the rules that matter, spelled out */
    CHECK(sched_decide(0, 0, 0, 1, 2, 1) == SCHED_IDLE);            /* a running job may wake them */
    CHECK(sched_decide(0, 0, 0, 0, 2, 1) == SCHED_STOP_DEADLOCK);
    CHECK(sched_decide(0, 0, 0, 0, 0, 1) == SCHED_EXIT);
    CHECK(sched_decide(0, 0, 0, 0, 0, 0) == SCHED_IDLE);            /* only the main hart returns */
    CHECK(sched_decide(0, 1, 0, 0, 3, 0) == SCHED_IDLE);            /* console waiters: wait for a key */
}

/* ---- who is stopped in a deadlock ---- */

static void check_victims(const uint8_t *kind, unsigned n, const uint8_t *want, unsigned want_n, int line)
{
    uint8_t got[8];
    unsigned c = sched_deadlock_victims(kind, n, got);

    if (c != want_n || memcmp(got, want, n) != 0) {
        printf("FAIL line %d: %u victims\n", line, c);
        failures++;
    }
}

static void test_victims(void)
{
    /* the shell waits for a child that waits for an event: only the child is stopped */
    { const uint8_t k[] = {SCHED_ON_OTHER, SCHED_NOT_BLOCKED, SCHED_ON_EVENT}, w[] = {0, 0, 1};
      check_victims(k, 3, w, 1, __LINE__); }
    /* several event waiters all go; the ones waiting for children stay */
    { const uint8_t k[] = {SCHED_ON_EVENT, SCHED_ON_OTHER, SCHED_ON_EVENT, SCHED_ON_OTHER}, w[] = {1, 0, 1, 0};
      check_victims(k, 4, w, 2, __LINE__); }
    /* nothing waits for an event, yet nothing can run: stop them all rather than hang */
    { const uint8_t k[] = {SCHED_ON_OTHER, SCHED_NOT_BLOCKED, SCHED_ON_OTHER}, w[] = {1, 0, 1};
      check_victims(k, 3, w, 2, __LINE__); }
    { const uint8_t k[] = {SCHED_NOT_BLOCKED, SCHED_NOT_BLOCKED}, w[] = {0, 0};
      check_victims(k, 2, w, 0, __LINE__); }
}

/* ---- sched_pick ---- */

static int slots[8];

static int is_set(void *ctx, int i) { (void)ctx; return slots[i] != 0; }

static void test_pick(void)
{
    memset(slots, 0, sizeof slots);
    CHECK(sched_pick(7, 8, is_set, NULL) == -1);
    slots[3] = 1;
    CHECK(sched_pick(7, 8, is_set, NULL) == 3);
    CHECK(sched_pick(3, 8, is_set, NULL) == 3); /* the only one: comes round to itself */
    slots[5] = 1;
    CHECK(sched_pick(3, 8, is_set, NULL) == 5);
    CHECK(sched_pick(5, 8, is_set, NULL) == 3); /* wraps */
    CHECK(sched_pick(-1, 8, is_set, NULL) == 3);
    slots[0] = 1;
    CHECK(sched_pick(5, 8, is_set, NULL) == 0);

    /* fairness: with every slot set, a full round visits each once */
    for (int i = 0; i < 8; i++) slots[i] = 1;
    int seen[8] = {0}, last = 7;
    for (int k = 0; k < 8; k++) {
        last = sched_pick(last, 8, is_set, NULL);
        seen[last]++;
    }
    for (int i = 0; i < 8; i++) CHECK(seen[i] == 1);
}

/* ---- sched_choose_kicks ---- */

static void test_kicks(void)
{
    struct sched_cpu c[4] = { {1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 1, 0} };
    unsigned out[4];

    CHECK(sched_choose_kicks(c, 4, 0, 4, out) == 2 && out[0] == 1 && out[1] == 3); /* 2 already kicked */
    CHECK(sched_choose_kicks(c, 4, 0, 1, out) == 1 && out[0] == 1);
    CHECK(sched_choose_kicks(c, 4, 1, 4, out) == 1 && out[0] == 3);               /* not oneself */
    CHECK(sched_choose_kicks(c, 4, 0, 0, out) == 0);
    c[1].active = 0;
    CHECK(sched_choose_kicks(c, 4, 0, 4, out) == 1 && out[0] == 3);               /* not yet running */
    c[3].idle = 0;
    CHECK(sched_choose_kicks(c, 4, 0, 4, out) == 0);                              /* busy ones are left alone */
}

/* ---- harts sharing the scheduler ---- */

#define HARTS 4
#define NJOBS 6
#define RUNS  40 /* each worker job is run this many times (time slices) */

enum { FREE_, RUNNABLE_, RUNNING_, BLOCKED_, DONE_, STOPPED_ };

static struct klock big = KLOCK_INIT;
static int state[NJOBS];
static int runs_left[NJOBS];
static int last_picked = NJOBS - 1;
static int total_runs[NJOBS];
static atomic_int on_hart[NJOBS];   /* hart currently inside the job, -1 if none */
static atomic_int overlap;          /* two harts inside one job at once */
static int deadlock_stops;
static int stopped_while_running;   /* a job was stopped as deadlocked while another was running */
static atomic_int all_done;
static int idle_waits;

static int runnable_slot(void *ctx, int i) { (void)ctx; return state[i] == RUNNABLE_; }

static unsigned count_state(int s)
{
    unsigned n = 0;

    for (int i = 0; i < NJOBS; i++) {
        n += state[i] == s;
    }
    return n;
}

/* Job 5 waits for job 4: it is BLOCKED until job 4's last run wakes it. */
#define WAITER (NJOBS - 1)
#define WAKER  (NJOBS - 2)

static void *hart_main(void *arg)
{
    int me = (int)(intptr_t)arg;
    int main_hart = me == 0;

    klock_acquire(&big, (uint32_t)me + 1);
    for (;;) {
        int j = sched_pick(last_picked, NJOBS, runnable_slot, NULL);
        unsigned running = count_state(RUNNING_);
        enum sched_action a =
            sched_decide(j >= 0, 0, 0, running, count_state(BLOCKED_), main_hart);

        if (a == SCHED_EXIT) {
            atomic_store(&all_done, 1);
            break;
        }
        if (a == SCHED_IDLE) {
            if (atomic_load(&all_done)) {
                break;
            }
            idle_waits++;
            klock_release(&big, (uint32_t)me + 1);
            usleep(20);
            klock_acquire(&big, (uint32_t)me + 1);
            continue;
        }
        if (a == SCHED_STOP_DEADLOCK) {
            for (int i = 0; i < NJOBS; i++) {
                if (state[i] == BLOCKED_) {
                    deadlock_stops++;
                    if (count_state(RUNNING_) != 0) {
                        stopped_while_running++;
                    }
                    state[i] = STOPPED_;
                }
            }
            continue;
        }

        last_picked = j;
        state[j] = RUNNING_;
        klock_release(&big, (uint32_t)me + 1);

        /* "user mode": the job runs on this hart, outside the lock */
        if (atomic_exchange(&on_hart[j], me) != -1) {
            atomic_store(&overlap, 1);
        }
        usleep(100 + (unsigned)(rand() % 200));
        atomic_store(&on_hart[j], -1);

        klock_acquire(&big, (uint32_t)me + 1);
        total_runs[j]++;
        if (--runs_left[j] > 0) {
            state[j] = RUNNABLE_;
        } else {
            state[j] = DONE_;
            if (j == WAKER && state[WAITER] == BLOCKED_) {
                state[WAITER] = RUNNABLE_; /* the waker's last act */
            }
        }
    }
    klock_release(&big, (uint32_t)me + 1);
    return NULL;
}

static void run_harts(void)
{
    pthread_t t[HARTS];

    atomic_store(&all_done, 0);
    for (int i = 0; i < NJOBS; i++) {
        atomic_store(&on_hart[i], -1);
    }
    for (intptr_t i = 0; i < HARTS; i++) {
        pthread_create(&t[i], NULL, hart_main, (void *)i);
    }
    for (int i = 0; i < HARTS; i++) {
        pthread_join(t[i], NULL);
    }
}

static void test_harts(int with_waiter)
{
    memset(total_runs, 0, sizeof total_runs);
    deadlock_stops = stopped_while_running = idle_waits = 0;
    atomic_store(&overlap, 0);
    last_picked = NJOBS - 1;
    for (int i = 0; i < NJOBS; i++) {
        state[i] = RUNNABLE_;
        runs_left[i] = RUNS;
    }
    if (with_waiter) {
        state[WAITER] = BLOCKED_;
        runs_left[WAITER] = 3;
        runs_left[WAKER] = RUNS;
    }
    run_harts();

    CHECK(!atomic_load(&overlap));              /* no job ran on two harts at once */
    for (int i = 0; i < NJOBS; i++) {
        CHECK(state[i] == DONE_);               /* every job finished ... */
        CHECK(total_runs[i] == (i == WAITER && with_waiter ? 3 : RUNS)); /* ... after exactly its runs */
    }
    CHECK(deadlock_stops == 0);                 /* the waiter was woken, never stopped */
    CHECK(stopped_while_running == 0);
}

/* A blocked job nobody will wake is stopped, once, and the system still ends. */
static void test_real_deadlock(void)
{
    memset(total_runs, 0, sizeof total_runs);
    deadlock_stops = stopped_while_running = 0;
    atomic_store(&overlap, 0);
    last_picked = NJOBS - 1;
    for (int i = 0; i < NJOBS; i++) {
        state[i] = DONE_;
        runs_left[i] = 0;
    }
    state[1] = RUNNABLE_;
    runs_left[1] = 5;
    state[2] = BLOCKED_;
    state[3] = BLOCKED_;
    run_harts();
    CHECK(total_runs[1] == 5);
    CHECK(deadlock_stops == 2);
    CHECK(stopped_while_running == 0);          /* only after job 1 was finished */
    CHECK(state[2] == STOPPED_ && state[3] == STOPPED_);
}

int main(void)
{
    test_decide();
    test_victims();
    test_pick();
    test_kicks();
    for (int round = 0; round < 3; round++) {
        test_harts(0);
        test_harts(1);
        test_real_deadlock();
    }
    if (failures == 0) {
        printf("scheduler host test: all checks passed\n");
        return 0;
    }
    printf("scheduler host test: %d failure(s)\n", failures);
    return 1;
}
