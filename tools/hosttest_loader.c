/* Host-side check of loadimg.c and load.c (not part of the kernel).
 *
 * The page allocator, the VM functions, the file system and job creation are
 * replaced by stubs that record what they are asked to do and can be told to
 * fail on the Nth call. That lets the test verify page contents, zero fill,
 * relocation, permissions, and above all that a load which fails at any point
 * leaves nothing allocated or mapped. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bind.h"
#include "codefile.h"
#include "fs.h"
#include "job.h"
#include "load.h"
#include "loadimg.h"
#include "memlayout.h"
#include "pmm.h"
#include "vm.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* ---- stub page allocator ---- */

#define MAX_LIVE 512
static void *live[MAX_LIVE];
static int live_count;
static int alloc_calls;
static int fail_alloc_at; /* 1-based; 0 = never */

void *pmm_alloc(void)
{
    alloc_calls++;
    if (fail_alloc_at != 0 && alloc_calls == fail_alloc_at) {
        return NULL;
    }
    void *p = aligned_alloc(PAGE_SIZE, PAGE_SIZE);
    if (p == NULL || live_count == MAX_LIVE) {
        printf("test harness: out of room\n");
        exit(2);
    }
    memset(p, 0, PAGE_SIZE);
    live[live_count++] = p;
    return p;
}

void pmm_free(void *page)
{
    for (int i = 0; i < live_count; i++) {
        if (live[i] == page) {
            live[i] = live[--live_count];
            free(page);
            return;
        }
    }
    printf("FAIL: pmm_free of a page that is not live (double free?)\n");
    failures++;
}

/* ---- stub VM ---- */

struct vmap {
    uint64_t va, pa, perms;
};
#define MAX_VMAPS 512
static struct vmap vmaps[MAX_VMAPS];
static int vmap_count;
static int map_calls;
static int fail_map_at;

static struct vmap *vfind(uint64_t va)
{
    for (int i = 0; i < vmap_count; i++) {
        if (vmaps[i].va == va) {
            return &vmaps[i];
        }
    }
    return NULL;
}

int vm_map(pagetable_t pt, uint64_t va, uint64_t pa, uint64_t size, uint64_t perms)
{
    (void)pt;
    map_calls++;
    if (fail_map_at != 0 && map_calls == fail_map_at) {
        return -1;
    }
    CHECK(size == PAGE_SIZE);
    CHECK((va & (PAGE_SIZE - 1)) == 0 && (pa & (PAGE_SIZE - 1)) == 0);
    CHECK(va >= USER_BASE && va + size <= USER_TOP);
    CHECK((perms & PTE_U) != 0);
    CHECK(!((perms & PTE_W) && (perms & PTE_X)));
    CHECK(vfind(va) == NULL); /* never map over something */
    if (vmap_count == MAX_VMAPS) {
        printf("test harness: too many mappings\n");
        exit(2);
    }
    vmaps[vmap_count++] = (struct vmap){ va, pa, perms };
    return 0;
}

void vm_unmap(pagetable_t pt, uint64_t va, uint64_t size, int free_pages)
{
    (void)pt;
    CHECK(free_pages == 1);
    for (uint64_t off = 0; off < size; off += PAGE_SIZE) {
        struct vmap *m = vfind(va + off);

        CHECK(m != NULL);
        if (m == NULL) {
            continue;
        }
        if (free_pages) {
            pmm_free((void *)(uintptr_t)m->pa);
        }
        *m = vmaps[--vmap_count];
    }
}

uint64_t vm_translate(pagetable_t pt, uint64_t va)
{
    (void)pt;
    struct vmap *m = vfind(va & ~(PAGE_SIZE - 1));

    return m != NULL ? m->pa + (va & (PAGE_SIZE - 1)) : 0;
}

/* ---- stub file system ---- */

#define MAX_FILES 48
static struct {
    const char *name;
    uint32_t kind, flags;
    const uint8_t *data;
    uint64_t size;
} files[MAX_FILES];
static int file_count;
static int short_read;

int fs_lookup(const char *name)
{
    for (int i = 0; i < file_count; i++) {
        if (strcmp(files[i].name, name) == 0) {
            return i;
        }
    }
    return FS_ERR_NOENT;
}

int fs_stat(int ino, struct fs_info *info)
{
    memset(info, 0, sizeof *info);
    info->size = files[ino].size;
    info->kind = files[ino].kind;
    info->flags = files[ino].flags;
    return FS_OK;
}

int64_t fs_read(int ino, uint64_t offset, void *buf, uint64_t len)
{
    CHECK(offset == 0 && files[ino].data != NULL && len <= files[ino].size);
    if (short_read) {
        len /= 2;
    }
    memcpy(buf, files[ino].data, len);
    return (int64_t)len;
}

const char *fs_strerror(int err)
{
    (void)err;
    return "fs error";
}

/* ---- stub job creation: the same steps job.c takes ---- */

static struct job fake_job;
static struct image last_image;

struct job *job_create_image(const struct rvcf_file *f, uint64_t arg, const char **why)
{
    (void)arg;
    image_init(&last_image, (pagetable_t)0x1000);
    if (image_load(&last_image, f) != 0) {
        *why = "out of memory or no free job slot";
        image_release(&last_image);
        return NULL;
    }
    if (bind_image(&last_image, f, why) != 0) {
        image_release(&last_image);
        return NULL;
    }
    return &fake_job;
}

/* ---- helpers ---- */

static uint8_t fbuf[32768] __attribute__((aligned(16)));
static uint8_t fcopy[32768];

static void expect_clean(const char *what)
{
    if (live_count != 0 || vmap_count != 0) {
        printf("FAIL: %s left %d pages and %d mappings\n", what, live_count, vmap_count);
        failures++;
        /* clear so later tests start clean */
        while (live_count > 0) {
            free(live[--live_count]);
        }
        vmap_count = 0;
    }
}

/* Segment layout for the main test:
 *   text   vaddr 0x0000  100 bytes            R X
 *   data   vaddr 0x1000  0x2800 bytes memsz, 0x1100 stored (spills into a
 *          second page; the third page is all zero fill)      R W
 *   rodata vaddr 0x4000  0x20 bytes           R
 * Relocated words at 0x1008 and 0x2000. Two-page stack. */
static uint8_t text_bytes[100], data_bytes[0x1100], ro_bytes[0x20];

static int64_t build_main(void)
{
    for (size_t i = 0; i < sizeof text_bytes; i++) text_bytes[i] = (uint8_t)(i * 3 + 1);
    for (size_t i = 0; i < sizeof data_bytes; i++) data_bytes[i] = (uint8_t)(i * 7 + 5);
    for (size_t i = 0; i < sizeof ro_bytes; i++) ro_bytes[i] = (uint8_t)(0xa0 + i);

    struct rvcf_build_segment segs[3] = {
        { 0x0000, sizeof text_bytes, RVCF_SEG_R | RVCF_SEG_X, text_bytes, sizeof text_bytes },
        { 0x1000, 0x2800, RVCF_SEG_R | RVCF_SEG_W, data_bytes, sizeof data_bytes },
        { 0x4000, sizeof ro_bytes, RVCF_SEG_R, ro_bytes, sizeof ro_bytes },
    };
    static const uint32_t rels[2] = { 0x1008, 0x2000 };
    struct rvcf_build_export exp = { "main", 0x10, "main()" };
    struct rvcf_build_spec spec = {
        .kind = RVCF_KIND_PROGRAM, .entry = 0x10, .image_size = 0x5000,
        .stack_size = 8192, .segs = segs, .seg_count = 3,
        .exps = &exp, .exp_count = 1, .rels = rels, .rel_count = 2,
    };
    return rvcf_build(&spec, fbuf, sizeof fbuf);
}

static uint64_t word_at(const uint8_t *base, uint64_t off)
{
    uint64_t v;

    memcpy(&v, base + off, 8);
    return v;
}

/* The byte at a user virtual address, as the loader left it. */
static int user_byte(uint64_t va)
{
    uint64_t pa = vm_translate(NULL, va);

    return pa == 0 ? -1 : *(uint8_t *)(uintptr_t)pa;
}

static uint64_t user_perms(uint64_t va)
{
    struct vmap *m = vfind(va & ~(PAGE_SIZE - 1));

    return m != NULL ? m->perms : 0;
}

static void reset_counters(void)
{
    alloc_calls = map_calls = 0;
    fail_alloc_at = fail_map_at = 0;
}

static uint64_t user_word(uint64_t va)
{
    uint64_t pa = vm_translate(NULL, va), v;

    memcpy(&v, (void *)(uintptr_t)pa, 8);
    return v;
}

/* Load the main test file, check everything about the result, release. */
static void test_main_load(int64_t n)
{
    struct rvcf_file f;
    const char *why = rvcf_open(fbuf, (uint64_t)n, &f);
    struct image im;

    CHECK(why == NULL);
    if (why != NULL) {
        printf("  rvcf_open: %s\n", why);
        return;
    }
    memcpy(fcopy, fbuf, (size_t)n);

    reset_counters();
    image_init(&im, (pagetable_t)0x1000);
    CHECK(image_load(&im, &f) == 0);
    CHECK(im.entry == USER_BASE + 0x10);
    CHECK(alloc_calls == 7 && map_calls == 7); /* 1 text + 3 data + 1 ro + 2 stack */
    CHECK(live_count == 7 && vmap_count == 7);

    /* text, and the zero fill after it in its page */
    CHECK(user_perms(USER_BASE) == (PTE_R | PTE_X | PTE_U));
    for (size_t i = 0; i < sizeof text_bytes; i++) {
        CHECK(user_byte(USER_BASE + i) == text_bytes[i]);
    }
    for (uint64_t i = sizeof text_bytes; i < PAGE_SIZE; i++) {
        CHECK(user_byte(USER_BASE + i) == 0);
    }

    /* data: stored bytes (except the two relocated words), then zero fill */
    for (uint64_t p = 0; p < 3; p++) {
        CHECK(user_perms(USER_BASE + 0x1000 + p * PAGE_SIZE) == (PTE_R | PTE_W | PTE_U));
    }
    CHECK(vm_translate(NULL, USER_BASE + 0x4000 - 1 + 0x1000) != 0); /* ro page exists */
    for (uint64_t i = 0; i < 0x3000; i++) {
        int reloc = (i >= 8 && i < 16) || (i >= 0x1000 && i < 0x1008);

        if (reloc) {
            continue;
        }
        int want = i < sizeof data_bytes ? data_bytes[i] : 0;

        if (user_byte(USER_BASE + 0x1000 + i) != want) {
            printf("FAIL: data byte 0x%lx is %d, wanted %d\n", (unsigned long)i,
                   user_byte(USER_BASE + 0x1000 + i), want);
            failures++;
            break;
        }
    }
    CHECK(user_word(USER_BASE + 0x1008) == word_at(data_bytes, 8) + USER_BASE);
    CHECK(user_word(USER_BASE + 0x2000) == word_at(data_bytes, 0x1000) + USER_BASE);

    /* rodata */
    CHECK(user_perms(USER_BASE + 0x4000) == (PTE_R | PTE_U));
    for (size_t i = 0; i < sizeof ro_bytes; i++) {
        CHECK(user_byte(USER_BASE + 0x4000 + i) == ro_bytes[i]);
    }

    /* stack: two pages just below USER_STACK_TOP, nothing above */
    CHECK(user_perms(USER_STACK_TOP - 8192) == (PTE_R | PTE_W | PTE_U));
    CHECK(user_perms(USER_STACK_TOP - 4096) == (PTE_R | PTE_W | PTE_U));
    CHECK(vm_translate(NULL, USER_STACK_TOP - 8192 - 1) == 0);
    CHECK(vm_translate(NULL, USER_STACK_TOP) == 0);
    for (uint64_t i = 0; i < 8192; i++) {
        CHECK(user_byte(USER_STACK_TOP - 8192 + i) == 0);
    }

    /* the file in memory was only read */
    CHECK(memcmp(fbuf, fcopy, (size_t)n) == 0);

    image_release(&im);
    expect_clean("a full release");
    image_release(&im); /* a second release must do nothing */
    expect_clean("a second release");
}

/* Make the Nth allocation, then the Nth map, fail, for every N. */
static void test_failure_injection(void)
{
    struct rvcf_file f;
    struct image im;

    for (int kind = 0; kind < 2; kind++) {
        for (int k = 1; k <= 9; k++) {
            int64_t n = build_main();

            CHECK(rvcf_open(fbuf, (uint64_t)n, &f) == NULL);
            reset_counters();
            if (kind == 0) {
                fail_alloc_at = k;
            } else {
                fail_map_at = k;
            }
            image_init(&im, (pagetable_t)0x1000);
            int r = image_load(&im, &f);

            if (k <= 7) {
                if (r != -1) {
                    printf("FAIL: load succeeded though %s %d failed\n",
                           kind == 0 ? "allocation" : "map", k);
                    failures++;
                }
            } else {
                CHECK(r == 0);
            }
            image_release(&im);
            expect_clean(kind == 0 ? "an allocation failure" : "a map failure");
        }
    }
    reset_counters();
}

static void test_add_region(void)
{
    struct image im;
    uint8_t init[16] = { 1 };

    reset_counters();
    image_init(&im, (pagetable_t)0x1000);

    CHECK(image_add_region(&im, USER_BASE, 0, PTE_R, NULL, 0) == -1);                 /* empty */
    CHECK(image_add_region(&im, USER_BASE, 8, PTE_R, init, 16) == -1);                /* init > size */
    CHECK(image_add_region(&im, USER_BASE + 1, 8, PTE_R, NULL, 0) == -1);             /* unaligned */
    CHECK(image_add_region(&im, USER_BASE, 8, PTE_W, NULL, 0) == -1);                 /* not readable */
    CHECK(image_add_region(&im, USER_BASE, 8, PTE_R | PTE_W | PTE_X, NULL, 0) == -1); /* W+X */
    CHECK(image_add_region(&im, USER_BASE, 8, PTE_R | PTE_U, NULL, 0) == -1);         /* stray bit */
    CHECK(alloc_calls == 0 && live_count == 0 && im.map_count == 0);

    /* a region of one byte takes a whole page, zero filled except the byte */
    CHECK(image_add_region(&im, USER_BASE, 1, PTE_R | PTE_W, init, 1) == 0);
    CHECK(user_byte(USER_BASE) == 1 && user_byte(USER_BASE + 1) == 0);

    /* fill the map table; the next region is refused, and nothing leaks */
    for (uint32_t i = 1; i < IMAGE_MAX_MAPS; i++) {
        CHECK(image_add_region(&im, USER_BASE + i * PAGE_SIZE, PAGE_SIZE, PTE_R, NULL, 0) == 0);
    }
    CHECK(im.map_count == IMAGE_MAX_MAPS);
    CHECK(image_add_region(&im, USER_BASE + 0x100000, PAGE_SIZE, PTE_R, NULL, 0) == -1);
    CHECK(live_count == (int)IMAGE_MAX_MAPS);

    image_release(&im);
    expect_clean("add_region refusals");

    /* blobs: empty and over-size are refused */
    image_init(&im, (pagetable_t)0x1000);
    CHECK(image_load_blob(&im, init, 0) == -1);
    CHECK(image_load_blob(&im, fbuf, PAGE_SIZE + 1) == -1);
    CHECK(live_count == 0);
    CHECK(image_load_blob(&im, init, sizeof init) == 0);
    CHECK(im.entry == USER_BASE && live_count == 2);
    CHECK(user_perms(USER_BASE) == (PTE_R | PTE_X | PTE_U));
    CHECK(user_perms(USER_STACK_TOP - PAGE_SIZE) == (PTE_R | PTE_W | PTE_U));
    image_release(&im);
    expect_clean("blob load");
}

static void add_file(const char *name, uint32_t kind, uint32_t flags, int64_t n)
{
    static uint8_t store[MAX_FILES][8192];
    int i = file_count++;

    if (n > 0) {
        memcpy(store[i], fbuf, (size_t)n);
    }
    files[i].name = name;
    files[i].kind = kind;
    files[i].flags = flags;
    files[i].data = store[i];
    files[i].size = n > 0 ? (uint64_t)n : 0;
}

static void expect_refusal(const char *name, const char *reason)
{
    const char *why = NULL;
    struct job *j = load_program(name, 0, &why);

    CHECK(j == NULL);
    if (j == NULL && (why == NULL || strcmp(why, reason) != 0)) {
        printf("FAIL: %s refused with \"%s\", wanted \"%s\"\n", name, why ? why : "(null)", reason);
        failures++;
    }
    expect_clean(name);
}

static int64_t build_small(uint16_t kind, uint32_t flags, int with_import)
{
    static const uint8_t code[32] = { 0x13 };
    struct rvcf_build_segment segs[2] = {
        { 0, sizeof code, flags, code, sizeof code },
        { 0x1000, 0x1000, RVCF_SEG_R | RVCF_SEG_W, NULL, 0 },
    };
    struct rvcf_build_export exp = { "main", 0, "main()" };
    struct rvcf_build_import imp = { "SYSLIB", "Print", "Print(str)", 0x1000 };
    struct rvcf_build_spec spec = {
        .kind = kind, .entry = 0, .image_size = 0x2000,
        .segs = segs, .seg_count = 2, .exps = &exp, .exp_count = 1,
        .imps = with_import ? &imp : NULL, .imp_count = with_import ? 1 : 0,
    };
    return rvcf_build(&spec, fbuf, sizeof fbuf);
}

/* ---- the binder ---- */

/* A module for binder tests: 64 bytes of code at 0 (R X) and a data page at
 * 0x1000 (R W) holding one relocated word at 0x1008. Import slots are at
 * 0x1010, 0x1018, ... in the zero-filled part. */
static int64_t build_module(uint16_t kind, const struct rvcf_build_export *exps, uint32_t nexp,
                            const struct rvcf_build_import *imps, uint32_t nimp)
{
    static uint8_t code[64], data[0x20];

    for (size_t i = 0; i < sizeof code; i++) code[i] = (uint8_t)(i + 1);
    memset(data, 0, sizeof data);
    data[8] = 0x40; /* a relocated word: offset 0x40 from the image base */

    struct rvcf_build_segment segs[2] = {
        { 0, sizeof code, RVCF_SEG_R | RVCF_SEG_X, code, sizeof code },
        { 0x1000, 0x1000, RVCF_SEG_R | RVCF_SEG_W, data, sizeof data },
    };
    static const uint32_t rels[1] = { 0x1008 };
    struct rvcf_build_spec spec = {
        .kind = kind, .entry = 0, .image_size = 0x2000,
        .segs = segs, .seg_count = 2, .exps = exps, .exp_count = nexp,
        .imps = imps, .imp_count = nimp, .rels = rels, .rel_count = 1,
    };
    return rvcf_build(&spec, fbuf, sizeof fbuf);
}

static void add_module(const char *name, uint32_t flags, uint16_t kind,
                       const struct rvcf_build_export *exps, uint32_t nexp,
                       const struct rvcf_build_import *imps, uint32_t nimp)
{
    int64_t n = build_module(kind, exps, nexp, imps, nimp);

    CHECK(n > 0);
    add_file(name, FS_KIND_CODE, flags, n);
}

static void check_slot(uint64_t module_base, uint32_t slot, uint64_t want, const char *what)
{
    uint64_t got = user_word(module_base + slot);

    if (got != want) {
        printf("FAIL: %s: slot holds 0x%lx, wanted 0x%lx\n", what, (unsigned long)got,
               (unsigned long)want);
        failures++;
    }
}

static void expect_load_fails(const char *name, const char *reason)
{
    expect_refusal(name, reason);
}

static const char *const many_libs[9] = { "L0", "L1", "L2", "L3", "L4", "L5", "L6", "L7", "L8" };

static void test_bind(void)
{
    const uint64_t B0 = BIND_LIB_BASE, B1 = BIND_LIB_BASE + BIND_LIB_SPAN;
    const char *why = NULL;

    /* LIBA exports fa; LIBB exports fb and imports LIBA.fa; the program
     * imports LIBB.fb, LIBA.fa and LIBB.fb again (a second slot). */
    struct rvcf_build_export ea = { "fa", 0x10, "fa()" };
    struct rvcf_build_export eb = { "fb", 0x20, "fb()" };
    struct rvcf_build_import ib = { "LIBA", "fa", "fa()", 0x1010 };
    struct rvcf_build_import ip[3] = {
        { "LIBB", "fb", "fb()", 0x1010 },
        { "LIBA", "fa", "fa()", 0x1018 },
        { "LIBB", "fb", "fb()", 0x1020 },
    };
    add_module("LIBA", FS_FLAG_STAMPED, RVCF_KIND_LIBRARY, &ea, 1, NULL, 0);
    add_module("LIBB", FS_FLAG_STAMPED, RVCF_KIND_LIBRARY, &eb, 1, &ib, 1);
    add_module("P1", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, ip, 3);

    reset_counters();
    CHECK(load_program("P1", 0, &why) == &fake_job);
    if (why != NULL && live_count != 7) {
        printf("  why: %s\n", why);
    }
    /* program: code, data, stack; each library once: code, data. */
    CHECK(live_count == 7 && vmap_count == 7);
    check_slot(USER_BASE, 0x1010, B0 + 0x20, "program -> LIBB.fb");
    check_slot(USER_BASE, 0x1018, B1 + 0x10, "program -> LIBA.fa");
    check_slot(USER_BASE, 0x1020, B0 + 0x20, "program -> LIBB.fb (second slot)");
    check_slot(B0, 0x1010, B1 + 0x10, "LIBB -> LIBA.fa");
    check_slot(B0, 0x1008, B0 + 0x40, "LIBB relocation uses its own base");
    check_slot(B1, 0x1008, B1 + 0x40, "LIBA relocation uses its own base");
    CHECK(user_perms(B0) == (PTE_R | PTE_X | PTE_U));
    CHECK(user_perms(B1 + 0x1000) == (PTE_R | PTE_W | PTE_U));
    CHECK(user_byte(B1 + 0x3f) == 0x40 && user_byte(B1 + 0x40) == 0);
    image_release(&last_image);
    expect_clean("a bound program");

    /* A cycle: CYA imports CYB.cb and CYB imports CYA.ca. */
    struct rvcf_build_export eca = { "ca", 0x10, "ca()" }, ecb = { "cb", 0x28, "cb()" };
    struct rvcf_build_import ica = { "CYB", "cb", "cb()", 0x1010 };
    struct rvcf_build_import icb = { "CYA", "ca", "ca()", 0x1010 };
    struct rvcf_build_import ipc = { "CYA", "ca", "ca()", 0x1010 };
    add_module("CYA", FS_FLAG_STAMPED, RVCF_KIND_LIBRARY, &eca, 1, &ica, 1);
    add_module("CYB", FS_FLAG_STAMPED, RVCF_KIND_LIBRARY, &ecb, 1, &icb, 1);
    add_module("PC", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, &ipc, 1);
    CHECK(load_program("PC", 0, &why) == &fake_job);
    CHECK(live_count == 7 && vmap_count == 7);
    check_slot(USER_BASE, 0x1010, B0 + 0x10, "program -> CYA.ca");
    check_slot(B0, 0x1010, B1 + 0x28, "CYA -> CYB.cb");
    check_slot(B1, 0x1010, B0 + 0x10, "CYB -> CYA.ca");
    image_release(&last_image);
    expect_clean("an import cycle");

    /* A failed allocation or map at any point leaves nothing behind. */
    for (int kind = 0; kind < 2; kind++) {
        for (int k = 1; k <= 9; k++) {
            reset_counters();
            if (kind == 0) {
                fail_alloc_at = k;
            } else {
                fail_map_at = k;
            }
            struct job *j = load_program("P1", 0, &why);

            if (k <= 7) {
                if (j != NULL) {
                    printf("FAIL: bound program loaded though %s %d failed\n",
                           kind == 0 ? "allocation" : "map", k);
                    failures++;
                    image_release(&last_image);
                }
            } else {
                CHECK(j == &fake_job);
                image_release(&last_image);
            }
            expect_clean("a failure while binding");
        }
    }
    reset_counters();

    /* Refusals, each for the right reason. */
    struct rvcf_build_import bad_entry = { "LIBA", "nothing", "x()", 0x1010 };
    struct rvcf_build_import bad_sig = { "LIBA", "fa", "fa(int)", 0x1010 };
    struct rvcf_build_import raw = { "RAWLIB", "f", "f()", 0x1010 };
    struct rvcf_build_import prog_as_lib = { "P1", "f", "f()", 0x1010 };
    struct rvcf_build_import missing = { "NOPE", "f", "f()", 0x1010 };
    struct rvcf_build_import longname = {
        "L123456789012345678901234567890123456789012345678", "f", "f()", 0x1010 };
    struct rvcf_build_import big = { "BIGLIB", "f", "f()", 0x1010 };
    struct rvcf_build_export ef = { "f", 0x10, "f()" };

    add_module("RAWLIB", 0, RVCF_KIND_LIBRARY, &ef, 1, NULL, 0);
    add_module("PBADENTRY", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, &bad_entry, 1);
    add_module("PBADSIG", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, &bad_sig, 1);
    add_module("PRAW", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, &raw, 1);
    add_module("PPROG", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, &prog_as_lib, 1);
    add_module("PMISSING", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, &missing, 1);
    add_module("PLONG", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, &longname, 1);
    add_module("PBIG", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, &big, 1);
    add_file("BIGLIB", FS_KIND_CODE, FS_FLAG_STAMPED, 0);
    files[file_count - 1].size = LOAD_MAX_LIB + 1;

    expect_load_fails("PBADENTRY", "LIBA has no entry nothing");
    expect_load_fails("PBADSIG",
        "LIBA.fa: signature mismatch (the caller was compiled against a different version)");
    expect_load_fails("PRAW", "library RAWLIB: no compiler stamp; refusing to run it");
    expect_load_fails("PPROG", "library P1: not a library");
    expect_load_fails("PMISSING", "library NOPE: no such file");
    expect_load_fails("PLONG", "library name too long");
    expect_load_fails("PBIG", "library BIGLIB: file is too large for the loader");

    /* A library whose own import does not match is refused too. */
    struct rvcf_build_import lib_bad = { "LIBA", "fa", "fa(int)", 0x1010 };
    add_module("LIBBAD", FS_FLAG_STAMPED, RVCF_KIND_LIBRARY, &ef, 1, &lib_bad, 1);
    struct rvcf_build_import via = { "LIBBAD", "f", "f()", 0x1010 };
    add_module("PVIA", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, &via, 1);
    expect_load_fails("PVIA",
        "LIBA.fa: signature mismatch (the caller was compiled against a different version)");

    /* Eight libraries are the most a job may use; nine are refused. */
    struct rvcf_build_import many[9];
    for (int i = 0; i < 9; i++) {
        add_module(many_libs[i], FS_FLAG_STAMPED, RVCF_KIND_LIBRARY, &ef, 1, NULL, 0);
        many[i] = (struct rvcf_build_import){ many_libs[i], "f", "f()", 0x1010 + 8u * (uint32_t)i };
    }
    add_module("P8", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, many, 8);
    add_module("P9", FS_FLAG_STAMPED, RVCF_KIND_PROGRAM, NULL, 0, many, 9);
    CHECK(load_program("P8", 0, &why) == &fake_job);
    CHECK(vmap_count == 3 + 8 * 2);
    for (uint32_t i = 0; i < 8; i++) {
        check_slot(USER_BASE, 0x1010 + 8 * i,
                   BIND_LIB_BASE + i * BIND_LIB_SPAN + 0x10, "one of eight libraries");
    }
    image_release(&last_image);
    expect_clean("eight libraries");
    expect_load_fails("P9", "too many libraries");
}


static void test_load_program(void)
{
    int64_t n;
    const char *why = NULL;

    n = build_small(RVCF_KIND_PROGRAM, RVCF_SEG_R | RVCF_SEG_X, 0);
    add_file("OK", FS_KIND_CODE, FS_FLAG_STAMPED, n);
    add_file("NOSTAMP", FS_KIND_CODE, 0, n);
    add_file("DATA", FS_KIND_DATA, FS_FLAG_STAMPED, n);
    add_file("SHORT", FS_KIND_CODE, FS_FLAG_STAMPED, n);

    fbuf[0] ^= 0xff;
    add_file("CORRUPT", FS_KIND_CODE, FS_FLAG_STAMPED, n);
    {
        struct rvcf_file f;
        const char *msg = rvcf_open(fbuf, (uint64_t)n, &f);

        CHECK(msg != NULL);
        if (msg != NULL) {
            expect_refusal("CORRUPT", msg);
        }
    }

    n = build_small(RVCF_KIND_PROGRAM, RVCF_SEG_R | RVCF_SEG_W | RVCF_SEG_X, 0);
    add_file("WX", FS_KIND_CODE, FS_FLAG_STAMPED, n);
    {
        struct rvcf_file f;
        const char *msg = rvcf_open(fbuf, (uint64_t)n, &f);

        CHECK(msg != NULL);
        if (msg != NULL) {
            expect_refusal("WX", msg);
        }
    }

    n = build_small(RVCF_KIND_PROGRAM, RVCF_SEG_R | RVCF_SEG_X, 1);
    add_file("IMPORT", FS_KIND_CODE, FS_FLAG_STAMPED, n);
    n = build_small(RVCF_KIND_LIBRARY, RVCF_SEG_R | RVCF_SEG_X, 0);
    add_file("LIB", FS_KIND_CODE, FS_FLAG_STAMPED, n);

    add_file("HUGE", FS_KIND_CODE, FS_FLAG_STAMPED, 0);
    files[file_count - 1].size = LOAD_MAX_FILE + 1;

    expect_refusal("MISSING", "no such file");
    expect_refusal("DATA", "not a code file");
    expect_refusal("NOSTAMP", LOAD_ERR_NOSTAMP);
    expect_refusal("IMPORT", "library SYSLIB: no such file");
    expect_refusal("LIB", "a library cannot be run as a program");
    expect_refusal("HUGE", "file is too large for the loader");

    short_read = 1;
    expect_refusal("SHORT", "could not read the file");
    short_read = 0;

    /* The good one loads, and a missing why pointer is allowed. */
    reset_counters();
    CHECK(load_program("OK", 7, &why) == &fake_job);
    CHECK(live_count == 3 && vmap_count == 3); /* code, data, stack */
    image_release(&last_image);
    expect_clean("OK");
    CHECK(load_program("OK", 7, NULL) == &fake_job);
    image_release(&last_image);
    CHECK(load_program("NOSTAMP", 0, NULL) == NULL);

    /* Out of memory while loading is reported, and leaves nothing behind. */
    reset_counters();
    fail_alloc_at = 2;
    CHECK(load_program("OK", 0, &why) == NULL);
    CHECK(why != NULL && strcmp(why, "out of memory or no free job slot") == 0);
    expect_clean("an out-of-memory load");
    reset_counters();
}

static void test_heap(void)
{
    struct image im;
    uint64_t a, b, c, used;

    reset_counters();
    image_init(&im, (pagetable_t)0x1000);
    CHECK(image_heap_alloc(&im, 0) == 0);                  /* nothing to give */
    CHECK(image_heap_alloc(&im, IMAGE_HEAP_MAX + 1) == 0); /* more than can ever fit */
    CHECK(live_count == 0 && im.map_count == 0);

    a = image_heap_alloc(&im, 1);
    CHECK(a == IMAGE_HEAP_BASE && live_count == 1 && im.map_count == 1);
    CHECK(user_perms(a) == (PTE_R | PTE_W | PTE_U));
    b = image_heap_alloc(&im, 24); /* 16-byte steps, the same page */
    CHECK(b == a + 16 && live_count == 1);
    c = image_heap_alloc(&im, PAGE_SIZE); /* reaches into the second page */
    CHECK(c == a + 48 && live_count == 2 && im.map_count == 1);
    for (uint64_t i = 0; i < PAGE_SIZE; i += 512) {
        CHECK(user_byte(c + i) == 0);
    }
    CHECK(image_heap_alloc(&im, 3 * PAGE_SIZE) == c + PAGE_SIZE);
    CHECK(live_count == 5 && im.map_count == 1);

    /* out of memory half way: nothing is handed out, the pages already mapped stay */
    used = im.heap_used;
    alloc_calls = 0;
    fail_alloc_at = 2;
    CHECK(image_heap_alloc(&im, 4 * PAGE_SIZE) == 0);
    fail_alloc_at = 0;
    CHECK(im.heap_used == used && live_count == 6);
    CHECK(image_heap_alloc(&im, 16) == IMAGE_HEAP_BASE + used && live_count == 6);

    /* the limit */
    CHECK(image_heap_alloc(&im, IMAGE_HEAP_MAX) == 0 && live_count == 6);
    image_release(&im);
    expect_clean("heap");
    CHECK(im.heap_map == 0 && im.heap_used == 0);

    /* the map table is full: no heap can be started */
    image_init(&im, (pagetable_t)0x1000);
    im.map_count = IMAGE_MAX_MAPS;
    CHECK(image_heap_alloc(&im, 16) == 0 && live_count == 0);
    im.map_count = 0;

    /* a failed mapping is undone */
    map_calls = 0;
    fail_map_at = 1;
    CHECK(image_heap_alloc(&im, 16) == 0 && live_count == 0 && im.heap_used == 0);
    fail_map_at = 0;
    CHECK(image_heap_alloc(&im, 16) == IMAGE_HEAP_BASE && live_count == 1);
    image_release(&im);
    expect_clean("heap, failed mapping");
}

int main(void)
{
    int64_t n = build_main();

    printf("main test file: %ld bytes\n", (long)n);
    CHECK(n > 0);
    test_main_load(n);
    test_failure_injection();
    test_add_region();
    test_heap();
    test_load_program();
    test_bind();

    if (failures == 0) {
        printf("loader host test: all checks passed\n");
        return 0;
    }
    printf("loader host test: %d failure(s)\n", failures);
    return 1;
}
