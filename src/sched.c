#include "sched.h"

enum sched_action sched_decide(int have_job, unsigned console_waiters, unsigned timed_waiters,
                               unsigned running, unsigned blocked, int main_hart)
{
    if (have_job) {
        return SCHED_RUN;
    }
    if (console_waiters > 0 || timed_waiters > 0) {
        return SCHED_IDLE; /* a key or the clock will wake someone */
    }
    if (running > 0) {
        return SCHED_IDLE; /* a job on another hart may still wake the blocked ones */
    }
    if (blocked > 0) {
        return SCHED_STOP_DEADLOCK;
    }
    return main_hart ? SCHED_EXIT : SCHED_IDLE;
}

int sched_pick(int last, int n, int (*runnable)(void *ctx, int index), void *ctx)
{
    for (int k = 1; k <= n; k++) {
        int index = (int)(((unsigned)(last + k)) % (unsigned)n);

        if (runnable(ctx, index)) {
            return index;
        }
    }
    return -1;
}

unsigned sched_choose_kicks(const struct sched_cpu *c, unsigned n, unsigned self,
                            unsigned wanted, unsigned *out)
{
    unsigned count = 0;

    for (unsigned i = 0; i < n && count < wanted; i++) {
        if (i != self && c[i].active && c[i].idle && !c[i].kicked) {
            out[count++] = i;
        }
    }
    return count;
}

unsigned sched_deadlock_victims(const uint8_t *kind, unsigned n, uint8_t *victim)
{
    unsigned events = 0;
    unsigned count = 0;

    for (unsigned i = 0; i < n; i++) {
        events += kind[i] == SCHED_ON_EVENT;
    }
    for (unsigned i = 0; i < n; i++) {
        victim[i] = events > 0 ? kind[i] == SCHED_ON_EVENT : kind[i] != SCHED_NOT_BLOCKED;
        count += victim[i];
    }
    return count;
}
