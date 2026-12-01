/* Host test for cpumap_build: which harts are used, in which order. */

#include <stdio.h>
#include <string.h>

#include "cpumap.h"

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static void run(uint64_t boot, const uint64_t *ids, unsigned n, unsigned max,
                const uint64_t *want, unsigned want_n, unsigned want_skipped, int line)
{
    uint64_t out[16];
    unsigned skipped = 99;
    unsigned got = cpumap_build(boot, ids, n, out, max, &skipped);

    if (got != want_n || memcmp(out, want, want_n * sizeof out[0]) != 0 || skipped != want_skipped) {
        printf("FAIL line %d: got %u harts (skipped %u):", line, got, skipped);
        for (unsigned i = 0; i < got; i++) {
            printf(" %llu", (unsigned long long)out[i]);
        }
        printf("\n");
        failures++;
    }
}

#define RUN(boot, ids, max, want, skipped) \
    run((boot), (ids), sizeof(ids) / sizeof((ids)[0]), (max), (want), sizeof(want) / sizeof((want)[0]), (skipped), __LINE__)

int main(void)
{
    { const uint64_t ids[] = {0, 1, 2, 3}, want[] = {0, 1, 2, 3}; RUN(0, ids, 8, want, 0); }
    /* the boot hart is first even when it is not first in the tree */
    { const uint64_t ids[] = {0, 1, 2, 3}, want[] = {2, 0, 1, 3}; RUN(2, ids, 8, want, 0); }
    /* hart ids that are not 0..n-1 */
    { const uint64_t ids[] = {5, 6, 7}, want[] = {6, 5, 7}; RUN(6, ids, 8, want, 0); }
    /* the boot hart is not listed at all: still used, still first */
    { const uint64_t ids[] = {1, 2}, want[] = {0, 1, 2}; RUN(0, ids, 8, want, 0); }
    /* a duplicate entry counts once */
    { const uint64_t ids[] = {0, 1, 1, 2, 0}, want[] = {0, 1, 2}; RUN(0, ids, 8, want, 0); }
    /* more harts than the limit: the first ones are used, the rest counted */
    { const uint64_t ids[] = {0, 1, 2, 3, 4, 5}, want[] = {0, 1, 2}; RUN(0, ids, 3, want, 3); }
    /* the boot hart always fits, even when it is listed last */
    { const uint64_t ids[] = {0, 1, 2, 3, 4}, want[] = {4, 0, 1}; RUN(4, ids, 3, want, 2); }
    /* a limit of one: only the boot hart */
    { const uint64_t ids[] = {0, 1}, want[] = {0}; RUN(0, ids, 1, want, 1); }
    /* no cpu nodes */
    { const uint64_t want[] = {3}; run(3, NULL, 0, 4, want, 1, 0, __LINE__); }

    if (failures == 0) {
        printf("cpu map host test: all checks passed\n");
        return 0;
    }
    printf("cpu map host test: %d failure(s)\n", failures);
    return 1;
}
