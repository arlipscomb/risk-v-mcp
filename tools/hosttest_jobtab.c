/* Host-side check of jobtab.c: parents, children, exit, wait (not part of the
 * kernel). The real scheduler adds context switching on top of this; the part
 * that is easy to get wrong, who is freed when and who is woken, is here. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "jobtab.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static struct job *make(uint32_t id, enum job_state state, uint32_t parent)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        if (job_table[i].state == JOB_FREE) {
            memset(&job_table[i], 0, sizeof job_table[i]);
            job_table[i].id = id;
            job_table[i].state = state;
            job_table[i].parent = parent;
            return &job_table[i];
        }
    }
    printf("test harness: table full\n");
    return NULL;
}

static void clear(void)
{
    memset(job_table, 0, sizeof job_table);
}

static int used(void)
{
    int n = 0;

    for (int i = 0; i < MAX_JOBS; i++) {
        n += job_table[i].state != JOB_FREE;
    }
    return n;
}

int main(void)
{
    int64_t code = 12345;

    /* find */
    clear();
    struct job *a = make(7, JOB_RUNNABLE, 0);
    CHECK(jobtab_find(7) == a);
    CHECK(jobtab_find(0) == NULL);
    CHECK(jobtab_find(8) == NULL);
    a->state = JOB_FREE; /* a freed slot keeps its old id, but must not be found */
    CHECK(jobtab_find(7) == NULL);

    /* a job with no parent is freed when it exits */
    clear();
    a = make(1, JOB_ZOMBIE, 0);
    jobtab_exited(a);
    CHECK(a->state == JOB_FREE && used() == 0);

    /* a child whose parent is alive is kept, with its code, until collected */
    clear();
    struct job *p = make(1, JOB_RUNNING, 0);
    struct job *c = make(2, JOB_ZOMBIE, 1);
    c->exit_code = -1;
    jobtab_exited(c);
    CHECK(c->state == JOB_EXITED && p->state == JOB_RUNNING && used() == 2);
    CHECK(jobtab_collect(p, 2, &code) == 0 && code == -1);
    CHECK(c->state == JOB_FREE && used() == 1);
    CHECK(jobtab_collect(p, 2, &code) == -1); /* only once */

    /* wait before the child exits: block, and be woken when it does */
    clear();
    p = make(1, JOB_RUNNING, 0);
    c = make(2, JOB_RUNNABLE, 1);
    CHECK(jobtab_collect(p, 2, &code) == 1);
    CHECK(p->state == JOB_BLOCKED && p->waiting_for == 2);
    c->state = JOB_ZOMBIE;
    c->exit_code = 42;
    jobtab_exited(c);
    CHECK(p->state == JOB_RUNNABLE && c->state == JOB_EXITED);
    CHECK(jobtab_collect(p, 2, &code) == 0 && code == 42);
    CHECK(c->state == JOB_FREE);

    /* a parent waiting for one child is not woken by another */
    clear();
    p = make(1, JOB_RUNNING, 0);
    struct job *c2 = make(3, JOB_RUNNABLE, 1);
    c = make(2, JOB_RUNNABLE, 1);
    CHECK(jobtab_collect(p, 2, &code) == 1 && p->state == JOB_BLOCKED);
    c2->state = JOB_ZOMBIE;
    jobtab_exited(c2);
    CHECK(p->state == JOB_BLOCKED && c2->state == JOB_EXITED);
    c->state = JOB_ZOMBIE;
    jobtab_exited(c);
    CHECK(p->state == JOB_RUNNABLE);

    /* only a parent may wait, and not for itself or a stranger */
    clear();
    p = make(1, JOB_RUNNING, 0);
    c = make(2, JOB_RUNNABLE, 1);
    struct job *g = make(3, JOB_RUNNABLE, 2); /* grandchild of p */
    struct job *s = make(4, JOB_RUNNABLE, 0); /* unrelated */
    CHECK(jobtab_collect(p, 3, &code) == -1); /* grandchild */
    CHECK(jobtab_collect(p, 4, &code) == -1); /* stranger */
    CHECK(jobtab_collect(c, 1, &code) == -1); /* a child cannot wait for its parent */
    CHECK(jobtab_collect(p, 1, &code) == -1); /* itself */
    CHECK(jobtab_collect(p, 0, &code) == -1);
    CHECK(jobtab_collect(p, 99, &code) == -1);
    CHECK(p->state == JOB_RUNNING && c->state == JOB_RUNNABLE);
    (void)g;
    (void)s;

    /* a parent that ends orphans its running children, and the orphans are
     * freed when they exit */
    clear();
    p = make(1, JOB_ZOMBIE, 0);
    c = make(2, JOB_RUNNABLE, 1);
    jobtab_exited(p);
    CHECK(p->state == JOB_FREE && c->parent == 0 && c->state == JOB_RUNNABLE);
    c->state = JOB_ZOMBIE;
    jobtab_exited(c);
    CHECK(c->state == JOB_FREE && used() == 0);

    /* a parent that ends frees children that had already exited */
    clear();
    p = make(1, JOB_ZOMBIE, 0);
    c = make(2, JOB_EXITED, 1);
    c2 = make(3, JOB_BLOCKED, 1);
    jobtab_exited(p);
    CHECK(c->state == JOB_FREE && c2->state == JOB_BLOCKED && c2->parent == 0);

    /* a chain: grandparent waits for the parent, which ends with a child running */
    clear();
    g = make(1, JOB_RUNNING, 0);
    p = make(2, JOB_RUNNABLE, 1);
    c = make(3, JOB_RUNNABLE, 2);
    CHECK(jobtab_collect(g, 2, &code) == 1 && g->state == JOB_BLOCKED);
    p->state = JOB_ZOMBIE;
    p->exit_code = 5;
    jobtab_exited(p);
    CHECK(g->state == JOB_RUNNABLE && p->state == JOB_EXITED && c->parent == 0);
    CHECK(jobtab_collect(g, 2, &code) == 0 && code == 5);
    c->state = JOB_ZOMBIE;
    jobtab_exited(c);
    CHECK(c->state == JOB_FREE && used() == 1);

    /* a full table: exited children keep their slots until collected */
    clear();
    p = make(1, JOB_RUNNING, 0);
    for (uint32_t i = 2; i <= MAX_JOBS; i++) {
        c = make(i, JOB_EXITED, 1);
        CHECK(c != NULL);
    }
    CHECK(used() == MAX_JOBS);
    for (uint32_t i = 2; i <= MAX_JOBS; i++) {
        CHECK(jobtab_collect(p, i, &code) == 0);
    }
    CHECK(used() == 1);

    /* waiting for the console: separate from waiting for a child */
    clear();
    p = make(1, JOB_RUNNING, 0);
    c = make(2, JOB_RUNNING, 1);
    c2 = make(3, JOB_RUNNABLE, 1);
    CHECK(jobtab_console_waiters() == 0);
    CHECK(jobtab_wake_console() == 0);
    jobtab_block_console(c);
    CHECK(c->state == JOB_BLOCKED && c->waiting_for == WAIT_CONSOLE);
    CHECK(jobtab_console_waiters() == 1);
    CHECK(jobtab_collect(p, 2, &code) == 1);                 /* p waits for child 2... */
    CHECK(p->state == JOB_BLOCKED && p->waiting_for == 2);
    CHECK(jobtab_console_waiters() == 1);                    /* ...which is not console waiting */
    jobtab_block_console(c2);
    CHECK(jobtab_console_waiters() == 2);
    CHECK(jobtab_wake_console() == 2);                       /* wakes both, not the one waiting for a child */
    CHECK(c->state == JOB_RUNNABLE && c2->state == JOB_RUNNABLE && p->state == JOB_BLOCKED);
    CHECK(jobtab_console_waiters() == 0);
    c->state = JOB_ZOMBIE;
    jobtab_exited(c);                                        /* the child ending still wakes the parent */
    CHECK(p->state == JOB_RUNNABLE);

    if (failures == 0) {
        printf("job table host test: all checks passed\n");
        return 0;
    }
    printf("job table host test: %d failure(s)\n", failures);
    return 1;
}
