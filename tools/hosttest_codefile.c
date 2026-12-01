/* Host-side check of codefile.c and codefile_build.c (not part of the kernel). */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "codefile.h"

static uint8_t buf[16384] __attribute__((aligned(16)));
static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static int64_t build(int wx, int add_import, int bad_slot)
{
    static const uint8_t text[24] = { 1, 2, 3 };
    static const uint8_t data[16] = { 0x34, 0x12 };
    struct rvcf_build_segment segs[2] = {
        { .vaddr = 0, .memsz = sizeof text, .flags = RVCF_SEG_R | RVCF_SEG_X | (wx ? RVCF_SEG_W : 0), .data = text, .filesz = sizeof text },
        { .vaddr = 0x1000, .memsz = 0x1000, .flags = RVCF_SEG_R | RVCF_SEG_W, .data = data, .filesz = sizeof data },
    };
    static const uint32_t rels[1] = { 0x1000 };
    struct rvcf_build_export exp = { "main", 0, "main()" };
    struct rvcf_build_import imp = { "SYSLIB", "Print", "Print(str)", bad_slot ? 0x20 : 0x1008 };
    struct rvcf_build_spec spec = {
        .kind = RVCF_KIND_PROGRAM, .entry = 0, .image_size = 0x2000, .stack_size = 0,
        .segs = segs, .seg_count = 2, .exps = &exp, .exp_count = 1,
        .imps = add_import ? &imp : NULL, .imp_count = add_import ? 1 : 0,
        .rels = rels, .rel_count = 1,
    };
    return rvcf_build(&spec, buf, sizeof buf);
}

/* Exported data: an address in any segment, with the flag; without it, it must be code. */
static void test_data_export(void)
{
    static const uint8_t text[8] = { 0x13, 0, 0, 0 };
    static const uint8_t data[16] = { 1 };
    struct rvcf_build_segment segs[2] = {
        { .vaddr = 0, .memsz = sizeof text, .flags = RVCF_SEG_R | RVCF_SEG_X, .data = text, .filesz = sizeof text },
        { .vaddr = 0x1000, .memsz = 0x1000, .flags = RVCF_SEG_R | RVCF_SEG_W, .data = data, .filesz = sizeof data },
    };
    struct rvcf_build_export exps[2] = {
        { "f", 0, "f()" },
        { "v", 0x1008, "VAR INTEGER" },
    };
    uint32_t flags[2] = { 0, RVCF_EXP_DATA };
    struct rvcf_build_spec spec = {
        .kind = RVCF_KIND_LIBRARY, .entry = 0, .image_size = 0x2000, .stack_size = 0,
        .segs = segs, .seg_count = 2, .exps = exps, .exp_count = 2, .exp_flags = flags,
    };
    struct rvcf_file f;
    int64_t n = rvcf_build(&spec, buf, sizeof buf);

    CHECK(n > 0 && rvcf_open(buf, (uint64_t)n, &f) == NULL);
    CHECK(rvcf_find_export(&f, "v")->flags == RVCF_EXP_DATA && rvcf_find_export(&f, "v")->offset == 0x1008);

    flags[1] = 0; /* data without the flag is not code */
    n = rvcf_build(&spec, buf, sizeof buf);
    CHECK(rvcf_open(buf, (uint64_t)n, &f) != NULL);

    flags[1] = RVCF_EXP_DATA; /* outside every segment */
    segs[1].memsz = 0x800;
    exps[1].offset = 0x1800; /* the first byte past the segment */
    n = rvcf_build(&spec, buf, sizeof buf);
    CHECK(rvcf_open(buf, (uint64_t)n, &f) != NULL);
    exps[1].offset = 0x17ff; /* the last byte inside it */
    n = rvcf_build(&spec, buf, sizeof buf);
    CHECK(rvcf_open(buf, (uint64_t)n, &f) == NULL);
    exps[1].offset = 0x1fff;
    n = rvcf_build(&spec, buf, sizeof buf);
    CHECK(rvcf_open(buf, (uint64_t)n, &f) != NULL);

    exps[1].offset = 0x1008; /* an unknown flag */
    flags[1] = 2;
    segs[1].memsz = 0x1000;
    n = rvcf_build(&spec, buf, sizeof buf);
    CHECK(rvcf_open(buf, (uint64_t)n, &f) != NULL);
}

int main(void)
{
    struct rvcf_file f;
    const char *why;
    int64_t n;

    test_data_export();
    n = build(0, 0, 0);
    printf("built %ld bytes\n", (long)n);
    CHECK(n > 0);
    why = rvcf_open(buf, (uint64_t)n, &f);
    printf("open: %s\n", why ? why : "ok");
    CHECK(why == NULL);
    const struct rvcf_export *e = rvcf_find_export(&f, "main");
    CHECK(e != NULL && e->offset == 0 && e->sig_hash == rvcf_hash("main()"));
    CHECK(rvcf_find_export(&f, "nothing") == NULL);
    CHECK(rvcf_hash("main()") != rvcf_hash("main(i64)"));
    CHECK(f.hdr->seg_count == 2 && f.segs[1].vaddr == 0x1000);
    CHECK(memcmp(buf + f.segs[1].file_off, "\x34\x12", 2) == 0);
    CHECK(f.hdr->str_size == 6); /* "\0main\0" */

    n = build(0, 1, 0);
    why = rvcf_open(buf, (uint64_t)n, &f);
    printf("with import: %s\n", why ? why : "ok");
    CHECK(why == NULL && f.hdr->imp_count == 1);
    CHECK(strcmp(rvcf_name(&f, f.imps[0].lib_off), "SYSLIB") == 0);
    CHECK(strcmp(rvcf_name(&f, f.imps[0].name_off), "Print") == 0);
    CHECK(f.imps[0].sig_hash == rvcf_hash("Print(str)"));

    n = build(0, 1, 1);
    why = rvcf_open(buf, (uint64_t)n, &f);
    printf("bad import slot: %s\n", why ? why : "ok");
    CHECK(why != NULL);

    n = build(1, 0, 0);
    why = rvcf_open(buf, (uint64_t)n, &f);
    printf("W+X: %s\n", why ? why : "ok");
    CHECK(why != NULL);

    n = build(0, 0, 0);
    buf[0] ^= 0xff;
    why = rvcf_open(buf, (uint64_t)n, &f);
    printf("bad magic: %s\n", why ? why : "ok");
    CHECK(why != NULL);

    /* truncated */
    n = build(0, 0, 0);
    why = rvcf_open(buf, (uint64_t)n - 1, &f);
    printf("truncated: %s\n", why ? why : "ok");
    CHECK(why != NULL);
    why = rvcf_open(buf, 10, &f);
    CHECK(why != NULL);

    /* fuzz: flip every single byte of a valid file; open must never crash and
     * must never read outside the buffer (checked by running under ASan). */
    n = build(0, 1, 0);
    static uint8_t copy[16384] __attribute__((aligned(16)));
    memcpy(copy, buf, (size_t)n);
    int accepted = 0;
    for (int64_t i = 0; i < n; i++) {
        for (int bit = 0; bit < 8; bit++) {
            memcpy(buf, copy, (size_t)n);
            buf[i] ^= (uint8_t)(1u << bit);
            why = rvcf_open(buf, (uint64_t)n, &f);
            if (why == NULL) {
                accepted++;
                /* anything accepted must have in-range names */
                for (uint32_t k = 0; k < f.hdr->exp_count; k++) {
                    const char *nm = rvcf_name(&f, f.exps[k].name_off);
                    CHECK(strlen(nm) < 64);
                }
            }
        }
    }
    printf("fuzz: %d of %ld single-bit flips still accepted (data bytes)\n", accepted, (long)n * 8);

    printf(failures ? "FAILED (%d)\n" : "all host checks passed\n", failures);
    return failures != 0;
}
