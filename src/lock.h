#ifndef LOCK_H
#define LOCK_H

#include <stdint.h>

/* A ticket lock: harts take a number and are served in order, so none starves.
 * It records who holds it, so that misuse (taking it twice, releasing it
 * without holding it) is caught instead of corrupting it.
 *
 * "me" names the holder: any non-zero number; the kernel uses hart index + 1.
 *
 * The lock is not tied to a context but to a hart: the code running on that
 * hart may switch kernel stacks (a job that traps, the scheduler that runs it)
 * and the hart still holds the lock. See cpu.h for how the kernel uses it. */
struct klock {
    uint32_t next;    /* next ticket to hand out */
    uint32_t serving; /* ticket being served: the holder's */
    uint32_t owner;   /* "me" of the holder, 0 when free */
};

#define KLOCK_INIT { 0, 0, 0 }

/* After this many turns of waiting, the lock is assumed stuck. */
#ifndef KLOCK_SPIN_LIMIT
#define KLOCK_SPIN_LIMIT (1u << 30)
#endif

void klock_acquire(struct klock *l, uint32_t me);
void klock_release(struct klock *l, uint32_t me);
int klock_held_by(const struct klock *l, uint32_t me);

/* Stopping the machine. klock_claim_once lets exactly one of several callers
 * through (the hart that panics first): it returns 1 to the first caller of a given
 * flag and 0 to every later one. klock_stop_waiters makes every hart that is waiting
 * for a lock, now or later, call klock_halted instead of waiting on. */
int klock_claim_once(uint32_t *flag);
void klock_stop_waiters(void);
void klock_halted(void) __attribute__((noreturn)); /* provided by the user of this file */

/* Called for a misuse or a stuck lock; does not return. The kernel panics;
 * the host test records the message. Provided by the user of this file. */
void klock_fail(const char *msg) __attribute__((noreturn));

#endif /* LOCK_H */
