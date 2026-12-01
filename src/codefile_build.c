/* Code file writer: the back end a compiler uses to emit a code file. See
 * codefile.h. Like codefile.c it needs only the C headers, so the same code
 * can be compiled for the host. */

#include <stddef.h>
#include <stdint.h>

#include "codefile.h"

static uint64_t align_up(uint64_t value, uint64_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

static uint32_t str_len(const char *s)
{
    uint32_t n = 0;

    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static void copy_bytes(void *dst, const void *src, uint64_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    while (n-- > 0) {
        *d++ = *s++;
    }
}

static void zero_bytes(void *dst, uint64_t n)
{
    uint8_t *d = dst;

    while (n-- > 0) {
        *d++ = 0;
    }
}

/* Append s to the string table and return its offset. */
static uint32_t add_string(uint8_t *table, uint32_t *cursor, const char *s)
{
    uint32_t off = *cursor;
    uint32_t n = str_len(s);

    copy_bytes(table + off, s, n); /* the table starts zeroed, so the NUL is there */
    *cursor = off + n + 1;
    return off;
}

int64_t rvcf_build(const struct rvcf_build_spec *s, void *out, uint64_t cap)
{
    uint8_t *buf = out;
    uint32_t data_off[RVCF_MAX_SEGMENTS];

    if (s->seg_count == 0 || s->seg_count > RVCF_MAX_SEGMENTS ||
        s->exp_count > RVCF_MAX_EXPORTS || s->imp_count > RVCF_MAX_IMPORTS ||
        s->rel_count > RVCF_MAX_RELOCS) {
        return -1;
    }

    /* Work out where everything goes. */
    uint64_t pos = sizeof(struct rvcf_header);
    uint64_t seg_off = pos;
    pos += (uint64_t)s->seg_count * sizeof(struct rvcf_segment);
    uint64_t exp_off = pos;
    pos += (uint64_t)s->exp_count * sizeof(struct rvcf_export);
    uint64_t imp_off = pos;
    pos += (uint64_t)s->imp_count * sizeof(struct rvcf_import);
    uint64_t rel_off = pos;
    pos += align_up((uint64_t)s->rel_count * sizeof(uint32_t), 8);
    uint64_t str_off = pos;

    uint64_t str_size = 1; /* offset 0 is the empty string */
    for (uint32_t i = 0; i < s->exp_count; i++) {
        str_size += str_len(s->exps[i].name) + 1;
    }
    for (uint32_t i = 0; i < s->imp_count; i++) {
        str_size += str_len(s->imps[i].lib) + 1;
        str_size += str_len(s->imps[i].name) + 1;
    }
    pos += align_up(str_size, 16);

    for (uint32_t i = 0; i < s->seg_count; i++) {
        if (s->segs[i].filesz == 0) {
            data_off[i] = 0;
            continue;
        }
        pos = align_up(pos, 16);
        data_off[i] = (uint32_t)pos;
        pos += s->segs[i].filesz;
    }

    if (pos > cap || pos > 0xffffffffULL) {
        return -1;
    }
    zero_bytes(buf, pos);

    struct rvcf_header *h = (struct rvcf_header *)buf;
    h->magic = RVCF_MAGIC;
    h->version = RVCF_VERSION;
    h->kind = s->kind;
    h->header_size = sizeof *h;
    h->entry = s->entry;
    h->image_size = s->image_size;
    h->stack_size = s->stack_size;
    h->seg_off = (uint32_t)seg_off;
    h->seg_count = s->seg_count;
    h->exp_off = (uint32_t)exp_off;
    h->exp_count = s->exp_count;
    h->imp_off = (uint32_t)imp_off;
    h->imp_count = s->imp_count;
    h->rel_off = (uint32_t)rel_off;
    h->rel_count = s->rel_count;
    h->str_off = (uint32_t)str_off;
    h->str_size = (uint32_t)str_size;
    h->file_size = (uint32_t)pos;

    struct rvcf_segment *segs = (struct rvcf_segment *)(buf + seg_off);
    for (uint32_t i = 0; i < s->seg_count; i++) {
        segs[i].vaddr = s->segs[i].vaddr;
        segs[i].memsz = s->segs[i].memsz;
        segs[i].file_off = data_off[i];
        segs[i].filesz = s->segs[i].filesz;
        segs[i].flags = s->segs[i].flags;
        if (s->segs[i].filesz != 0) {
            copy_bytes(buf + data_off[i], s->segs[i].data, s->segs[i].filesz);
        }
    }

    uint8_t *strings = buf + str_off;
    uint32_t cursor = 1;

    struct rvcf_export *exps = (struct rvcf_export *)(buf + exp_off);
    for (uint32_t i = 0; i < s->exp_count; i++) {
        exps[i].name_off = add_string(strings, &cursor, s->exps[i].name);
        exps[i].offset = s->exps[i].offset;
        exps[i].sig_hash = rvcf_hash(s->exps[i].signature);
        exps[i].flags = s->exp_flags != NULL ? s->exp_flags[i] : 0;
    }

    struct rvcf_import *imps = (struct rvcf_import *)(buf + imp_off);
    for (uint32_t i = 0; i < s->imp_count; i++) {
        imps[i].lib_off = add_string(strings, &cursor, s->imps[i].lib);
        imps[i].name_off = add_string(strings, &cursor, s->imps[i].name);
        imps[i].sig_hash = rvcf_hash(s->imps[i].signature);
        imps[i].slot = s->imps[i].slot;
    }

    uint32_t *rels = (uint32_t *)(buf + rel_off);
    for (uint32_t i = 0; i < s->rel_count; i++) {
        rels[i] = s->rels[i];
    }

    return (int64_t)pos;
}
