#include "cpumap.h"

#include <stddef.h>

unsigned cpumap_build(uint64_t boot, const uint64_t *ids, unsigned n, uint64_t *out,
                      unsigned max, unsigned *skipped)
{
    unsigned count = 0;
    unsigned dropped = 0;

    out[count++] = boot;
    for (unsigned i = 0; i < n; i++) {
        int seen = 0;

        for (unsigned k = 0; k < count; k++) {
            if (out[k] == ids[i]) {
                seen = 1;
            }
        }
        if (seen) {
            continue;
        }
        if (count == max) {
            dropped++;
            continue;
        }
        out[count++] = ids[i];
    }
    if (skipped != NULL) {
        *skipped = dropped;
    }
    return count;
}
