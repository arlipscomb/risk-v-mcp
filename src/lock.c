/* Ticket lock; see lock.h. Only the C11/GCC atomic builtins are used, so the
 * same code is tested on the host with real threads. On RISC-V they become
 * amoadd and fences (the A extension). */

#include "lock.h"

static uint32_t stop_waiters;

int klock_claim_once(uint32_t *flag)
{
    uint32_t expected = 0;

    return __atomic_compare_exchange_n(flag, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}

void klock_stop_waiters(void)
{
    __atomic_store_n(&stop_waiters, 1, __ATOMIC_RELEASE);
}

void klock_acquire(struct klock *l, uint32_t me)
{
    if (__atomic_load_n(&l->owner, __ATOMIC_RELAXED) == me) {
        klock_fail("klock: taken twice by the same hart");
    }

    uint32_t ticket = __atomic_fetch_add(&l->next, 1, __ATOMIC_RELAXED);
    uint32_t spins = 0;

    /* The acquire load pairs with the release store in klock_release: all the
     * previous holder's writes are visible once our ticket is served. */
    while (__atomic_load_n(&l->serving, __ATOMIC_ACQUIRE) != ticket) {
        if (__atomic_load_n(&stop_waiters, __ATOMIC_RELAXED) != 0) {
            klock_halted(); /* the machine is being stopped (a panic on another hart) */
        }
        if (++spins >= KLOCK_SPIN_LIMIT) {
            klock_fail("klock: waited too long (the holder never released it)");
        }
    }
    __atomic_store_n(&l->owner, me, __ATOMIC_RELAXED);
}

void klock_release(struct klock *l, uint32_t me)
{
    if (__atomic_load_n(&l->owner, __ATOMIC_RELAXED) != me) {
        klock_fail("klock: released by a hart that does not hold it");
    }
    __atomic_store_n(&l->owner, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&l->serving, __atomic_load_n(&l->serving, __ATOMIC_RELAXED) + 1,
                     __ATOMIC_RELEASE);
}

int klock_held_by(const struct klock *l, uint32_t me)
{
    return __atomic_load_n(&l->owner, __ATOMIC_RELAXED) == me;
}
