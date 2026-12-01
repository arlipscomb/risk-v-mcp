#ifndef FDT_H
#define FDT_H

#include <stddef.h>
#include <stdint.h>

/* Low-level reader for flattened device tree (FDT) blobs. Nothing here
 * allocates or copies; pointers returned point into the blob. */

struct fdt {
    const uint8_t *base;
    uint32_t total_size;
    uint32_t off_struct;
    uint32_t size_struct;
    uint32_t off_strings;
    uint32_t size_strings;
    uint32_t off_rsvmap;
};

enum fdt_event {
    FDT_EV_BEGIN_NODE, /* name = node name (e.g. "serial@10000000") */
    FDT_EV_END_NODE,   /* all of the node's properties and children seen */
    FDT_EV_PROP        /* name = property name, value/len = raw big-endian data */
};

/* depth is 0 for the root node, 1 for its children, and so on. A property
 * event carries the depth of the node it belongs to. */
typedef void (*fdt_visitor)(void *ctx, enum fdt_event event, int depth,
                            const char *name, const void *value,
                            uint32_t len);

/* Check the header and section bounds. Returns 0, or -1 if the blob is not
 * a usable version 17 FDT. */
int fdt_open(struct fdt *fdt, const void *blob);

/* Visit every node and property in order. Returns 0, or -1 if the structure
 * block is malformed. */
int fdt_walk(const struct fdt *fdt, fdt_visitor visit, void *ctx);

/* The index-th memory reservation block entry. Returns 0, or -1 once past
 * the last entry. */
int fdt_rsvmap(const struct fdt *fdt, unsigned index, uint64_t *base,
               uint64_t *size);

uint32_t fdt_read32(const void *p);
uint64_t fdt_read64(const void *p);

int fdt_streq(const char *a, const char *b);
int fdt_strstarts(const char *s, const char *prefix);

/* True if the NUL-separated string list (such as "compatible") contains str. */
int fdt_stringlist_contains(const void *value, uint32_t len, const char *str);

#endif /* FDT_H */
