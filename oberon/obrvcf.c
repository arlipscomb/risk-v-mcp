/* Generated code in, an RVCF code file out (see src/codefile.h and DESIGN.md).
 *
 * Layout of the file's image:
 *   text   at 0                  the code, the type descriptors and (for a program) the entry stub
 *   data   at the next page      variables, the "initialised" flag and the import slots (zero
 *                                filled, so it takes no room in the file)
 * Nothing needs relocation: the code is position independent and addresses data with auipc. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codefile.h"
#include "ob.h"

#define PAGE RVCF_PAGE
#define STUB_WORDS 4

static uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

static void set_why(char *why, size_t cap, const char *msg)
{
    if (why != NULL && cap > 0) {
        snprintf(why, cap, "%s", msg);
    }
}

static void put_word(uint8_t *p, uint32_t w)
{
    for (int b = 0; b < 4; b++) {
        p[b] = (uint8_t)(w >> (8 * b));
    }
}

int ob_rvcf(struct ob_code *c, int program, uint8_t **file, size_t *size, char *why, size_t whycap)
{
    uint64_t text_size = c->size + (program ? 4u * STUB_WORDS : 0u);
    uint64_t data_vaddr = round_up(text_size, PAGE);
    uint64_t image = round_up(data_vaddr + c->data_size, PAGE);
    uint8_t *text = NULL, *out = NULL;
    struct rvcf_build_export *exps = NULL;
    uint32_t *flags = NULL;
    struct rvcf_build_import *imps = NULL;
    struct rvcf_build_segment segs[2];
    struct rvcf_build_spec spec;
    struct rvcf_file check;
    uint64_t cap = 0x4000 + text_size;
    int64_t n;
    const char *problem;
    int rc = -1;

    *file = NULL;
    *size = 0;
    if (image > RVCF_MAX_IMAGE) {
        set_why(why, whycap, "the program and its data are too large for one code file");
        return -1;
    }
    if (ob_code_link(c, data_vaddr) != 0) {
        set_why(why, whycap, "the data cannot be reached from the code");
        return -1;
    }
    text = malloc(text_size + 1);
    exps = calloc((size_t)c->nexports + 1, sizeof *exps);
    flags = calloc((size_t)c->nexports + 1, sizeof *flags);
    imps = calloc((size_t)c->nimports + 1, sizeof *imps);
    if (text == NULL || exps == NULL || flags == NULL || imps == NULL) {
        set_why(why, whycap, "out of memory");
        goto done;
    }
    memcpy(text, c->code, c->size);
    if (program) { /* entry: run the module body, then exit(0) */
        int64_t delta = (int64_t)c->init_off - (int64_t)c->size;

        put_word(text + c->size, 0x6fu | 1u << 7 | /* jal ra, init */
                 ((unsigned)(delta >> 12) & 0xffu) << 12 | ((unsigned)(delta >> 11) & 1u) << 20 |
                 ((unsigned)(delta >> 1) & 0x3ffu) << 21 | ((unsigned)(delta >> 20) & 1u) << 31);
        put_word(text + c->size + 4, 0x13u | 10u << 7);                  /* addi a0, zero, 0 */
        put_word(text + c->size + 8, 0x13u | 17u << 7 | 2u << 20);       /* addi a7, zero, 2 */
        put_word(text + c->size + 12, 0x73u);                            /* ecall */
    }
    for (int i = 0; i < c->nexports; i++) {
        exps[i].name = c->exports[i].name;
        exps[i].signature = c->exports[i].sig;
        exps[i].offset = (uint32_t)(c->exports[i].is_data ? data_vaddr + c->exports[i].off
                                                          : c->exports[i].off);
        flags[i] = c->exports[i].is_data ? RVCF_EXP_DATA : 0;
        cap += strlen(exps[i].name) + 64;
    }
    for (int i = 0; i < c->nimports; i++) {
        imps[i].lib = c->imports[i].lib;
        imps[i].name = c->imports[i].name;
        imps[i].signature = c->imports[i].sig;
        imps[i].slot = (uint32_t)(data_vaddr + c->imports[i].slot);
        cap += strlen(imps[i].lib) + strlen(imps[i].name) + 64;
    }
    memset(segs, 0, sizeof segs);
    segs[0].vaddr = 0;
    segs[0].memsz = (uint32_t)text_size;
    segs[0].flags = RVCF_SEG_R | RVCF_SEG_X;
    segs[0].data = text;
    segs[0].filesz = (uint32_t)text_size;
    segs[1].vaddr = (uint32_t)data_vaddr;
    segs[1].memsz = (uint32_t)c->data_size;
    segs[1].flags = RVCF_SEG_R | RVCF_SEG_W;
    memset(&spec, 0, sizeof spec);
    spec.kind = program ? RVCF_KIND_PROGRAM : RVCF_KIND_LIBRARY;
    spec.entry = program ? c->size : 0;
    spec.image_size = (uint32_t)image;
    spec.stack_size = program ? RVCF_MAX_STACK : 0;
    spec.segs = segs;
    spec.seg_count = c->data_size > 0 ? 2 : 1;
    spec.exps = exps;
    spec.exp_count = (uint32_t)c->nexports;
    spec.exp_flags = flags;
    spec.imps = imps;
    spec.imp_count = (uint32_t)c->nimports;
    out = malloc(cap + 8);
    if (out == NULL) {
        set_why(why, whycap, "out of memory");
        goto done;
    }
    n = rvcf_build(&spec, out, cap);
    if (n < 0) {
        set_why(why, whycap, "the code file does not fit its tables");
        goto done;
    }
    problem = rvcf_open(out, (uint64_t)n, &check); /* what the kernel will check */
    if (problem != NULL) {
        char msg[160];

        snprintf(msg, sizeof msg, "internal error: the code file is not valid: %s", problem);
        set_why(why, whycap, msg);
        goto done;
    }
    *file = out;
    *size = (size_t)n;
    out = NULL;
    rc = 0;
done:
    free(out);
    free(text);
    free(exps);
    free(flags);
    free(imps);
    return rc;
}
