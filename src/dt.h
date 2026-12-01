#ifndef DT_H
#define DT_H

#include <stdint.h>

/* Platform facts read from the device tree that OpenSBI passes to the
 * kernel. Call dt_init() first; everything else reads what it recorded. */

struct dt_range {
    uint64_t base;
    uint64_t size;
};

/* A device node that has both "compatible" and "reg". name and compatible
 * point into the device tree blob. Only the first reg entry is recorded. */
struct dt_device {
    const char *name;
    const char *compatible; /* NUL-separated string list */
    uint32_t compat_len;
    uint64_t base;
    uint64_t size;
    uint32_t irq;         /* first cell of "interrupts", or 0 */
    const void *irq_ext;  /* raw "interrupts-extended" (big-endian cells), or NULL */
    uint32_t irq_ext_len;
};

/* Parse the blob at physical address dtb. Panics if it is invalid or lacks
 * RAM covering the kernel image or a timebase frequency. */
void dt_init(uint64_t dtb);

uint64_t dt_blob_addr(void);
uint64_t dt_blob_size(void);

/* The RAM region that contains the kernel image. */
uint64_t dt_ram_base(void);
uint64_t dt_ram_size(void);
uint64_t dt_ram_end(void);

/* Timer frequency: ticks per second of the "time" CSR. */
uint64_t dt_timebase_hz(void);

/* Ranges that must not be handed out as free memory: the blob itself, the
 * header's reservation block, and /reserved-memory children (OpenSBI lists
 * its own region there). */
unsigned dt_reserved_count(void);
struct dt_range dt_reserved(unsigned index);

/* The cpu nodes: how many (at most 16), and the hart id of each, in tree
 * order. dt_cpu_hartid returns (uint64_t)-1 for an index out of range. */
unsigned dt_cpu_count(void);
uint64_t dt_cpu_hartid(unsigned index);

/* The PLIC context that delivers supervisor external interrupts to this hart:
 * the index of the entry in the PLIC's "interrupts-extended" that names the
 * hart's interrupt controller and interrupt 9. -1 if the tree does not say. */
int64_t dt_plic_context(const struct dt_device *plic, uint64_t hartid);

/* The nth (from 0) device whose compatible list contains compat, or NULL. */
const struct dt_device *dt_find_compatible(const char *compat, unsigned nth);

#endif /* DT_H */
