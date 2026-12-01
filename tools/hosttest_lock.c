/* Host test for the ticket lock (src/lock.c) with real threads.
 * Built twice by the Makefile: with ASan/UBSan, and with ThreadSanitizer, which
 * checks that the lock really orders the plain (non-atomic) data it guards. */

#define KLOCK_SPIN_LIMIT 20000000u /* small enough to end the stuck-lock case soon, large enough
                                      that a descheduled holder is not mistaken for a stuck one */

#include <pthread.h>
#include <stdatomic.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lock.h"

static int failures;

#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            printf("FAIL line %d: %s\n", __LINE__, #c);                \
            failures++;                                                \
        }                                                              \
    } while (0)

static int fail_pipe_halt = -1;

/* klock_halted: a waiter told to stop, see test_stop. */
void klock_halted(void)
{
    if (fail_pipe_halt >= 0) {
        (void)!write(fail_pipe_halt, "halted", 6);
        _exit(43);
    }
    printf("FAIL: unexpected klock_halted\n");
    exit(1);
}

/* klock_fail never returns, so each case that is meant to end in it runs in a
 * forked child: the child reports the message through a pipe and exits. (This
 * avoids longjmp, which ThreadSanitizer's interceptors do not always follow.) */
static int fail_pipe = -1;

void klock_fail(const char *msg)
{
    if (fail_pipe < 0) {
        printf("FAIL: unexpected klock_fail: %s\n", msg);
        exit(1);
    }
    (void)!write(fail_pipe, msg, strlen(msg));
    _exit(42);
}

/* Run fn(arg) in a child; return the klock_fail message it ended with, or NULL
 * if it returned normally. */
static const char *fails(void (*fn)(void *), void *arg)
{
    static char msg[128];
    int fds[2];

    if (pipe(fds) != 0) {
        perror("pipe");
        exit(1);
    }
    fflush(stdout);

    pid_t pid = fork();

    if (pid == 0) {
        close(fds[0]);
        fail_pipe = fds[1];
        fn(arg);
        _exit(0);
    }
    close(fds[1]);

    ssize_t n = read(fds[0], msg, sizeof msg - 1);
    int status = 0;

    close(fds[0]);
    waitpid(pid, &status, 0);
    if (n <= 0) {
        return NULL;
    }
    msg[n] = '\0';
    return msg;
}

static struct klock misuse_lock = KLOCK_INIT;

static void twice(void *a) { (void)a; klock_acquire(&misuse_lock, 1); klock_acquire(&misuse_lock, 1); }
static void release_free(void *a) { (void)a; klock_release(&misuse_lock, 1); }
static void release_other(void *a) { (void)a; klock_acquire(&misuse_lock, 1); klock_release(&misuse_lock, 2); }

static void test_single(void)
{
    struct klock l = KLOCK_INIT;

    CHECK(!klock_held_by(&l, 1));
    klock_acquire(&l, 1);
    CHECK(klock_held_by(&l, 1));
    CHECK(!klock_held_by(&l, 2));
    klock_release(&l, 1);
    CHECK(!klock_held_by(&l, 1));
    for (int i = 0; i < 1000; i++) { /* many rounds: tickets keep counting */
        klock_acquire(&l, 3);
        klock_release(&l, 3);
    }
    CHECK(l.next == l.serving);
}

static void test_misuse(void)
{
    const char *m;

    memset(&misuse_lock, 0, sizeof misuse_lock);
    m = fails(twice, NULL);
    CHECK(m != NULL && strstr(m, "twice") != NULL);

    memset(&misuse_lock, 0, sizeof misuse_lock);
    m = fails(release_free, NULL);
    CHECK(m != NULL && strstr(m, "does not hold") != NULL);

    memset(&misuse_lock, 0, sizeof misuse_lock);
    m = fails(release_other, NULL);
    CHECK(m != NULL && strstr(m, "does not hold") != NULL);
}

/* ---- mutual exclusion: plain increments of shared data ---- */

#define THREADS 4
#define ROUNDS  3000 /* a ticket lock with more threads than cores is slow: keep it short */

static struct klock lock = KLOCK_INIT;
static long counter;          /* plain: only the lock keeps this correct */
static long pair_a, pair_b;   /* must always be equal when seen under the lock */
static int bad_pair;

static void *worker(void *arg)
{
    uint32_t me = (uint32_t)(uintptr_t)arg;

    for (int i = 0; i < ROUNDS; i++) {
        klock_acquire(&lock, me);
        if (!klock_held_by(&lock, me)) {
            bad_pair = 1;
        }
        if (pair_a != pair_b) {
            bad_pair = 1;
        }
        counter++;
        pair_a++;
        pair_b++;
        klock_release(&lock, me);
    }
    return NULL;
}

static void test_exclusion(void)
{
    pthread_t t[THREADS];

    for (uintptr_t i = 0; i < THREADS; i++) {
        pthread_create(&t[i], NULL, worker, (void *)(i + 1));
    }
    for (int i = 0; i < THREADS; i++) {
        pthread_join(t[i], NULL);
    }
    CHECK(counter == (long)THREADS * ROUNDS);
    CHECK(pair_a == pair_b && pair_a == counter);
    CHECK(!bad_pair);
    CHECK(lock.owner == 0 && lock.next == lock.serving);
}

/* ---- fairness: served in the order of arrival ---- */

static struct klock fair = KLOCK_INIT;
static int order[3];
static int order_n;

static void *queued(void *arg)
{
    int id = (int)(uintptr_t)arg;

    klock_acquire(&fair, (uint32_t)id + 10);
    order[order_n++] = id;
    klock_release(&fair, (uint32_t)id + 10);
    return NULL;
}

static void test_fair(void)
{
    pthread_t t[3];

    klock_acquire(&fair, 1);
    for (uintptr_t i = 0; i < 3; i++) {
        pthread_create(&t[i], NULL, queued, (void *)i);
        /* wait until thread i has its ticket before starting the next one */
        while (__atomic_load_n(&fair.next, __ATOMIC_ACQUIRE) != i + 2) {
            usleep(100);
        }
    }
    klock_release(&fair, 1);
    for (int i = 0; i < 3; i++) {
        pthread_join(t[i], NULL);
    }
    CHECK(order_n == 3 && order[0] == 0 && order[1] == 1 && order[2] == 2);
}

/* ---- a lock that is never released is reported, not waited for forever ---- */

static struct klock stuck = KLOCK_INIT;

/* Hold the lock as hart 1 and wait for it as hart 2: it can never be served. */
static void do_stuck(void *a)
{
    (void)a;
    klock_acquire(&stuck, 1);
    klock_acquire(&stuck, 2);
}

static void test_stuck(void)
{
    const char *m = fails(do_stuck, NULL);

    CHECK(m != NULL && strstr(m, "waited too long") != NULL);
}

/* ---- exactly one hart gets to panic first ---- */

static uint32_t panic_flag;
static atomic_int winners;

static void *claimer(void *a)
{
    (void)a;
    if (klock_claim_once(&panic_flag)) {
        atomic_fetch_add(&winners, 1);
    }
    return NULL;
}

static void test_claim_once(void)
{
    for (int round = 0; round < 200; round++) {
        pthread_t t[THREADS];

        panic_flag = 0;
        atomic_store(&winners, 0);
        for (int i = 0; i < THREADS; i++) {
            pthread_create(&t[i], NULL, claimer, NULL);
        }
        for (int i = 0; i < THREADS; i++) {
            pthread_join(t[i], NULL);
        }
        CHECK(atomic_load(&winners) == 1);
    }
    CHECK(!klock_claim_once(&panic_flag)); /* and it stays claimed */
}

/* ---- a hart waiting for a lock stops when the machine is being stopped ---- */

static struct klock stop_lock = KLOCK_INIT;

static void wait_for_held_lock(void *a)
{
    (void)a;
    klock_acquire(&stop_lock, 1);  /* held, and never released */
    klock_stop_waiters();
    klock_acquire(&stop_lock, 2);  /* would wait for ever: must call klock_halted instead */
}

static void test_stop(void)
{
    int fds[2];
    char buf[16] = "";

    if (pipe(fds) != 0) {
        exit(1);
    }
    fflush(stdout);

    pid_t pid = fork();

    if (pid == 0) {
        close(fds[0]);
        fail_pipe_halt = fds[1];
        wait_for_held_lock(NULL);
        _exit(0);
    }
    close(fds[1]);

    ssize_t n = read(fds[0], buf, sizeof buf - 1);
    int status = 0;

    waitpid(pid, &status, 0);
    close(fds[0]);
    CHECK(n == 6 && strcmp(buf, "halted") == 0);
}

int main(void)
{
    test_single();
    test_misuse();
    test_exclusion();
    test_fair();
    test_stuck();
    test_claim_once();
    test_stop();
    if (failures == 0) {
        printf("lock host test: all checks passed\n");
        return 0;
    }
    printf("lock host test: %d failure(s)\n", failures);
    return 1;
}
