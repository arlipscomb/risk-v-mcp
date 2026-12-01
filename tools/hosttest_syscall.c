/* Host-side check of the system call layer (not part of the kernel).
 *
 * This runs the real syscall.c, sysfile.c, uaccess.c, load.c and fs.c. What is
 * replaced: the block device (a RAM disk), the UART (captured), the job
 * functions (a fake current job), and the page tables (a fake user address
 * space with read-write, read-only and unmapped pages). A test makes a system
 * call by filling in a trap frame and calling syscall_dispatch, exactly as the
 * trap handler does. */

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blk.h"
#include "codefile.h"
#include "fs.h"
#include "job.h"
#include "event.h"
#include "load.h"
#include "memlayout.h"
#include "sysfile.h"
#include "syscall.h"
#include "uaccess.h"
#include "vm.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define EQ(a, b) do { long long x_ = (long long)(a), y_ = (long long)(b); \
    if (x_ != y_) { printf("FAIL line %d: %s is %lld, wanted %lld\n", __LINE__, #a, x_, y_); failures++; } } while (0)

/* ---- RAM disk ---- */

#define DISK_SECTORS 2048 /* 1 MiB */
static uint8_t disk[DISK_SECTORS * BLK_SECTOR_SIZE];

int blk_init(void) { return 0; }
uint64_t blk_sector_count(void) { return DISK_SECTORS; }
int blk_read_only(void) { return 0; }

int blk_read(uint64_t sector, void *buf, uint32_t count)
{
    if (sector + count > DISK_SECTORS) {
        return -1;
    }
    memcpy(buf, disk + sector * BLK_SECTOR_SIZE, (size_t)count * BLK_SECTOR_SIZE);
    return 0;
}

int blk_write(uint64_t sector, const void *buf, uint32_t count)
{
    if (sector + count > DISK_SECTORS) {
        return -1;
    }
    memcpy(disk + sector * BLK_SECTOR_SIZE, buf, (size_t)count * BLK_SECTOR_SIZE);
    return 0;
}

/* ---- captured console ---- */

static char out[8192];
static size_t out_len;

/* console input: a script of bytes; once it runs out, a wait is a test bug */
static const char *in_script;

int uart_getc(void)
{
    if (in_script == NULL || *in_script == '\0') {
        return -1;
    }
    return (unsigned char)*in_script++;
}

void uart_putc(char c)
{
    if (out_len + 1 < sizeof out) {
        out[out_len++] = c;
        out[out_len] = '\0';
    }
}

/* The transmit queue: a room of tx_room bytes that only a "wait" (a call of
 * job_block_console) or a flush refills, to one test's liking. tx_room < 0
 * means unlimited. */
static long tx_room = -1;
static long tx_refill;       /* room a wait gives */
static unsigned flushes;
static unsigned long tx_queued;

unsigned uart_tx_space(void)
{
    return tx_room < 0 ? 100000u : (unsigned)tx_room;
}

int uart_tx_put(uint8_t b)
{
    if (tx_room == 0) {
        return -1;
    }
    if (tx_room > 0) {
        tx_room--;
    }
    tx_queued++;
    uart_putc((char)b);
    return 0;
}

void uart_flush(void)
{
    flushes++;
    tx_room = tx_refill;
}

/* ---- fake user address space ---- */

#define U0 USER_BASE
struct fpage {
    uint64_t va;
    uint8_t *mem;
    uint64_t perms;
};
static struct fpage fpages[64];
static int fpage_count;

static void map_user(uint64_t va, int count, uint64_t perms)
{
    for (int i = 0; i < count; i++) {
        fpages[fpage_count].va = va + (uint64_t)i * 4096;
        fpages[fpage_count].mem = aligned_alloc(4096, 4096);
        fpages[fpage_count].perms = perms;
        memset(fpages[fpage_count].mem, 0, 4096);
        fpage_count++;
    }
}

static struct fpage *fp_find(uint64_t va)
{
    for (int i = 0; i < fpage_count; i++) {
        if (fpages[i].va == (va & ~4095ULL)) {
            return &fpages[i];
        }
    }
    return NULL;
}

uint64_t vm_user_pa(pagetable_t pt, uint64_t va, uint64_t perms)
{
    (void)pt;
    if (va < USER_BASE || va >= USER_TOP) {
        return 0;
    }
    struct fpage *p = fp_find(va);
    uint64_t need = PTE_R | perms;

    if (p == NULL || (p->perms & need) != need) {
        return 0;
    }
    return (uint64_t)(uintptr_t)p->mem + (va & 4095);
}

static void put_user(uint64_t va, const void *data, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        fp_find(va + i)->mem[(va + i) & 4095] = ((const uint8_t *)data)[i];
    }
}

static void get_user(uint64_t va, void *data, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        ((uint8_t *)data)[i] = fp_find(va + i)->mem[(va + i) & 4095];
    }
}

static uint64_t put_str(uint64_t va, const char *s)
{
    put_user(va, s, strlen(s));
    return strlen(s);
}

/* ---- fake jobs ---- */

static struct job caller;

/* image_heap_alloc is tested with the loader; here only that SYS_NEW passes the size on. */
static uint64_t heap_asked;
static struct image *heap_image;

uint64_t image_heap_alloc(struct image *im, uint64_t size)
{
    heap_image = im;
    heap_asked = size;
    return size == 0 ? 0 : 0x140000000UL + size;
}
/* The array calls are tested with array.c (tools/hosttest_array.c); here only that the dispatcher
 * passes the arguments on, and reads the name from user memory when there is one. */
static struct {
    int calls;
    int named;
    char name[FS_NAME_MAX + 1];
    uint64_t flags, n, h;
} arr;

int64_t array_open(struct job *j, const char *name, uint64_t flags, uint64_t n)
{
    (void)j;
    arr.calls++;
    arr.named = name != NULL;
    if (name != NULL) {
        strcpy(arr.name, name);
    }
    arr.flags = flags;
    arr.n = n;
    return 5;
}

int64_t array_resize(struct job *j, uint64_t h, uint64_t n)
{
    (void)j;
    arr.h = h;
    arr.n = n;
    return 6;
}

int64_t array_close(struct job *j, uint64_t h)
{
    (void)j;
    arr.h = h;
    return 7;
}

void array_release_all(struct job *j)
{
    (void)j;
}

int array_is_window(uint64_t va)
{
    (void)va;
    return 0;
}

static struct job child;
static int yields;
static jmp_buf exit_jmp;
static int64_t exited_with;
static int wait_result;
static int64_t wait_code;
static int create_fails;
static const char *create_why;

struct job *job_current(void) { return &caller; }
void job_yield(void) { yields++; }
unsigned job_cpu_index(void) { return 3; }
uint64_t timer_ticks(void) { return 1234; }

static int blocks;

void job_block_console(void)
{
    if (tx_room >= 0) { /* a writer waiting for the transmit interrupt */
        tx_room = tx_refill;
        blocks++;
        return;
    }
    if (++blocks > 1000) {
        printf("FAIL: a read is waiting for console input that never comes\n");
        exit(1);
    }
}

int jobtab_wake_console(void) { return 0; }

/* Events: the real event.c runs; the parts that switch jobs are stand-ins. */
static unsigned event_wakes;
static uint32_t event_woken;
static int64_t event_wait_ms;

int jobtab_wake_event(uint32_t index)
{
    event_wakes++;
    event_woken = index;
    return 0;
}

int job_event_wait(uint64_t h, int64_t ms)
{
    uint32_t index;
    int r = ev_take(&caller, h, &index);

    event_wait_ms = ms;
    if (r < 0) {
        return r;
    }
    return r == 1 ? 0 : E_TIMEOUT; /* the real one would switch away and wait */
}

void job_exit(int64_t code)
{
    exited_with = code;
    longjmp(exit_jmp, 1);
}

int job_wait(uint32_t id, int64_t *code)
{
    (void)id;
    *code = wait_code;
    return wait_result;
}

struct job *job_create_image(const struct rvcf_file *f, uint64_t arg, const char **why)
{
    (void)f;
    if (create_fails) {
        *why = create_why;
        return NULL;
    }
    memset(&child, 0, sizeof child);
    child.id = 9;
    child.arg = arg;
    return &child;
}

/* ---- making a system call ---- */

static struct trap_frame tf;

static int64_t sc(uint64_t num, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    memset(&tf, 0, sizeof tf);
    tf.regs[17] = num;
    tf.regs[10] = a0;
    tf.regs[11] = a1;
    tf.regs[12] = a2;
    tf.regs[13] = a3;
    tf.regs[14] = a4;
    syscall_dispatch(&tf);
    return (int64_t)tf.regs[10];
}

#define S0(n) sc(n, 0, 0, 0, 0, 0)
#define S1(n, a) sc(n, a, 0, 0, 0, 0)
#define S2(n, a, b) sc(n, a, b, 0, 0, 0)
#define S3(n, a, b, c) sc(n, a, b, c, 0, 0)

/* Scratch places in the fake user space. */
#define NAME_A (U0 + 0x100)
#define NAME_B (U0 + 0x200)
#define BUF    (U0 + 0x1000)  /* a few pages of room, read-write */
#define STAT   (U0 + 0x300)
#define RO     (U0 + 0x10000) /* a read-only page */
#define EDGE   (U0 + 0x30000 + 4096 - 8) /* the last 8 bytes before an unmapped page */

static int64_t open_name(const char *name, uint64_t flags)
{
    uint64_t n = put_str(NAME_A, name);

    return S3(SYS_OPEN, NAME_A, n, flags);
}

static int64_t stat_name(const char *name, struct user_stat *st)
{
    uint64_t n = put_str(NAME_A, name);
    int64_t r = S3(SYS_STAT, NAME_A, n, STAT);

    if (r == 0) {
        get_user(STAT, st, sizeof *st);
    }
    return r;
}

static int64_t create_name(const char *name, uint64_t kind, uint64_t record)
{
    uint64_t n = put_str(NAME_A, name);

    return sc(SYS_CREATE, NAME_A, n, kind, record, 0);
}

static int64_t remove_name(const char *name)
{
    uint64_t n = put_str(NAME_A, name);

    return S2(SYS_REMOVE, NAME_A, n);
}

static int64_t stamp_name(const char *name)
{
    uint64_t n = put_str(NAME_A, name);

    return S2(SYS_STAMP, NAME_A, n);
}

static void reset_handles(void)
{
    sysfile_init(&caller);
}

/* A valid code file, built the way a compiler back end does. */
static uint8_t code_bytes[8192] __attribute__((aligned(16)));

static int64_t build_code(uint16_t kind)
{
    static const uint8_t text[16] = { 0x13 };
    struct rvcf_build_segment seg = { 0, sizeof text, RVCF_SEG_R | RVCF_SEG_X, text, sizeof text };
    struct rvcf_build_export exp = { "main", 0, "main()" };
    struct rvcf_build_spec spec = {
        .kind = kind, .entry = 0, .image_size = RVCF_PAGE,
        .segs = &seg, .seg_count = 1, .exps = &exp, .exp_count = 1,
    };
    return rvcf_build(&spec, code_bytes, sizeof code_bytes);
}

/* Create a file of a kind directly in the file system. */
static int put_file(const char *name, uint32_t kind, const void *data, uint64_t n)
{
    if (fs_lookup(name) >= 0) {
        fs_remove(name);
    }
    int ino = fs_create(name, kind, 0);

    if (ino < 0 || (n != 0 && fs_write(ino, 0, data, n) != (int64_t)n)) {
        printf("test harness: cannot make %s\n", name);
        exit(2);
    }
    return ino;
}

/* ---- the tests ---- */

static void test_new(void)
{
    EQ(S1(SYS_NEW, 40), 0x140000000L + 40);
    EQ(heap_asked, 40);
    CHECK(heap_image == &caller.img);
    EQ(S1(SYS_NEW, 0), 0);
}

static void test_basics(void)
{
    caller.id = 1;
    EQ(S0(9999), E_NOSYS);
    EQ(S0(0), E_NOSYS);
    EQ(S0(SYS_GETID), 1);

    out_len = 0;
    out[0] = '\0';
    EQ(S1(SYS_PUTCHAR, 'x'), 0);
    CHECK(strcmp(out, "\x1b[33mx\x1b[0m") == 0); /* job 1: yellow */

    EQ(S1(SYS_YIELD, 0), 0);
    EQ(yields, 1);

    if (setjmp(exit_jmp) == 0) {
        S1(SYS_EXIT, 7);
        CHECK(0); /* not reached */
    }
    EQ(exited_with, 7);
}

static void test_uaccess(void)
{
    pagetable_t pt = (pagetable_t)0x1000;
    uint8_t buf[8192], back[8192];

    for (size_t i = 0; i < sizeof buf; i++) {
        buf[i] = (uint8_t)(i * 7 + 3);
    }

    /* across a page boundary, in both directions */
    EQ(copy_to_user(pt, U0 + 4090, buf, 100), 0);
    memset(back, 0, sizeof back);
    EQ(copy_from_user(pt, back, U0 + 4090, 100), 0);
    CHECK(memcmp(buf, back, 100) == 0);
    EQ(copy_to_user(pt, U0 + 100, buf, 8000), 0); /* three pages */
    EQ(copy_from_user(pt, back, U0 + 100, 8000), 0);
    CHECK(memcmp(buf, back, 8000) == 0);

    /* a zero length always works, even for a bad address */
    EQ(copy_from_user(pt, back, 0, 0), 0);
    EQ(copy_to_user(pt, 0xdeadbeef, buf, 0), 0);

    /* addresses outside user space */
    EQ(copy_from_user(pt, back, 0x80200000, 1), -1);       /* the kernel */
    EQ(copy_from_user(pt, back, 0, 1), -1);
    EQ(copy_from_user(pt, back, U0 - 1, 1), -1);
    EQ(copy_from_user(pt, back, USER_TOP, 1), -1);
    EQ(copy_from_user(pt, back, USER_TOP - 1, 2), -1);     /* runs off the end */
    EQ(copy_from_user(pt, back, U0, UINT64_MAX), -1);      /* length wraps */
    EQ(copy_from_user(pt, back, UINT64_MAX, 2), -1);

    /* unmapped, and a range that starts mapped and reaches an unmapped page */
    EQ(copy_from_user(pt, back, U0 + 0x20000, 1), -1);
    EQ(copy_from_user(pt, back, EDGE, 8), 0);
    EQ(copy_from_user(pt, back, EDGE, 9), -1);
    EQ(copy_to_user(pt, EDGE, buf, 9), -1);

    /* a read-only page: may be read, not written */
    EQ(copy_from_user(pt, back, RO, 16), 0);
    EQ(copy_to_user(pt, RO, buf, 1), -1);
    EQ(copy_to_user(pt, RO - 4, buf, 8), -1); /* spills onto it from a writable page */
}

static void test_console(void)
{
    uint64_t n = put_str(BUF, "hello\nworld");

    out_len = 0;
    out[0] = '\0';
    EQ(S3(SYS_WRITE, 0, BUF, n), (long long)n);
    CHECK(strcmp(out, "\x1b[33mhello\r\nworld\x1b[0m") == 0);

    /* reading the console: one line per call, echoed */
    {
        char got[16];

        out_len = 0;
        out[0] = '\0';
        in_script = "ab\r";
        EQ(S3(SYS_READ, 0, BUF + 0x400, 10), 3);
        get_user(BUF + 0x400, got, 3);
        CHECK(memcmp(got, "ab\n", 3) == 0);
        CHECK(strcmp(out, "\x1b[33ma\x1b[0m\x1b[33mb\x1b[0m\x1b[33m\r\n\x1b[0m") == 0);
        in_script = "\x04";
        EQ(S3(SYS_READ, 0, BUF + 0x400, 10), 0);      /* Ctrl-D: end of file */
        EQ(S3(SYS_READ, 0, BUF + 0x400, 0), 0);       /* zero length: no waiting */

        /* a bad buffer is refused without taking the typed line */
        in_script = "q\r";
        EQ(S3(SYS_READ, 0, 0x80200000, 10), E_FAULT);
        EQ(S3(SYS_READ, 0, RO, 10), E_FAULT);
        CHECK(*in_script == 'q');
        EQ(S3(SYS_READ, 0, BUF + 0x400, 10), 2);      /* still there for a good read */
        in_script = NULL;
    }
    EQ(S3(SYS_WRITE, 0, 0x80200000, 4), E_FAULT);
    EQ(S3(SYS_WRITE, 0, RO, 4), 4);                  /* reading a read-only page is fine */
    EQ(S3(SYS_WRITE, 0, BUF, 0), 0);
    EQ(S1(SYS_CLOSE, 0), E_BADH);                    /* the console stays open */
    EQ(S3(SYS_SEEK, 0, 0, SEEK_SET), E_INVAL);

    /* one call moves at most SYS_IO_MAX bytes */
    EQ(S3(SYS_WRITE, 0, BUF, 100000), SYS_IO_MAX);

    /* a full output queue: the writer waits for room (the transmit interrupt
     * gives it some), and every byte still comes out, in order, once */
    {
        uint64_t m = 1500;
        char want[8192];
        size_t wl = 0;

        for (uint64_t i = 0; i < m; i++) {
            put_str(BUF + i, "x");
        }
        out_len = 0;
        out[0] = '\0';
        tx_room = 0;
        tx_refill = CONSOLE_ROOM(CONSOLE_PIECE) + 10; /* room for one piece at a time */
        blocks = 0;
        tx_queued = 0;
        EQ(S3(SYS_WRITE, 0, BUF, m), (long long)m);
        CHECK(blocks >= 3);                         /* 1500 bytes are 3 pieces of at most 512 */
        wl = 0;
        for (int p = 0; p < 3; p++) {
            size_t len = p < 2 ? 512 : 1500 - 1024;

            wl += (size_t)sprintf(want + wl, "\x1b[33m");
            memset(want + wl, 'x', len);
            wl += len;
            wl += (size_t)sprintf(want + wl, "\x1b[0m");
        }
        want[wl] = '\0';
        CHECK(strcmp(out, want) == 0);
        tx_room = -1;
    }
}

static void test_files(void)
{
    struct user_stat st;
    char text[64];

    reset_handles();
    CHECK(fs_format(32) == FS_OK && fs_mount() == FS_OK);

    /* open: argument checks */
    EQ(open_name("F1", OPEN_READ), E_NOENT);
    EQ(open_name("F1", 0), E_INVAL);
    EQ(open_name("F1", 0x10 | OPEN_READ), E_INVAL);
    EQ(open_name("F1", OPEN_READ | OPEN_CREATE), E_INVAL);          /* create needs write */
    EQ(S3(SYS_OPEN, NAME_A, 0, OPEN_READ), E_INVAL);                 /* empty name */
    EQ(S3(SYS_OPEN, NAME_A, 48, OPEN_READ), E_INVAL);                /* too long */
    EQ(S3(SYS_OPEN, 0x80200000, 2, OPEN_READ), E_FAULT);             /* bad pointer */
    EQ(S3(SYS_OPEN, EDGE, 9, OPEN_READ), E_FAULT);                   /* runs into unmapped */
    CHECK(open_name("bad name", OPEN_READ) < 0);                     /* a space is not allowed */
    CHECK(fs_lookup("F1") < 0);                                      /* nothing was created */

    /* create through open, write, read back through a second handle */
    int64_t w = open_name("F1", OPEN_WRITE | OPEN_CREATE);
    EQ(w, 1);
    int64_t r = open_name("F1", OPEN_READ);
    EQ(r, 2);
    EQ(S3(SYS_READ, w, BUF, 8), E_PERM);                              /* write-only handle */
    EQ(S3(SYS_WRITE, r, BUF, 8), E_PERM);                             /* read-only handle */
    uint64_t n = put_str(BUF, "hello, disk");
    EQ(S3(SYS_WRITE, w, BUF, n), (long long)n);
    EQ(S3(SYS_WRITE, w, BUF, 0), 0);
    memset(text, 0, sizeof text);
    EQ(S3(SYS_READ, r, BUF + 0x100, 64), (long long)n);               /* separate position */
    get_user(BUF + 0x100, text, n);
    CHECK(strcmp(text, "hello, disk") == 0);
    EQ(S3(SYS_READ, r, BUF + 0x100, 64), 0);                          /* end of file */

    /* a read into memory the caller may not write leaves the position alone */
    EQ(S3(SYS_SEEK, r, 0, SEEK_SET), 0);
    EQ(S3(SYS_READ, r, RO, 4), E_FAULT);
    EQ(S3(SYS_READ, r, 0x80200000, 4), E_FAULT);
    EQ(S3(SYS_READ, r, BUF + 0x100, 5), 5);
    EQ(S3(SYS_SEEK, r, 0, SEEK_CUR), 5);                              /* only the good read counted */

    /* seek */
    EQ(S3(SYS_SEEK, r, -2, SEEK_END), (long long)n - 2);
    EQ(S3(SYS_READ, r, BUF + 0x100, 64), 2);
    EQ(S3(SYS_SEEK, r, -1, SEEK_SET), E_INVAL);
    EQ(S3(SYS_SEEK, r, -100, SEEK_CUR), E_INVAL);
    EQ(S3(SYS_SEEK, r, 0, 7), E_INVAL);
    EQ(S3(SYS_SEEK, r, INT64_MIN, SEEK_CUR), E_INVAL);
    EQ(S3(SYS_SEEK, r, INT64_MAX, SEEK_SET), E_INVAL);
    EQ(S3(SYS_SEEK, 99, 0, SEEK_SET), E_BADH);

    /* a hole: seek past the end and write; the gap reads as zeros */
    EQ(S3(SYS_SEEK, w, 5000, SEEK_SET), 5000);
    EQ(S3(SYS_WRITE, w, BUF, 3), 3);
    EQ(S3(SYS_SEEK, r, 4000, SEEK_SET), 4000);
    memset(text, 0xff, sizeof text);
    put_user(BUF + 0x200, text, 16);
    EQ(S3(SYS_READ, r, BUF + 0x200, 16), 16);
    get_user(BUF + 0x200, text, 16);
    CHECK(text[0] == 0 && text[15] == 0);

    /* stat and list */
    EQ(stat_name("F1", &st), 0);
    EQ(st.size, 5003);
    EQ(st.kind, 0);
    CHECK(strcmp(st.name, "F1") == 0);
    EQ(stat_name("NOPE", &st), E_NOENT);
    {
        uint64_t len = put_str(NAME_A, "F1");
        EQ(S3(SYS_STAT, NAME_A, len, RO), E_FAULT);                  /* output to a read-only page */
        EQ(S3(SYS_STAT, NAME_A, len, 0x80200000), E_FAULT);
        EQ(S3(SYS_STAT, NAME_A, len, EDGE), E_FAULT);                /* 72 bytes do not fit */
    }
    EQ(create_name("F2", FS_KIND_TEXT, 80), 0);
    EQ(stat_name("F2", &st), 0);
    EQ(st.kind, 1);
    EQ(st.record_size, 80);
    {
        int seen1 = 0, seen2 = 0, count = 0;

        for (uint64_t i = 0;; i++) {
            int64_t e = S2(SYS_LIST, i, STAT);

            if (e == E_NOENT) {
                break;
            }
            EQ(e, 0);
            get_user(STAT, &st, sizeof st);
            seen1 += strcmp(st.name, "F1") == 0;
            seen2 += strcmp(st.name, "F2") == 0;
            count++;
            CHECK(count < 100);
        }
        EQ(count, 2);
        EQ(seen1, 1);
        EQ(seen2, 1);
        EQ(S2(SYS_LIST, 0, RO), E_FAULT);
    }

    /* create */
    EQ(create_name("F2", 0, 0), E_EXIST);
    EQ(create_name("F3", 3, 0), E_INVAL);
    EQ(create_name("F3", 0, 0x100000000ULL), E_INVAL);
    EQ(create_name("F3", FS_KIND_CODE, 0), 0);
    EQ(S3(SYS_CREATE, 0x80200000, 2, 0), E_FAULT);

    /* closing */
    EQ(S1(SYS_CLOSE, w), 0);
    EQ(S1(SYS_CLOSE, w), E_BADH);
    EQ(S3(SYS_WRITE, w, BUF, 1), E_BADH);
    EQ(S1(SYS_CLOSE, 16), E_BADH);
    EQ(S1(SYS_CLOSE, 1000), E_BADH);

    /* a handle whose file was removed reports it */
    EQ(remove_name("F1"), 0);
    EQ(remove_name("F1"), E_NOENT);
    EQ(S3(SYS_READ, r, BUF, 4), E_NOENT);
    EQ(S3(SYS_WRITE, r, BUF, 4), E_PERM);
    EQ(S3(SYS_SEEK, r, 0, SEEK_END), E_NOENT);
    EQ(S1(SYS_CLOSE, r), 0);
    EQ(remove_name("F2"), 0);
    EQ(remove_name("F3"), 0);
}

static void test_handle_table(void)
{
    reset_handles();
    CHECK(fs_format(32) == FS_OK && fs_mount() == FS_OK);

    for (int i = 1; i < SYS_MAX_HANDLES; i++) {
        EQ(open_name("T", OPEN_WRITE | OPEN_CREATE), i);
    }
    EQ(open_name("T", OPEN_READ), E_NOHANDLE);
    EQ(open_name("NEWFILE", OPEN_WRITE | OPEN_CREATE), E_NOHANDLE);
    CHECK(fs_lookup("NEWFILE") < 0);                                   /* not left behind */
    EQ(S1(SYS_CLOSE, 5), 0);
    EQ(open_name("T", OPEN_READ), 5);                                  /* the lowest free one */
    EQ(remove_name("T"), 0);
    reset_handles();
}

static void test_chunks_and_full_disk(void)
{
    static uint8_t pattern[10000];
    static uint8_t back[10000];

    reset_handles();
    CHECK(fs_format(32) == FS_OK && fs_mount() == FS_OK);
    for (size_t i = 0; i < sizeof pattern; i++) {
        pattern[i] = (uint8_t)(i * 13 + 1);
    }
    uint32_t free_empty = fs_free_blocks();
    int64_t h = open_name("BIG", OPEN_READ | OPEN_WRITE | OPEN_CREATE);
    size_t done = 0;

    EQ(h, 1);
    while (done < sizeof pattern) {
        size_t want = sizeof pattern - done;
        uint64_t buf = BUF + (done % 3) * 7; /* odd alignments */
        put_user(buf, pattern + done, want > 4096 ? 4096 : want);
        int64_t got = S3(SYS_WRITE, h, buf, want);

        CHECK(got > 0 && got <= SYS_IO_MAX);
        if (got <= 0) {
            break;
        }
        done += (size_t)got;
    }
    EQ(done, sizeof pattern);
    EQ(S3(SYS_SEEK, h, 0, SEEK_SET), 0);
    EQ(S3(SYS_READ, h, BUF, 10000), SYS_IO_MAX);                       /* a read is capped too */
    {
        size_t got = 0;
        EQ(S3(SYS_SEEK, h, 0, SEEK_SET), 0);
        while (got < sizeof back) {
            int64_t r2 = S3(SYS_READ, h, BUF, 3000);

            CHECK(r2 > 0);
            if (r2 <= 0) {
                break;
            }
            get_user(BUF, back + got, (size_t)r2);
            got += (size_t)r2;
        }
        EQ(got, sizeof back);
        CHECK(memcmp(pattern, back, sizeof back) == 0);
        EQ(S3(SYS_READ, h, BUF, 100), 0);
    }

    /* fill the disk: writes end in E_NOSPC, and removing the file frees it */
    uint32_t free_before = fs_free_blocks();
    int64_t last = 0;
    int guard = 0;

    EQ(S3(SYS_SEEK, h, 0, SEEK_END), 10000);
    while ((last = S3(SYS_WRITE, h, BUF, 4096)) > 0 && ++guard < 100000) {
    }
    EQ(last, E_NOSPC);
    EQ(S3(SYS_WRITE, h, BUF, 4096), E_NOSPC);
    CHECK(fs_free_blocks() < free_before);
    EQ(S1(SYS_CLOSE, h), 0);
    EQ(remove_name("BIG"), 0);
    EQ(fs_free_blocks(), free_empty);                                  /* all the space came back */
}

static void test_stamp(void)
{
    struct user_stat st;
    int64_t n;

    reset_handles();
    CHECK(fs_format(32) == FS_OK && fs_mount() == FS_OK);
    n = build_code(RVCF_KIND_PROGRAM);
    CHECK(n > 0);
    put_file("PROG", FS_KIND_CODE, code_bytes, (uint64_t)n);
    put_file("JUNK", FS_KIND_CODE, "not code at all", 15);
    put_file("NOTCODE", FS_KIND_DATA, code_bytes, (uint64_t)n);

    /* an ordinary job is refused, before it learns anything about the file */
    caller.privileged = 0;
    EQ(stamp_name("PROG"), E_PERM);
    EQ(stamp_name("NOPE"), E_PERM);
    EQ(S3(SYS_STAMP, 0x80200000, 4, 0), E_PERM);
    EQ(stat_name("PROG", &st), 0);
    EQ(st.flags & SYS_FLAG_STAMPED, 0);

    /* a compiler may stamp valid code, and only valid code */
    caller.privileged = 1;
    EQ(stamp_name("JUNK"), E_INVAL);
    EQ(stamp_name("NOTCODE"), E_INVAL);
    EQ(stamp_name("NOPE"), E_NOENT);
    EQ(S3(SYS_STAMP, 0x80200000, 4, 0), E_FAULT);
    EQ(S3(SYS_STAMP, NAME_A, 0, 0), E_INVAL);
    EQ(stat_name("JUNK", &st), 0);
    EQ(st.flags & SYS_FLAG_STAMPED, 0);
    EQ(stamp_name("PROG"), 0);
    EQ(stat_name("PROG", &st), 0);
    EQ(st.flags & SYS_FLAG_STAMPED, SYS_FLAG_STAMPED);
    EQ(st.flags & SYS_FLAG_COMPILER, 0);                              /* stamping does not make a compiler */

    /* a library can be stamped too */
    n = build_code(RVCF_KIND_LIBRARY);
    put_file("LIB", FS_KIND_CODE, code_bytes, (uint64_t)n);
    EQ(stamp_name("LIB"), 0);

    /* writing to a stamped file removes the stamp and the compiler attribute */
    CHECK(fs_set_compiler(fs_lookup("PROG")) == FS_OK);
    EQ(stat_name("PROG", &st), 0);
    EQ(st.flags, SYS_FLAG_STAMPED | SYS_FLAG_COMPILER);
    int64_t h = open_name("PROG", OPEN_WRITE);
    EQ(h, 1);
    EQ(S3(SYS_SEEK, h, 0, SEEK_END), (long long)build_code(RVCF_KIND_PROGRAM));
    put_user(BUF, "x", 1);
    EQ(S3(SYS_WRITE, h, BUF, 1), 1);
    EQ(stat_name("PROG", &st), 0);
    EQ(st.flags, 0);
    EQ(S1(SYS_CLOSE, h), 0);
    caller.privileged = 0;
}

static int64_t ev_open_name(const char *name, uint64_t flags)
{
    uint64_t n = put_str(NAME_A, name);

    return S3(SYS_EVENT_OPEN, NAME_A, n, flags);
}

static void test_array_calls(void)
{
    /* a private array: no name is read, however wild the name arguments look */
    memset(&arr, 0, sizeof arr);
    EQ(sc(SYS_ARRAY_OPEN, 0x10, 0, ARRAY_CREATE | ARRAY_BYTES, 1234, 0), 5);
    EQ(arr.calls, 1);
    EQ(arr.named, 0);
    EQ(arr.flags, ARRAY_CREATE | ARRAY_BYTES);
    EQ(arr.n, 1234);

    /* a named one: the name comes from user memory */
    uint64_t len = put_str(NAME_A, "shared");

    EQ(sc(SYS_ARRAY_OPEN, NAME_A, len, ARRAY_CREATE, 10, 0), 5);
    EQ(arr.calls, 2);
    EQ(arr.named, 1);
    EQ(strcmp(arr.name, "shared"), 0);
    EQ(sc(SYS_ARRAY_OPEN, 0x10, 4, ARRAY_CREATE, 1, 0), E_FAULT);
    EQ(sc(SYS_ARRAY_OPEN, NAME_A, 200, ARRAY_CREATE, 1, 0), E_INVAL);
    EQ(arr.calls, 2);

    EQ(S2(SYS_ARRAY_RESIZE, 3, 99), 6);
    EQ(arr.h, 3);
    EQ(arr.n, 99);
    EQ(S1(SYS_ARRAY_CLOSE, 4), 7);
    EQ(arr.h, 4);
}

static void test_events(void)
{
    memset(caller.events, 0, sizeof caller.events);

    /* the name comes from user memory */
    EQ(ev_open_name("tick", EVENT_CREATE), 0);
    EQ(ev_open_name("tock", EVENT_CREATE | EVENT_COUNTING), 1);
    EQ(ev_open_name("nothing", 0), E_NOENT);
    EQ(S3(SYS_EVENT_OPEN, NAME_A, 0, EVENT_CREATE), E_INVAL);          /* an empty name */
    EQ(S3(SYS_EVENT_OPEN, 0x10, 4, EVENT_CREATE), E_FAULT);            /* not user memory */
    EQ(S3(SYS_EVENT_OPEN, EDGE, 16, EVENT_CREATE), E_FAULT);           /* runs off the end */
    EQ(S3(SYS_EVENT_OPEN, NAME_A, 200, EVENT_CREATE), E_INVAL);        /* too long for any name */

    /* a normal event */
    EQ(S1(SYS_EVENT_PROBE, 0), 0);
    EQ(S2(SYS_EVENT_WAIT, 0, 0), E_TIMEOUT);                           /* just looking */
    EQ(event_wait_ms, 0);
    EQ(S2(SYS_EVENT_WAIT, 0, 250), E_TIMEOUT);
    EQ(event_wait_ms, 250);
    EQ(S2(SYS_EVENT_WAIT, 0, (uint64_t)-1), E_TIMEOUT);
    EQ(event_wait_ms, -1);                                             /* EVENT_FOREVER */
    event_wakes = 0;
    EQ(S1(SYS_EVENT_CAUSE, 0), 0);
    EQ(event_wakes, 1);
    EQ(event_woken, 0);
    EQ(S1(SYS_EVENT_PROBE, 0), 1);
    EQ(S2(SYS_EVENT_WAIT, 0, 0), 0);
    EQ(S1(SYS_EVENT_RESET, 0), 0);
    EQ(S1(SYS_EVENT_PROBE, 0), 0);

    /* a counting one */
    S1(SYS_EVENT_CAUSE, 1);
    S1(SYS_EVENT_CAUSE, 1);
    EQ(event_woken, 1);
    EQ(S1(SYS_EVENT_PROBE, 1), 2);
    EQ(S2(SYS_EVENT_WAIT, 1, 0), 0);
    EQ(S1(SYS_EVENT_PROBE, 1), 1);

    /* bad handles */
    EQ(S1(SYS_EVENT_CAUSE, 5), E_BADH);
    EQ(S1(SYS_EVENT_CLOSE, 5), E_BADH);
    EQ(S2(SYS_EVENT_WAIT, 7, 0), E_BADH);
    EQ(S1(SYS_EVENT_PROBE, 1000), E_BADH);
    EQ(S1(SYS_EVENT_RESET, (uint64_t)-1), E_BADH);

    /* where the job runs, and the clock */
    EQ(S0(SYS_CPUID), 3);
    EQ(S0(SYS_TICKS), 1234);

    EQ(S1(SYS_EVENT_CLOSE, 0), 0);
    EQ(S1(SYS_EVENT_CLOSE, 1), 0);
    EQ(ev_in_use(), 0);
}

static void test_spawn_and_wait(void)
{
    const char *why;
    char text[64];
    uint64_t n;
    int64_t len;

    reset_handles();
    CHECK(fs_format(32) == FS_OK && fs_mount() == FS_OK);
    caller.id = 4;
    len = build_code(RVCF_KIND_PROGRAM);
    put_file("OK", FS_KIND_CODE, code_bytes, (uint64_t)len);
    put_file("PLAIN", FS_KIND_CODE, code_bytes, (uint64_t)len);
    put_file("CC", FS_KIND_CODE, code_bytes, (uint64_t)len);
    put_file("DATA", FS_KIND_DATA, code_bytes, (uint64_t)len);
    CHECK(fs_stamp(fs_lookup("OK")) == FS_OK);
    CHECK(fs_stamp(fs_lookup("CC")) == FS_OK);
    CHECK(fs_set_compiler(fs_lookup("CC")) == FS_OK);
    len = build_code(RVCF_KIND_LIBRARY);
    put_file("LIB", FS_KIND_CODE, code_bytes, (uint64_t)len);
    CHECK(fs_stamp(fs_lookup("LIB")) == FS_OK);
    (void)why;

    /* success: the child is a child of the caller, with its argument */
    n = put_str(NAME_A, "OK");
    EQ(sc(SYS_SPAWN, NAME_A, n, 77, 0, 0), 9);
    EQ(child.parent, 4);
    EQ(child.arg, 77);
    EQ(child.privileged, 0);

    /* a compiler file gives a privileged child */
    n = put_str(NAME_A, "CC");
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, 0, 0), 9);
    EQ(child.privileged, 1);

    /* refusals, with the reason written to the caller's buffer */
    n = put_str(NAME_A, "PLAIN");
    memset(text, 'z', sizeof text);
    put_user(BUF, text, sizeof text);
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, BUF, 64), E_NOEXEC);              /* not stamped */
    get_user(BUF, text, 64);
    CHECK(strcmp(text, LOAD_ERR_NOSTAMP) == 0);

    n = put_str(NAME_A, "NOPE");
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, BUF, 64), E_NOENT);
    get_user(BUF, text, 64);
    CHECK(strcmp(text, LOAD_MSG_NOENT) == 0);

    n = put_str(NAME_A, "DATA");
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, BUF, 64), E_NOEXEC);
    n = put_str(NAME_A, "LIB");
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, BUF, 64), E_NOEXEC);              /* a library is not a program */
    get_user(BUF, text, 64);
    CHECK(strcmp(text, "a library cannot be run as a program") == 0);

    /* the message is cut to fit, and still ends in a NUL */
    n = put_str(NAME_A, "PLAIN");
    memset(text, 'z', sizeof text);
    put_user(BUF, text, sizeof text);
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, BUF, 5), E_NOEXEC);
    get_user(BUF, text, 8);
    CHECK(memcmp(text, "no c\0zz", 7) == 0);

    /* no buffer, a zero size, or a bad buffer: still the error code */
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, 0, 64), E_NOEXEC);
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, BUF, 0), E_NOEXEC);
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, 0x80200000, 64), E_NOEXEC);
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, RO, 64), E_NOEXEC);

    /* bad name arguments */
    EQ(sc(SYS_SPAWN, NAME_A, 0, 0, 0, 0), E_INVAL);
    EQ(sc(SYS_SPAWN, 0x80200000, 2, 0, 0, 0), E_FAULT);

    /* out of memory or job slots, and a binding failure */
    n = put_str(NAME_A, "OK");
    create_fails = 1;
    create_why = LOAD_MSG_NOMEM;
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, BUF, 64), E_NOMEM);
    create_why = "out of memory";
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, BUF, 64), E_NOMEM);
    create_why = "library SYSLIB: no such file";
    EQ(sc(SYS_SPAWN, NAME_A, n, 0, BUF, 64), E_NOEXEC);
    get_user(BUF, text, 64);
    CHECK(strcmp(text, "library SYSLIB: no such file") == 0);
    create_fails = 0;

    /* wait returns the status in a0 and the exit code in a1 */
    wait_result = 0;
    wait_code = -1;
    EQ(S1(SYS_WAIT, 9), 0);
    EQ((int64_t)tf.regs[11], -1);
    wait_code = 1234;
    EQ(S1(SYS_WAIT, 9), 0);
    EQ((int64_t)tf.regs[11], 1234);
    wait_result = -1;
    EQ(S1(SYS_WAIT, 9), E_CHILD);
    wait_result = 0;
    caller.id = 1;
}

int main(void)
{
    map_user(U0, 8, PTE_R | PTE_W);
    map_user(U0 + 0x10000, 1, PTE_R);
    map_user(U0 + 0x30000, 1, PTE_R | PTE_W);
    caller.space = (pagetable_t)0x1000;
    sysfile_init(&caller);
    CHECK(fs_format(32) == FS_OK && fs_mount() == FS_OK);

    test_basics();
    test_new();
    test_uaccess();
    test_console();
    test_files();
    test_handle_table();
    test_chunks_and_full_disk();
    test_stamp();
    test_array_calls();
    test_events();
    test_spawn_and_wait();

    if (failures == 0) {
        printf("syscall host test: all checks passed\n");
        return 0;
    }
    printf("syscall host test: %d failure(s)\n", failures);
    return 1;
}
