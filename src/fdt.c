/* Flattened device tree reader. All multi-byte values in an FDT are
 * big-endian and only guaranteed 4-byte aligned, so everything is read a
 * byte at a time. */

#include "fdt.h"

#define FDT_MAGIC      0xd00dfeedU
#define FDT_HEADER_LEN 40U

#define FDT_BEGIN_NODE 1U
#define FDT_END_NODE   2U
#define FDT_PROP       3U
#define FDT_NOP        4U
#define FDT_END        9U

uint32_t fdt_read32(const void *p)
{
    const uint8_t *b = p;

    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

uint64_t fdt_read64(const void *p)
{
    const uint8_t *b = p;

    return ((uint64_t)fdt_read32(b) << 32) | (uint64_t)fdt_read32(b + 4);
}

int fdt_streq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

int fdt_strstarts(const char *s, const char *prefix)
{
    while (*prefix != '\0') {
        if (*s++ != *prefix++) {
            return 0;
        }
    }
    return 1;
}

/* Length of the string at p, or -1 if there is no NUL before end. */
static long bounded_len(const uint8_t *p, const uint8_t *end)
{
    for (const uint8_t *q = p; q < end; q++) {
        if (*q == '\0') {
            return (long)(q - p);
        }
    }
    return -1;
}

int fdt_stringlist_contains(const void *value, uint32_t len, const char *str)
{
    const uint8_t *p = value;
    const uint8_t *end = p + len;

    while (p < end) {
        long n = bounded_len(p, end);

        if (n < 0) {
            return 0;
        }
        if (fdt_streq((const char *)p, str)) {
            return 1;
        }
        p += n + 1;
    }
    return 0;
}

int fdt_open(struct fdt *f, const void *blob)
{
    const uint8_t *p = blob;

    if (p == NULL || fdt_read32(p) != FDT_MAGIC) {
        return -1;
    }

    uint32_t total = fdt_read32(p + 4);
    uint32_t off_struct = fdt_read32(p + 8);
    uint32_t off_strings = fdt_read32(p + 12);
    uint32_t off_rsvmap = fdt_read32(p + 16);
    uint32_t version = fdt_read32(p + 20);
    uint32_t last_comp = fdt_read32(p + 24);
    uint32_t size_strings = fdt_read32(p + 32);
    uint32_t size_struct = fdt_read32(p + 36);

    /* size_dt_struct only exists from version 17. */
    if (version < 17 || last_comp > 17 || total < FDT_HEADER_LEN) {
        return -1;
    }
    if ((off_struct & 3) != 0 ||
        (uint64_t)off_struct + size_struct > total ||
        (uint64_t)off_strings + size_strings > total ||
        (uint64_t)off_rsvmap + 16 > total) {
        return -1;
    }

    f->base = p;
    f->total_size = total;
    f->off_struct = off_struct;
    f->size_struct = size_struct;
    f->off_strings = off_strings;
    f->size_strings = size_strings;
    f->off_rsvmap = off_rsvmap;
    return 0;
}

int fdt_rsvmap(const struct fdt *f, unsigned index, uint64_t *base,
               uint64_t *size)
{
    uint64_t off = (uint64_t)f->off_rsvmap + (uint64_t)index * 16;

    if (off + 16 > f->total_size) {
        return -1;
    }

    uint64_t b = fdt_read64(f->base + off);
    uint64_t s = fdt_read64(f->base + off + 8);

    if (b == 0 && s == 0) {
        return -1; /* terminator */
    }
    *base = b;
    *size = s;
    return 0;
}

int fdt_walk(const struct fdt *f, fdt_visitor visit, void *ctx)
{
    const uint8_t *p = f->base + f->off_struct;
    const uint8_t *end = p + f->size_struct;
    const uint8_t *strings = f->base + f->off_strings;
    const uint8_t *strings_end = strings + f->size_strings;
    int depth = -1;

    for (;;) {
        if ((size_t)(end - p) < 4) {
            return -1;
        }
        uint32_t token = fdt_read32(p);
        p += 4;

        switch (token) {
        case FDT_BEGIN_NODE: {
            long n = bounded_len(p, end);
            if (n < 0) {
                return -1;
            }
            const char *name = (const char *)p;
            size_t advance = ((size_t)n + 1 + 3) & ~(size_t)3;
            if (advance > (size_t)(end - p)) {
                return -1;
            }
            p += advance;
            depth++;
            visit(ctx, FDT_EV_BEGIN_NODE, depth, name, NULL, 0);
            break;
        }
        case FDT_END_NODE:
            if (depth < 0) {
                return -1;
            }
            visit(ctx, FDT_EV_END_NODE, depth, NULL, NULL, 0);
            depth--;
            break;
        case FDT_PROP: {
            if (depth < 0 || (size_t)(end - p) < 8) {
                return -1;
            }
            uint32_t len = fdt_read32(p);
            uint32_t nameoff = fdt_read32(p + 4);
            p += 8;
            if (len > (size_t)(end - p) || nameoff >= f->size_strings) {
                return -1;
            }
            const uint8_t *name = strings + nameoff;
            if (bounded_len(name, strings_end) < 0) {
                return -1;
            }
            visit(ctx, FDT_EV_PROP, depth, (const char *)name, p, len);
            size_t advance = ((size_t)len + 3) & ~(size_t)3;
            if (advance > (size_t)(end - p)) {
                return -1;
            }
            p += advance;
            break;
        }
        case FDT_NOP:
            break;
        case FDT_END:
            return depth == -1 ? 0 : -1;
        default:
            return -1;
        }
    }
}
