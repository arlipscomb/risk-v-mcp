/* Code file reader: structural validation and lookups. See codefile.h.
 *
 * This file depends on nothing but the C headers, so it can be compiled for
 * the host as well, for tools that inspect or build code files.
 */

#include <stddef.h>
#include <stdint.h>

#include "codefile.h"

uint64_t rvcf_hash(const char *signature)
{
    uint64_t h = 14695981039346656037ULL;

    while (*signature != '\0') {
        h ^= (uint8_t)*signature++;
        h *= 1099511628211ULL;
    }
    return h;
}

static int str_equal(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* True if a table of count entries at off fits in the file. An empty table
 * may have any offset. */
static int table_ok(uint32_t off, uint32_t count, uint64_t entry_size,
                    uint64_t size)
{
    if (count == 0) {
        return 1;
    }
    return (off & 7) == 0 && (uint64_t)off + (uint64_t)count * entry_size <= size;
}

/* A segment with all the flags in need that contains [off, off + len),
 * measured against filesz if in_file is set, else memsz. */
static const struct rvcf_segment *seg_at(const struct rvcf_file *f,
                                         uint64_t off, uint64_t len,
                                         uint32_t need, int in_file)
{
    for (uint32_t i = 0; i < f->hdr->seg_count; i++) {
        const struct rvcf_segment *s = &f->segs[i];
        uint64_t limit = (uint64_t)s->vaddr + (in_file ? s->filesz : s->memsz);

        if ((s->flags & need) == need && off >= s->vaddr && off + len <= limit) {
            return s;
        }
    }
    return NULL;
}

/* A name offset is valid if it is inside the table and the string it
 * starts is non-empty and short enough. The table's final byte is known to
 * be NUL, so the string always ends inside the table. */
static int name_ok(const struct rvcf_file *f, uint32_t off)
{
    uint32_t size = f->hdr->str_size;
    uint32_t n = 0;

    if (off >= size) {
        return 0;
    }
    while (f->strs[off + n] != '\0') {
        n++;
        if (n > RVCF_NAME_MAX) {
            return 0;
        }
    }
    return n >= 1;
}

const char *rvcf_open(const void *data, uint64_t size, struct rvcf_file *f)
{
    const struct rvcf_header *h = data;

    if (size < sizeof *h) {
        return "file too small to be a code file";
    }
    if (((uintptr_t)data & 7) != 0) {
        return "buffer is not 8-byte aligned";
    }
    if (h->magic != RVCF_MAGIC) {
        return "bad magic: not a code file";
    }
    if (h->version != RVCF_VERSION) {
        return "unsupported code file version";
    }
    if (h->header_size != sizeof *h) {
        return "bad header size";
    }
    if (h->kind != RVCF_KIND_PROGRAM && h->kind != RVCF_KIND_LIBRARY) {
        return "unknown code file kind";
    }
    if (h->flags != 0 || h->reserved != 0) {
        return "unknown header flags";
    }
    if (h->file_size != size) {
        return "file size does not match the header";
    }

    if (h->seg_count == 0 || h->seg_count > RVCF_MAX_SEGMENTS) {
        return "bad segment count";
    }
    if (h->exp_count > RVCF_MAX_EXPORTS || h->imp_count > RVCF_MAX_IMPORTS ||
        h->rel_count > RVCF_MAX_RELOCS) {
        return "too many exports, imports or relocations";
    }
    if (h->image_size == 0 || h->image_size > RVCF_MAX_IMAGE ||
        (h->image_size & (RVCF_PAGE - 1)) != 0) {
        return "bad image size";
    }
    if (h->stack_size > RVCF_MAX_STACK) {
        return "stack size too large";
    }

    if (!table_ok(h->seg_off, h->seg_count, sizeof(struct rvcf_segment), size) ||
        !table_ok(h->exp_off, h->exp_count, sizeof(struct rvcf_export), size) ||
        !table_ok(h->imp_off, h->imp_count, sizeof(struct rvcf_import), size) ||
        !table_ok(h->rel_off, h->rel_count, sizeof(uint32_t), size)) {
        return "a table lies outside the file or is misaligned";
    }
    if (h->str_size == 0 || (uint64_t)h->str_off + h->str_size > size) {
        return "string table lies outside the file";
    }

    const uint8_t *bytes = data;

    if (bytes[h->str_off + h->str_size - 1] != 0) {
        return "string table is not terminated";
    }

    f->hdr = h;
    f->segs = (const struct rvcf_segment *)(bytes + h->seg_off);
    f->exps = (const struct rvcf_export *)(bytes + h->exp_off);
    f->imps = (const struct rvcf_import *)(bytes + h->imp_off);
    f->rels = (const uint32_t *)(bytes + h->rel_off);
    f->strs = (const char *)(bytes + h->str_off);
    f->size = size;

    /* Segments: sorted, page aligned, inside the image, W^X, data in file. */
    uint64_t prev_end = 0;
    for (uint32_t i = 0; i < h->seg_count; i++) {
        const struct rvcf_segment *s = &f->segs[i];
        uint64_t end = (uint64_t)s->vaddr + s->memsz;

        if ((s->flags & ~(RVCF_SEG_R | RVCF_SEG_W | RVCF_SEG_X)) != 0 ||
            (s->flags & RVCF_SEG_R) == 0) {
            return "bad segment permissions";
        }
        if ((s->flags & RVCF_SEG_W) != 0 && (s->flags & RVCF_SEG_X) != 0) {
            return "segment is both writable and executable";
        }
        if ((s->vaddr & (RVCF_PAGE - 1)) != 0) {
            return "segment address is not page aligned";
        }
        if (s->memsz == 0 || s->filesz > s->memsz) {
            return "bad segment size";
        }
        if (s->vaddr < prev_end) {
            return "segments overlap or are out of order";
        }
        if (end > h->image_size) {
            return "segment extends beyond the image";
        }
        if (s->filesz != 0 && (uint64_t)s->file_off + s->filesz > size) {
            return "segment contents lie outside the file";
        }
        prev_end = (end + RVCF_PAGE - 1) & ~(uint64_t)(RVCF_PAGE - 1);
    }

    /* Entry point: a program starts in executable code, a library has none. */
    if (h->kind == RVCF_KIND_PROGRAM) {
        if (h->entry >= h->image_size || (h->entry & 1) != 0 ||
            seg_at(f, h->entry, 2, RVCF_SEG_X, 0) == NULL) {
            return "entry point is not in an executable segment";
        }
    } else if (h->entry != 0) {
        return "a library cannot have an entry point";
    }

    for (uint32_t i = 0; i < h->exp_count; i++) {
        const struct rvcf_export *e = &f->exps[i];

        if (!name_ok(f, e->name_off)) {
            return "bad export name";
        }
        if ((e->flags & ~RVCF_EXP_DATA) != 0 || e->reserved != 0) {
            return "unknown export flags";
        }
        if ((e->flags & RVCF_EXP_DATA) != 0) {
            if (seg_at(f, e->offset, 1, 0, 0) == NULL) {
                return "exported data is not inside a segment";
            }
        } else if ((e->offset & 1) != 0 || seg_at(f, e->offset, 2, RVCF_SEG_X, 0) == NULL) {
            return "export is not in an executable segment";
        }
    }

    for (uint32_t i = 0; i < h->imp_count; i++) {
        const struct rvcf_import *m = &f->imps[i];

        if (!name_ok(f, m->lib_off) || !name_ok(f, m->name_off)) {
            return "bad import name";
        }
        if (m->flags != 0 || m->reserved != 0) {
            return "unknown import flags";
        }
        if ((m->slot & 7) != 0 || seg_at(f, m->slot, 8, RVCF_SEG_W, 0) == NULL) {
            return "import slot is not in a writable segment";
        }
    }

    for (uint32_t i = 0; i < h->rel_count; i++) {
        uint32_t off = f->rels[i];

        if ((off & 7) != 0 || seg_at(f, off, 8, 0, 1) == NULL) {
            return "relocation is not inside a segment's contents";
        }
    }

    return NULL;
}

const char *rvcf_name(const struct rvcf_file *f, uint32_t off)
{
    return f->strs + off;
}

const struct rvcf_export *rvcf_find_export(const struct rvcf_file *f,
                                           const char *name)
{
    for (uint32_t i = 0; i < f->hdr->exp_count; i++) {
        if (str_equal(rvcf_name(f, f->exps[i].name_off), name)) {
            return &f->exps[i];
        }
    }
    return NULL;
}
