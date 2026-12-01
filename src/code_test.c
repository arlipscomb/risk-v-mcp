/* Boot-time test of the loader. Builds code files the way a compiler's back
 * end would, stores them in the file system, and runs or refuses them. Needs
 * a mounted file system. Leaves no files behind. */

#include <stddef.h>
#include <stdint.h>

#include "codefile.h"
#include "console.h"
#include "fs.h"
#include "job.h"
#include "load.h"
#include "mem.h"
#include "panic.h"
#include "pmm.h"

extern const unsigned char user_hello_start[];
extern const unsigned char user_hello_end[];
extern const unsigned char user_reloc_start[];
extern const unsigned char user_reloc_data[];
extern const unsigned char user_reloc_end[];

extern const unsigned char user_putc_start[];
extern const unsigned char user_putc_end[];
extern const unsigned char user_twice_start[];
extern const unsigned char user_twice_data[];
extern const unsigned char user_twice_end[];
extern const unsigned char user_bind_start[];
extern const unsigned char user_bind_data[];
extern const unsigned char user_bind_end[];
extern const unsigned char user_sys_start[];
extern const unsigned char user_sys_end[];

static uint8_t file_buf[16384] __attribute__((aligned(16)));
static int failures;

static const char *const names[] = {
    "BIN/TSTHELLO", "BIN/RELOC", "BIN/NOSTAMP", "BIN/TAMPER", "BIN/BADMAGIC",
    "BIN/WX", "BIN/IMPORT", "BIN/LIB", "BIN/DATA",
    "LIB/PUTC", "LIB/TWICE", "LIB/RAW", "BIN/BIND", "BIN/BADSIG",
    "BIN/NOENTRY", "BIN/RAWUSER", "BIN/PROGLIB",
    "BIN/SYSPLAIN", "BIN/SYSTEST", "TMP/STAMPME", "TMP/GARBAGE", "TMP/F1",
};

#define SIG_PUT      "Put(char):char"
#define SIG_PUTTWICE "PutTwice(char):char"

enum { STAMP = 1, NO_STAMP = 0 };

static void check(int ok, const char *what)
{
    if (ok) {
        con_ok("%s", what);
    } else {
        con_fail("%s", what);
        failures++;
    }
}

/* Store n bytes of file_buf as a file of the given kind. */
static int put_file(const char *name, uint32_t kind, int64_t n, int stamp)
{
    if (n <= 0) {
        return -1;
    }
    if (fs_lookup(name) >= 0) {
        fs_remove(name);
    }
    int ino = fs_create(name, kind, 0);
    if (ino < 0) {
        return ino;
    }
    if (fs_write(ino, 0, file_buf, (uint64_t)n) != n) {
        return -1;
    }
    if (stamp) {
        return fs_stamp(ino);
    }
    return 0;
}

/* One-segment program: the hello blob, entry at its first byte. */
static int64_t build_hello(uint16_t kind, uint32_t flags, int with_import)
{
    uint32_t size = (uint32_t)(user_hello_end - user_hello_start);
    struct rvcf_build_segment segs[2] = {
        { .vaddr = 0, .memsz = size, .flags = flags,
          .data = user_hello_start, .filesz = size },
        { .vaddr = RVCF_PAGE, .memsz = RVCF_PAGE,
          .flags = RVCF_SEG_R | RVCF_SEG_W, .data = NULL, .filesz = 0 },
    };
    struct rvcf_build_export exp = { "main", 0, "main()" };
    struct rvcf_build_import imp = { "SYSLIB", "Print", "Print(str)", RVCF_PAGE };
    struct rvcf_build_spec spec = {
        .kind = kind, .entry = kind == RVCF_KIND_PROGRAM ? 0 : 0,
        .image_size = 2 * RVCF_PAGE, .stack_size = 0,
        .segs = segs, .seg_count = 2, .exps = &exp, .exp_count = 1,
        .imps = with_import ? &imp : NULL, .imp_count = with_import ? 1 : 0,
        .rels = NULL, .rel_count = 0,
    };
    return rvcf_build(&spec, file_buf, sizeof file_buf);
}

/* Two pages (code, then data with a relocated word) and a two-page stack. */
static int64_t build_reloc(void)
{
    uint32_t data_size = (uint32_t)(user_reloc_end - user_reloc_data);
    struct rvcf_build_segment segs[2] = {
        { .vaddr = 0, .memsz = RVCF_PAGE, .flags = RVCF_SEG_R | RVCF_SEG_X,
          .data = user_reloc_start, .filesz = RVCF_PAGE },
        { .vaddr = RVCF_PAGE, .memsz = RVCF_PAGE,
          .flags = RVCF_SEG_R | RVCF_SEG_W,
          .data = user_reloc_data, .filesz = data_size },
    };
    struct rvcf_build_export exp = { "main", 0, "main()" };
    static const uint32_t rels[1] = { RVCF_PAGE };
    struct rvcf_build_spec spec = {
        .kind = RVCF_KIND_PROGRAM, .entry = 0, .image_size = 2 * RVCF_PAGE,
        .stack_size = 2 * RVCF_PAGE,
        .segs = segs, .seg_count = 2, .exps = &exp, .exp_count = 1,
        .imps = NULL, .imp_count = 0, .rels = rels, .rel_count = 1,
    };
    return rvcf_build(&spec, file_buf, sizeof file_buf);
}

/* A library with one code page and no data: user_putc, exporting Put. */
static int64_t build_putc_lib(void)
{
    uint32_t size = (uint32_t)(user_putc_end - user_putc_start);
    struct rvcf_build_segment seg = { .vaddr = 0, .memsz = size,
        .flags = RVCF_SEG_R | RVCF_SEG_X, .data = user_putc_start, .filesz = size };
    struct rvcf_build_export exp = { "Put", 0, SIG_PUT };
    struct rvcf_build_spec spec = {
        .kind = RVCF_KIND_LIBRARY, .entry = 0, .image_size = RVCF_PAGE,
        .segs = &seg, .seg_count = 1, .exps = &exp, .exp_count = 1,
    };
    return rvcf_build(&spec, file_buf, sizeof file_buf);
}

/* A two-page module: code, then a data page holding one import slot. The
 * module exports exp_name (if not NULL) at offset 0 and imports one entry. */
static int64_t build_slot_module(uint16_t kind, const unsigned char *code,
                                 const unsigned char *data, uint32_t data_size,
                                 const char *exp_name, const char *exp_sig,
                                 const char *lib, const char *entry, const char *sig)
{
    struct rvcf_build_segment segs[2] = {
        { .vaddr = 0, .memsz = RVCF_PAGE, .flags = RVCF_SEG_R | RVCF_SEG_X,
          .data = code, .filesz = RVCF_PAGE },
        { .vaddr = RVCF_PAGE, .memsz = RVCF_PAGE, .flags = RVCF_SEG_R | RVCF_SEG_W,
          .data = data, .filesz = data_size },
    };
    struct rvcf_build_export exp = { exp_name, 0, exp_sig };
    struct rvcf_build_import imp = { lib, entry, sig, RVCF_PAGE };
    struct rvcf_build_spec spec = {
        .kind = kind, .entry = 0, .image_size = 2 * RVCF_PAGE,
        .segs = segs, .seg_count = 2,
        .exps = exp_name != NULL ? &exp : NULL, .exp_count = exp_name != NULL ? 1 : 0,
        .imps = &imp, .imp_count = 1,
    };
    return rvcf_build(&spec, file_buf, sizeof file_buf);
}

static int64_t build_twice_lib(void)
{
    return build_slot_module(RVCF_KIND_LIBRARY, user_twice_start, user_twice_data,
                             (uint32_t)(user_twice_end - user_twice_data),
                             "PutTwice", SIG_PUTTWICE, "LIB/PUTC", "Put", SIG_PUT);
}

/* The user_bind program, importing (lib, entry, sig). */
static int64_t build_bind_prog(const char *lib, const char *entry, const char *sig)
{
    return build_slot_module(RVCF_KIND_PROGRAM, user_bind_start, user_bind_data,
                             (uint32_t)(user_bind_end - user_bind_data),
                             NULL, NULL, lib, entry, sig);
}

/* The system call test program: one X segment, entry at its first byte. */
static int64_t build_sys_prog(void)
{
    uint32_t size = (uint32_t)(user_sys_end - user_sys_start);
    struct rvcf_build_segment seg = { .vaddr = 0, .memsz = size,
        .flags = RVCF_SEG_R | RVCF_SEG_X, .data = user_sys_start, .filesz = size };
    struct rvcf_build_export exp = { "main", 0, "main()" };
    struct rvcf_build_spec spec = {
        .kind = RVCF_KIND_PROGRAM, .entry = 0, .image_size = RVCF_PAGE, .stack_size = 0,
        .segs = &seg, .seg_count = 1, .exps = &exp, .exp_count = 1,
    };
    return rvcf_build(&spec, file_buf, sizeof file_buf);
}

/* Run a program with an argument; it must exit with code 0. The system call
 * test exits with the number of the check that failed. */
static void run_sys(const char *name, uint64_t arg)
{
    const char *why = NULL;
    struct job *j = load_program(name, arg, &why);

    if (j == NULL) {
        con_fail("%s: refused: %s", name, why != NULL ? why : "?");
        failures++;
        return;
    }
    sched_run();
    if (job_last_exit_code() == 0) {
        con_ok("%s (mode %d): every system call check held", name, (int)arg);
    } else {
        con_fail("%s (mode %d): system call check %d failed", name, (int)arg,
                 (int)job_last_exit_code());
        failures++;
    }
}

static int streq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* Load by name, run it, and check it exited with code 0. */
static void run_expect_ok(const char *name)
{
    const char *why = NULL;
    struct job *j = load_program(name, 0, &why);

    if (j == NULL) {
        con_fail("%s: refused: %s", name, why != NULL ? why : "?");
        failures++;
        return;
    }
    kprintf("  %s: ", name);
    sched_run();
    kprintf("\n");
    check(job_last_exit_code() == 0, "it exited with code 0");
}

static void expect_refused(const char *name, const char *reason)
{
    const char *why = NULL;
    struct job *j = load_program(name, 0, &why);

    if (j != NULL) {
        sched_run();
        con_fail("%s: was run, but should have been refused", name);
        failures++;
    } else if (why == NULL || !streq(why, reason)) {
        con_fail("%s: refused for the wrong reason: %s", name,
                 why != NULL ? why : "?");
        failures++;
    } else {
        con_ok("%s refused: %s", name, why);
    }
}

/* The message rvcf_open gives for the bytes now in file_buf. */
static const char *open_message(int64_t n)
{
    struct rvcf_file f;

    return rvcf_open(file_buf, (uint64_t)n, &f);
}

void code_selftest(void)
{
    uint64_t pages_before = pmm_free_pages();
    uint32_t blocks_before = fs_free_blocks();
    int64_t n;

    con_section("loader");

    if ((uint64_t)(user_reloc_data - user_reloc_start) != RVCF_PAGE) {
        panic("code_selftest: the reloc blob's data page is not at +4096");
    }

    /* Programs that must run. */
    n = build_hello(RVCF_KIND_PROGRAM, RVCF_SEG_R | RVCF_SEG_X, 0);
    check(put_file("BIN/TSTHELLO", FS_KIND_CODE, n, STAMP) == 0, "stored BIN/TSTHELLO");
    run_expect_ok("BIN/TSTHELLO");

    n = build_reloc();
    check(put_file("BIN/RELOC", FS_KIND_CODE, n, STAMP) == 0, "stored BIN/RELOC");
    run_expect_ok("BIN/RELOC");

    /* Files that must be refused, each for the right reason. */
    n = build_hello(RVCF_KIND_PROGRAM, RVCF_SEG_R | RVCF_SEG_X, 0);
    put_file("BIN/NOSTAMP", FS_KIND_CODE, n, NO_STAMP);
    expect_refused("BIN/NOSTAMP", LOAD_ERR_NOSTAMP);

    /* A stamped file loses its stamp when anyone changes it. */
    put_file("BIN/TAMPER", FS_KIND_CODE, n, STAMP);
    {
        int ino = fs_lookup("BIN/TAMPER");
        uint8_t b = file_buf[0];

        check(ino >= 0 && fs_write(ino, 0, &b, 1) == 1, "rewrote one byte");
    }
    expect_refused("BIN/TAMPER", LOAD_ERR_NOSTAMP);

    file_buf[0] ^= 0xff; /* breaks the magic number */
    put_file("BIN/BADMAGIC", FS_KIND_CODE, n, STAMP);
    {
        const char *msg = open_message(n);

        if (msg == NULL) {
            panic("code_selftest: a corrupt file passed rvcf_open");
        }
        expect_refused("BIN/BADMAGIC", msg);
    }

    n = build_hello(RVCF_KIND_PROGRAM, RVCF_SEG_R | RVCF_SEG_W | RVCF_SEG_X, 0);
    put_file("BIN/WX", FS_KIND_CODE, n, STAMP);
    {
        const char *msg = open_message(n);

        if (msg == NULL) {
            panic("code_selftest: a W+X file passed rvcf_open");
        }
        expect_refused("BIN/WX", msg);
    }

    n = build_hello(RVCF_KIND_PROGRAM, RVCF_SEG_R | RVCF_SEG_X, 1);
    put_file("BIN/IMPORT", FS_KIND_CODE, n, STAMP);
    expect_refused("BIN/IMPORT", "library SYSLIB: no such file");

    /* Binding: a program calls a library that calls another library. */
    if ((uint64_t)(user_twice_data - user_twice_start) != RVCF_PAGE ||
        (uint64_t)(user_bind_data - user_bind_start) != RVCF_PAGE) {
        panic("code_selftest: a binder blob's data page is not at +4096");
    }
    check(put_file("LIB/PUTC", FS_KIND_CODE, build_putc_lib(), STAMP) == 0, "stored LIB/PUTC");
    check(put_file("LIB/TWICE", FS_KIND_CODE, build_twice_lib(), STAMP) == 0, "stored LIB/TWICE");
    n = build_bind_prog("LIB/TWICE", "PutTwice", SIG_PUTTWICE);
    check(put_file("BIN/BIND", FS_KIND_CODE, n, STAMP) == 0, "stored BIN/BIND");
    run_expect_ok("BIN/BIND");

    n = build_bind_prog("LIB/TWICE", "PutTwice", "PutTwice(int):int");
    put_file("BIN/BADSIG", FS_KIND_CODE, n, STAMP);
    expect_refused("BIN/BADSIG",
        "LIB/TWICE.PutTwice: signature mismatch (the caller was compiled against a different version)");

    n = build_bind_prog("LIB/TWICE", "Nope", SIG_PUTTWICE);
    put_file("BIN/NOENTRY", FS_KIND_CODE, n, STAMP);
    expect_refused("BIN/NOENTRY", "LIB/TWICE has no entry Nope");

    put_file("LIB/RAW", FS_KIND_CODE, build_putc_lib(), NO_STAMP);
    n = build_bind_prog("LIB/RAW", "Put", SIG_PUT);
    put_file("BIN/RAWUSER", FS_KIND_CODE, n, STAMP);
    expect_refused("BIN/RAWUSER", "library LIB/RAW: " LOAD_ERR_NOSTAMP);

    n = build_bind_prog("BIN/TSTHELLO", "main", "main()");
    put_file("BIN/PROGLIB", FS_KIND_CODE, n, STAMP);
    expect_refused("BIN/PROGLIB", "library BIN/TSTHELLO: not a library");

    n = build_hello(RVCF_KIND_LIBRARY, RVCF_SEG_R | RVCF_SEG_X, 0);
    put_file("BIN/LIB", FS_KIND_CODE, n, STAMP);
    expect_refused("BIN/LIB", "a library cannot be run as a program");

    put_file("BIN/DATA", FS_KIND_DATA, n, NO_STAMP);
    expect_refused("BIN/DATA", "not a code file");

    expect_refused("BIN/NOSUCH", "no such file");

    /* System calls: an ordinary job, then a job started from a compiler file. */
    n = build_hello(RVCF_KIND_PROGRAM, RVCF_SEG_R | RVCF_SEG_X, 0);
    put_file("BIN/NOSTAMP", FS_KIND_CODE, n, NO_STAMP);
    n = build_sys_prog();
    check(put_file("BIN/SYSPLAIN", FS_KIND_CODE, n, STAMP) == 0, "stored BIN/SYSPLAIN");
    check(put_file("BIN/SYSTEST", FS_KIND_CODE, n, STAMP) == 0 &&
          fs_set_compiler(fs_lookup("BIN/SYSTEST")) == FS_OK, "stored BIN/SYSTEST as a compiler");
    n = build_hello(RVCF_KIND_PROGRAM, RVCF_SEG_R | RVCF_SEG_X, 0);
    put_file("TMP/STAMPME", FS_KIND_CODE, n, NO_STAMP);
    {
        int ino = fs_create("TMP/GARBAGE", FS_KIND_CODE, 0);
        static const char junk[] = "this is not code";

        if (ino >= 0) {
            fs_write(ino, 0, junk, sizeof junk);
        }
    }
    run_sys("BIN/SYSPLAIN", 0);
    run_sys("BIN/SYSTEST", 1);
    {
        struct fs_info info;
        int ino = fs_lookup("TMP/STAMPME");

        check(ino >= 0 && fs_stat(ino, &info) == FS_OK && (info.flags & FS_FLAG_STAMPED) != 0,
              "the compiler job stamped TMP/STAMPME");
        ino = fs_lookup("TMP/GARBAGE");
        check(ino >= 0 && fs_stat(ino, &info) == FS_OK && (info.flags & FS_FLAG_STAMPED) == 0,
              "and refused to stamp TMP/GARBAGE");
        ino = fs_lookup("BIN/SYSTEST");
        check(ino >= 0 && fs_write(ino, 0, "x", 1) == 1 && fs_stat(ino, &info) == FS_OK &&
              (info.flags & (FS_FLAG_STAMPED | FS_FLAG_COMPILER)) == 0,
              "rewriting a compiler file removes stamp and compiler attribute");
    }

    /* Clean up, then check that nothing leaked. */
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (fs_lookup(names[i]) >= 0) {
            fs_remove(names[i]);
        }
    }
    check(pmm_free_pages() == pages_before, "all job memory returned");
    check(fs_free_blocks() == blocks_before, "all test files removed");

    if (failures != 0) {
        con_fail("%d loader check(s) failed", failures);
    }
}
