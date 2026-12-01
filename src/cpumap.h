#ifndef CPUMAP_H
#define CPUMAP_H

#include <stdint.h>

/* Decide which harts the kernel uses and in which order: the hart that booted
 * is always entry 0, the others follow in the order the device tree lists them.
 * Hart ids are firmware's numbers; they need not start at 0 or be consecutive,
 * and the boot hart need not be the first listed (or listed at all).
 *
 * ids[0..n) are the device tree's cpu hart ids. Writes at most max ids to out
 * (max >= 1) and returns how many. A duplicate id is ignored. *skipped, if not
 * NULL, receives how many listed harts did not fit. */
unsigned cpumap_build(uint64_t boot, const uint64_t *ids, unsigned n, uint64_t *out,
                      unsigned max, unsigned *skipped);

#endif /* CPUMAP_H */
