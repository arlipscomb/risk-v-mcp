#ifndef CODEFILE_H
#define CODEFILE_H

#include <stddef.h>
#include <stdint.h>

/* RVCF: the code file format.
 *
 * A code file is what a trusted compiler produces and what the loader runs.
 * It does not depend on the source language. All integers are little-endian.
 *
 *   header            struct rvcf_header
 *   segment table     struct rvcf_segment x seg_count
 *   export table      struct rvcf_export  x exp_count
 *   import table      struct rvcf_import  x imp_count
 *   relocation table  uint32_t            x rel_count (padded to 8 bytes)
 *   string table      NUL-terminated names; offset 0 is the empty string
 *   segment contents  each starts on a 16-byte boundary
 *
 * Every address in the file is an offset from the image base, which the
 * loader chooses. Code must therefore be position independent (PC-relative),
 * and any absolute 64-bit address stored in a segment's contents is listed in
 * the relocation table so the loader can add the base to it.
 *
 * Segments are page aligned and never both writable and executable. The
 * part of a segment beyond its file contents (memsz > filesz) is zero filled,
 * which is how .bss is described.
 *
 * Export table: the entry points other code may call. Each carries a hash of
 * its type signature, computed by the compiler with rvcf_hash. The binder
 * compares the hash recorded in an import with the hash of the export it
 * resolves to, so a library call is type checked before it can run.
 *
 * Import table: the library entry points this file calls. For each, the file
 * reserves an 8-byte slot in a writable segment; the binder stores the
 * resolved address there and the compiler emits calls through the slot.
 *
 * A code file is only trusted when its file system entry carries the
 * compiler stamp (see fs_stamp); the format itself has no signature.
 */

#define RVCF_MAGIC   0x46435652U /* "RVCF" */
#define RVCF_VERSION 1U

#define RVCF_KIND_PROGRAM 1U
#define RVCF_KIND_LIBRARY 2U

#define RVCF_SEG_R 1U
#define RVCF_SEG_W 2U
#define RVCF_SEG_X 4U

/* export.flags: 0 = an entry point (the offset is in an executable segment); RVCF_EXP_DATA = an
 * address of data (the offset is in any segment, and the importer gets that address; used for
 * exported variables). */
#define RVCF_EXP_DATA 1U

#define RVCF_PAGE         4096U
#define RVCF_MAX_SEGMENTS 16U
#define RVCF_MAX_EXPORTS  1024U
#define RVCF_MAX_IMPORTS  1024U
#define RVCF_MAX_RELOCS   65536U
#define RVCF_MAX_IMAGE    0x80000U /* 512 KiB of address space for the image */
#define RVCF_MAX_STACK    0x10000U /* 64 KiB */
#define RVCF_NAME_MAX     63U

struct rvcf_header {
    uint32_t magic;
    uint16_t version;
    uint16_t kind;        /* RVCF_KIND_* */
    uint32_t flags;       /* must be 0 */
    uint32_t header_size; /* sizeof(struct rvcf_header) */
    uint64_t entry;       /* program entry point; 0 for a library */
    uint32_t image_size;  /* address space the image needs; a multiple of the page size */
    uint32_t stack_size;  /* bytes; 0 means one page */
    uint32_t seg_off;
    uint32_t seg_count;
    uint32_t exp_off;
    uint32_t exp_count;
    uint32_t imp_off;
    uint32_t imp_count;
    uint32_t rel_off;
    uint32_t rel_count;
    uint32_t str_off;
    uint32_t str_size;
    uint32_t file_size;   /* total size of the file */
    uint32_t reserved;
};

struct rvcf_segment {
    uint32_t vaddr;    /* offset from the image base; page aligned */
    uint32_t memsz;    /* bytes in memory */
    uint32_t file_off; /* where the initial contents are in the file */
    uint32_t filesz;   /* bytes of initial contents (<= memsz) */
    uint32_t flags;    /* RVCF_SEG_*; readable, never writable and executable */
    uint32_t reserved[3];
};

struct rvcf_export {
    uint32_t name_off;
    uint32_t offset;    /* from the image base, inside an executable segment */
    uint64_t sig_hash;  /* rvcf_hash of the signature text */
    uint32_t flags;     /* 0 or RVCF_EXP_DATA */
    uint32_t reserved;
};

struct rvcf_import {
    uint32_t lib_off;   /* library name */
    uint32_t name_off;  /* entry point name */
    uint64_t sig_hash;  /* the signature the caller was compiled against */
    uint32_t slot;      /* from the image base, 8-byte aligned, in a writable segment */
    uint32_t flags;     /* must be 0 */
    uint64_t reserved;
};

_Static_assert(sizeof(struct rvcf_header) == 80, "header layout");
_Static_assert(sizeof(struct rvcf_segment) == 32, "segment layout");
_Static_assert(sizeof(struct rvcf_export) == 24, "export layout");
_Static_assert(sizeof(struct rvcf_import) == 32, "import layout");

/* Hash of a signature string (64-bit FNV-1a). It detects accidental
 * mismatches between a caller and a library; it is not a security measure,
 * because both sides are produced by trusted compilers. */
uint64_t rvcf_hash(const char *signature);

/* ---- reading ---- */

/* A validated view of a code file in memory. The pointers refer into the
 * buffer passed to rvcf_open, which must stay valid and unchanged. */
struct rvcf_file {
    const struct rvcf_header *hdr;
    const struct rvcf_segment *segs;
    const struct rvcf_export *exps;
    const struct rvcf_import *imps;
    const uint32_t *rels;
    const char *strs;
    uint64_t size;
};

/* Check the whole file structure and fill in *f. Returns NULL on success, or
 * a message saying what is wrong. data must be 8-byte aligned. After success,
 * every offset, count and name in the file is known to be in range. */
const char *rvcf_open(const void *data, uint64_t size, struct rvcf_file *f);

/* A name from the string table (an offset taken from a validated entry). */
const char *rvcf_name(const struct rvcf_file *f, uint32_t off);

/* The export called name, or NULL. */
const struct rvcf_export *rvcf_find_export(const struct rvcf_file *f,
                                           const char *name);

/* ---- writing (the back end of a compiler) ---- */

struct rvcf_build_segment {
    uint32_t vaddr;
    uint32_t memsz;
    uint32_t flags;
    const void *data; /* filesz bytes of initial contents */
    uint32_t filesz;
};

struct rvcf_build_export {
    const char *name;
    uint32_t offset;
    const char *signature; /* hashed with rvcf_hash */
};

struct rvcf_build_import {
    const char *lib;
    const char *name;
    const char *signature;
    uint32_t slot;
};

struct rvcf_build_spec {
    uint16_t kind;
    uint64_t entry;
    uint32_t image_size;
    uint32_t stack_size;
    const struct rvcf_build_segment *segs;
    uint32_t seg_count;
    const struct rvcf_build_export *exps;
    uint32_t exp_count;
    const uint32_t *exp_flags; /* per export: 0 or RVCF_EXP_DATA; NULL means all 0 */
    const struct rvcf_build_import *imps;
    uint32_t imp_count;
    const uint32_t *rels; /* offsets of 64-bit words to relocate */
    uint32_t rel_count;
};

/* Lay out a code file in out (8-byte aligned, cap bytes). Returns its size,
 * or -1 if it does not fit or a count is too large. The result is not
 * checked for sense; rvcf_open does that. */
int64_t rvcf_build(const struct rvcf_build_spec *spec, void *out, uint64_t cap);

#endif /* CODEFILE_H */
