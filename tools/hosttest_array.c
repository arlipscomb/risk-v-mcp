/* Host-side check of array.c (not part of the kernel).
 *
 * Part A drives array_open/resize/close/release_all against a stub page allocator and stub
 * VM functions that record every page and mapping. It checks page contents (zero fill, the
 * tail of a page after a shrink), the descriptors, the limits, and above all that a failure at
 * any allocation or mapping leaves the array as it was and nothing leaked.
 *
 * Part B runs the kernel's own boot-test program (src/user_blobs.S, user_array, assembled
 * without compressed instructions; its path is argv[1]) on the RV64 simulator. The stub VM
 * aliases the same memory pages into the simulator's address range with mmap, so the program
 * really reads and writes the pages array.c mapped, and a page that is not mapped really faults
 * (a SIGSEGV, turned into a fault here). Part B is skipped if the address space for it cannot
 * be reserved. */

#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "array.h"
#include "job.h"
#include "memlayout.h"
#include "pmm.h"
#include "rvsim.h"
#include "syscall.h"
#include "vm.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* ---- the simulator's address range: one big reservation ---- */

#define SIM_BASE USER_BASE
#define SIM_SIZE 0x500000000UL /* USER_BASE up to the end of the 16 array slots */

static uint8_t *sim;

/* ---- stub page allocator: pages of a memory file, so they can be mapped twice ---- */

#define POOL_PAGES 8192
static int pool_fd = -1;
static uint8_t *pool;
static uint8_t used_page[POOL_PAGES];
static int live_count;
static int alloc_calls;
static int fail_alloc_at; /* 1-based; 0 = never */

void *pmm_alloc(void)
{
    alloc_calls++;
    if (fail_alloc_at != 0 && alloc_calls == fail_alloc_at) {
        return NULL;
    }
    for (int i = 0; i < POOL_PAGES; i++) {
        if (!used_page[i]) {
            used_page[i] = 1;
            live_count++;
            memset(pool + (size_t)i * PAGE_SIZE, 0, PAGE_SIZE);
            return pool + (size_t)i * PAGE_SIZE;
        }
    }
    printf("test harness: out of pool pages\n");
    exit(2);
}

void pmm_free(void *page)
{
    uint8_t *p = page;

    if (p < pool || p >= pool + (size_t)POOL_PAGES * PAGE_SIZE || ((p - pool) % PAGE_SIZE) != 0 ||
        !used_page[(p - pool) / PAGE_SIZE]) {
        printf("FAIL: pmm_free of a page that is not live (double free?)\n");
        failures++;
        return;
    }
    used_page[(p - pool) / PAGE_SIZE] = 0;
    live_count--;
    memset(p, 0xaa, PAGE_SIZE);
}

/* ---- stub VM ---- */

struct vmap {
    pagetable_t pt;
    uint64_t va, pa, perms;
};
#define MAX_VMAPS 6000
static struct vmap vmaps[MAX_VMAPS];
static int vmap_count;
static int map_calls;
static int fail_map_at;

static int vfind_in(pagetable_t pt, uint64_t va)
{
    for (int i = 0; i < vmap_count; i++) {
        if (vmaps[i].pt == pt && vmaps[i].va == va) {
            return i;
        }
    }
    return -1;
}

static struct job J;

/* the simulator shows only the main test job's space */
static int in_sim(pagetable_t pt, uint64_t va)
{
    return sim != NULL && pt == J.space && va >= SIM_BASE && va < SIM_BASE + SIM_SIZE;
}

int vm_map(pagetable_t pt, uint64_t va, uint64_t pa, uint64_t size, uint64_t perms)
{
    map_calls++;
    if (fail_map_at != 0 && map_calls == fail_map_at) {
        return -1;
    }
    for (uint64_t off = 0; off < size; off += PAGE_SIZE) {
        if (vfind_in(pt, va + off) >= 0 || vmap_count == MAX_VMAPS) {
            printf("FAIL: vm_map of a page that is already mapped\n");
            failures++;
            return -1;
        }
        vmaps[vmap_count++] = (struct vmap){pt, va + off, pa + off, perms};
        if (in_sim(pt, va + off)) {
            uint64_t pool_off = (pa + off) - (uint64_t)(uintptr_t)pool;
            int prot = PROT_READ | ((perms & PTE_W) != 0 ? PROT_WRITE : 0);

            if (mmap(sim + (va + off - SIM_BASE), PAGE_SIZE, prot, MAP_SHARED | MAP_FIXED, pool_fd,
                     (off_t)pool_off) == MAP_FAILED) {
                perror("mmap alias");
                exit(2);
            }
        }
    }
    return 0;
}

void vm_unmap(pagetable_t pt, uint64_t va, uint64_t size, int free_pages)
{
    for (uint64_t off = 0; off < size; off += PAGE_SIZE) {
        int i = vfind_in(pt, va + off);

        if (i < 0) {
            printf("FAIL: vm_unmap of a page that is not mapped\n");
            failures++;
            continue;
        }
        if (free_pages) {
            pmm_free((void *)(uintptr_t)vmaps[i].pa);
        }
        vmaps[i] = vmaps[--vmap_count];
        if (in_sim(pt, va + off)) {
            if (mmap(sim + (va + off - SIM_BASE), PAGE_SIZE, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) {
                perror("mmap unmap");
                exit(2);
            }
        }
    }
}

/* ---- helpers ---- */

static void new_job(void)
{
    memset(&J, 0, sizeof J);
    J.space = (pagetable_t)&J; /* never dereferenced by the stubs */
}

static const struct array_desc_view {
    uint64_t base, nbytes, elsize, flags;
} *desc(int h)
{
    return (const struct array_desc_view *)J.array_desc + h;
}

static int vfind(uint64_t va)
{
    return vfind_in(J.space, va);
}

/* The page that backs byte offset `off` of the array under handle h, or NULL if unmapped. */
static uint8_t *page_at(int h, uint64_t off)
{
    int i = vfind(ARRAY_WINDOW_VA + (uint64_t)h * ARRAY_SLOT + (off & ~(PAGE_SIZE - 1)));

    return i < 0 ? NULL : (uint8_t *)(uintptr_t)vmaps[i].pa;
}

static int mapped_in_slot(int h)
{
    int n = 0;

    for (int i = 0; i < vmap_count; i++) {
        if (vmaps[i].pt == J.space && vmaps[i].va >= ARRAY_WINDOW_VA + (uint64_t)h * ARRAY_SLOT &&
            vmaps[i].va < ARRAY_WINDOW_VA + (uint64_t)(h + 1) * ARRAY_SLOT) {
            n++;
        }
    }
    return n;
}

static void expect_clean(void)
{
    CHECK(live_count == 0);
    CHECK(vmap_count == 0);
    CHECK(array_in_use() == 0);
}

/* ---- part A ---- */

static void test_basics(void)
{
    new_job();
    CHECK(array_open(&J, NULL, ARRAY_CREATE, 1000) == 0);
    CHECK(desc(0)->base == ARRAY_WINDOW_VA);
    CHECK(desc(0)->nbytes == 8000);
    CHECK(desc(0)->elsize == 8);
    CHECK(mapped_in_slot(0) == 2);
    CHECK(vfind(ARRAY_DESC_VA) >= 0);
    CHECK((vmaps[vfind(ARRAY_DESC_VA)].perms & PTE_W) == 0); /* read-only for the job */
    CHECK((vmaps[vfind(ARRAY_DESC_VA)].perms & PTE_U) != 0);
    CHECK((vmaps[vfind(ARRAY_WINDOW_VA)].perms & (PTE_R | PTE_W | PTE_U)) == (PTE_R | PTE_W | PTE_U));
    CHECK(array_in_use() == 1);

    /* a second array, bytes, in handle 1 */
    CHECK(array_open(&J, NULL, ARRAY_CREATE | ARRAY_BYTES, 4096) == 1);
    CHECK(desc(1)->base == ARRAY_WINDOW_VA + ARRAY_SLOT);
    CHECK(desc(1)->nbytes == 4096 && desc(1)->elsize == 1);
    CHECK(mapped_in_slot(1) == 1);
    CHECK(array_open(&J, NULL, ARRAY_CREATE | ARRAY_BYTES, 4097) == 2);
    CHECK(mapped_in_slot(2) == 2);
    CHECK(array_open(&J, NULL, ARRAY_CREATE, 0) == 3);
    CHECK(desc(3)->nbytes == 0 && mapped_in_slot(3) == 0);

    /* shrink and regrow: the freed bytes of the last kept page come back as zero */
    memset(page_at(0, 0), 0xff, PAGE_SIZE);
    memset(page_at(0, 4096), 0xff, PAGE_SIZE);
    CHECK(array_resize(&J, 0, 10) == 0);
    CHECK(desc(0)->nbytes == 80);
    CHECK(mapped_in_slot(0) == 1);
    CHECK(page_at(0, 4096) == NULL);
    CHECK(page_at(0, 0)[79] == 0xff && page_at(0, 0)[80] == 0 && page_at(0, 0)[4095] == 0);
    CHECK(array_resize(&J, 0, 2000) == 0);
    CHECK(desc(0)->nbytes == 16000 && mapped_in_slot(0) == 4);
    for (int p = 0; p < 4; p++) {
        uint8_t *pg = page_at(0, (uint64_t)p * PAGE_SIZE);

        for (int i = (p == 0 ? 80 : 0); i < (int)PAGE_SIZE; i++) {
            if (pg[i] != 0) {
                CHECK(pg[i] == 0);
                break;
            }
        }
    }
    /* to zero length: all pages go, the handle stays */
    CHECK(array_resize(&J, 0, 0) == 0);
    CHECK(desc(0)->nbytes == 0 && desc(0)->base == ARRAY_WINDOW_VA && mapped_in_slot(0) == 0);
    CHECK(array_resize(&J, 0, 3) == 0 && mapped_in_slot(0) == 1);

    /* errors */
    CHECK(array_resize(&J, 0, ARRAY_SLOT / 8 + 1) == E_INVAL);
    CHECK(array_resize(&J, 0, UINT64_MAX) == E_INVAL);
    CHECK(desc(0)->nbytes == 24);
    CHECK(array_resize(&J, 1, ARRAY_SLOT + 1) == E_INVAL);
    CHECK(array_resize(&J, 9, 1) == E_BADH);
    CHECK(array_resize(&J, 16, 1) == E_BADH);
    CHECK(array_resize(&J, UINT64_MAX, 1) == E_BADH);
    CHECK(array_close(&J, 9) == E_BADH);
    CHECK(array_close(&J, 16) == E_BADH);
    CHECK(array_open(&J, NULL, 0x100, 1) == E_INVAL);                /* unknown flag */
    CHECK(array_open(&J, NULL, ARRAY_CREATE | ARRAY_READONLY, 1) == E_INVAL);
    CHECK(array_open(&J, "x", ARRAY_CREATE, 1) == E_INVAL);          /* named: later step */
    CHECK(array_open(&J, NULL, ARRAY_CREATE, ARRAY_SLOT / 8 + 1) == E_INVAL);
    CHECK(array_open(&J, NULL, ARRAY_CREATE | ARRAY_BYTES, ARRAY_SLOT + 1) == E_INVAL);
    CHECK(array_in_use() == 4);

    /* close frees the handle for reuse, and clears the descriptor */
    CHECK(array_close(&J, 1) == 0);
    CHECK(desc(1)->base == 0 && desc(1)->nbytes == 0 && desc(1)->elsize == 0 && desc(1)->flags == 0);
    CHECK(mapped_in_slot(1) == 0);
    CHECK(array_close(&J, 1) == E_BADH);
    CHECK(array_open(&J, NULL, ARRAY_CREATE, 5) == 1);
    CHECK(desc(1)->elsize == 8);

    array_release_all(&J);
    CHECK(J.array_desc == NULL);
    expect_clean();
}

static void test_handles(void)
{
    new_job();
    for (int i = 0; i < SYS_MAX_ARRAYS; i++) {
        CHECK(array_open(&J, NULL, ARRAY_CREATE, 100) == i);
    }
    CHECK(array_open(&J, NULL, ARRAY_CREATE, 100) == E_NOHANDLE);
    CHECK(array_in_use() == SYS_MAX_ARRAYS);

    /* a second job: MAX_ARRAYS in the system */
    struct job saved = J;
    struct job other;

    memset(&other, 0, sizeof other);
    other.space = (pagetable_t)&other;
    for (int i = 0; i < MAX_ARRAYS - SYS_MAX_ARRAYS; i++) {
        CHECK(array_open(&other, NULL, ARRAY_CREATE, 1) == i);
    }
    CHECK(array_in_use() == MAX_ARRAYS);
    struct job third;

    memset(&third, 0, sizeof third);
    third.space = (pagetable_t)&third;
    CHECK(array_open(&third, NULL, ARRAY_CREATE, 1) == E_NOMEM);
    array_release_all(&third);
    array_release_all(&other);
    CHECK(array_in_use() == SYS_MAX_ARRAYS);
    J = saved;
    CHECK(array_close(&J, 7) == 0);
    CHECK(array_open(&J, NULL, ARRAY_CREATE | ARRAY_BYTES, 1) == 7);
    array_release_all(&J);
    expect_clean();
}

/* The directory has two levels: cross the 512-page and 1024-page marks both ways. */
static void test_directory(void)
{
    new_job();
    CHECK(array_open(&J, NULL, ARRAY_CREATE | ARRAY_BYTES, 0) == 0);
    uint64_t sizes[] = {1, 511 * PAGE_SIZE, 512 * PAGE_SIZE, 513 * PAGE_SIZE, 1100 * PAGE_SIZE,
                        1024 * PAGE_SIZE, 1025 * PAGE_SIZE, 512 * PAGE_SIZE + 1, 511 * PAGE_SIZE,
                        1, 0, 700 * PAGE_SIZE, 0};

    for (unsigned k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
        CHECK(array_resize(&J, 0, sizes[k]) == 0);
        uint64_t pages = (sizes[k] + PAGE_SIZE - 1) / PAGE_SIZE;

        CHECK(desc(0)->nbytes == sizes[k]);
        CHECK((uint64_t)mapped_in_slot(0) == pages);
        /* directory pages (1 + one per 512 pages) and the descriptor page exist besides the data */
        uint64_t dir = pages == 0 ? 0 : 1 + (pages + 511) / 512;

        CHECK((uint64_t)live_count == pages + dir + 1);
        /* every mapped page is backed by its own distinct, zero-or-written page */
        if (pages > 0) {
            CHECK(page_at(0, (pages - 1) * PAGE_SIZE) != NULL);
            CHECK(page_at(0, pages * PAGE_SIZE) == NULL);
            page_at(0, 0)[0] = 0x11;
            page_at(0, (pages - 1) * PAGE_SIZE)[PAGE_SIZE - 1] = 0x22;
            CHECK(pages == 1 || page_at(0, 0) != page_at(0, (pages - 1) * PAGE_SIZE));
        }
    }
    array_release_all(&J);
    expect_clean();
}

/* Run a sequence with the Nth page allocation, then the Nth mapping, failing. Whatever fails,
 * the array has the length it had before the call, and releasing frees everything. */
static void run_sequence(int *outcomes)
{
    new_job();
    int64_t h = array_open(&J, NULL, ARRAY_CREATE, 3);
    uint64_t want = 24;

    if (h < 0) {
        CHECK(h == E_NOMEM);
        outcomes[0]++;
        array_release_all(&J);
        return;
    }
    CHECK(h == 0 && desc(0)->nbytes == 24);

    uint64_t steps[] = {1500, 700, 2000, 5, 3000, 0, 1200};

    for (unsigned k = 0; k < sizeof steps / sizeof steps[0]; k++) {
        int64_t r = array_resize(&J, 0, steps[k]);

        if (r == 0) {
            want = steps[k] * 8;
            outcomes[1]++;
        } else {
            CHECK(r == E_NOMEM);
            outcomes[2]++;
        }
        CHECK(desc(0)->nbytes == want);
        CHECK((uint64_t)mapped_in_slot(0) == (want + PAGE_SIZE - 1) / PAGE_SIZE);
        /* what is mapped is all there, zero beyond what was ever written */
        uint64_t pages = (want + PAGE_SIZE - 1) / PAGE_SIZE;

        for (uint64_t p = 0; p < pages; p++) {
            CHECK(page_at(0, p * PAGE_SIZE) != NULL);
        }
        if (pages > 0) {
            page_at(0, (pages - 1) * PAGE_SIZE)[0] |= 1;
        }
    }
    array_release_all(&J);
}

static void test_failures(void)
{
    int outcomes[3] = {0, 0, 0};

    for (int mode = 0; mode < 2; mode++) {
        for (int n = 1; n <= 40; n++) {
            memset(&outcomes, 0, sizeof outcomes);
            alloc_calls = map_calls = 0;
            fail_alloc_at = mode == 0 ? n : 0;
            fail_map_at = mode == 1 ? n : 0;
            run_sequence(outcomes);
            fail_alloc_at = fail_map_at = 0;
            expect_clean();
        }
    }
    /* a failure that comes after the last step never fires: nothing special to see, but the run
     * above with n beyond the number of calls must have succeeded throughout */
    memset(&outcomes, 0, sizeof outcomes);
    alloc_calls = map_calls = 0;
    run_sequence(outcomes);
    CHECK(outcomes[1] == 7 && outcomes[2] == 0);
    expect_clean();
}

/* ---- part B: the boot-test program on the simulator ---- */

static sigjmp_buf segv_jump;
static volatile uintptr_t segv_addr;
static volatile int segv_armed;

static void on_segv(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)ctx;
    if (!segv_armed) {
        signal(SIGSEGV, SIG_DFL);
        return;
    }
    segv_addr = (uintptr_t)si->si_addr;
    segv_armed = 0;
    siglongjmp(segv_jump, 1);
}

static int64_t exit_code;

static int sim_ecall(struct rvsim *s, void *user)
{
    (void)user;
    uint64_t n = s->x[17];
    uint64_t a0 = s->x[10], a1 = s->x[11], a2 = s->x[12], a3 = s->x[13];

    switch (n) {
    case SYS_EXIT:
        exit_code = (int64_t)a0;
        return 1;
    case SYS_ARRAY_OPEN:
        if (a1 != 0) {
            s->x[10] = (uint64_t)E_INVAL;
        } else {
            s->x[10] = (uint64_t)array_open(&J, NULL, a2, a3);
        }
        return 0;
    case SYS_ARRAY_RESIZE: s->x[10] = (uint64_t)array_resize(&J, a0, a1); return 0;
    case SYS_ARRAY_CLOSE:  s->x[10] = (uint64_t)array_close(&J, a0); return 0;
    default:
        printf("FAIL: unexpected system call %lu\n", (unsigned long)n);
        failures++;
        return 1;
    }
}

enum run_result { RUN_EXIT, RUN_SEGV, RUN_OTHER };

static enum run_result run_program(const uint8_t *code, size_t size, uint64_t mode, uintptr_t *at)
{
    struct rvsim s;

    new_job();
    exit_code = -12345;
    rv_init(&s, sim, SIM_BASE, SIM_SIZE);
    rv_write(&s, SIM_BASE, code, size);
    s.pc = SIM_BASE;
    s.x[10] = mode;
    s.x[2] = SIM_BASE + 0x100000;
    s.max_steps = 50 * 1000 * 1000;
    s.ecall = sim_ecall;

    enum rv_stop stop;

    if (sigsetjmp(segv_jump, 1) == 0) {
        segv_armed = 1;
        stop = rv_run(&s);
        segv_armed = 0;
        if (stop == RV_EXITED) {
            return RUN_EXIT;
        }
        printf("  (stopped: %d, fault %s at pc 0x%lx)\n", (int)stop, rv_fault_name(s.fault),
               (unsigned long)s.fault_pc);
        return RUN_OTHER;
    }
    *at = segv_addr;
    return RUN_SEGV;
}

static void test_blob(const char *path)
{
    FILE *f = fopen(path, "rb");
    uint8_t code[4096];
    size_t size;

    if (f == NULL) {
        printf("FAIL: cannot read the program %s\n", path);
        failures++;
        return;
    }
    size = fread(code, 1, sizeof code, f);
    fclose(f);
    CHECK(size > 100 && size < 2000);

    uintptr_t at = 0;
    uintptr_t window = (uintptr_t)sim + (ARRAY_WINDOW_VA - SIM_BASE);
    uintptr_t descp = (uintptr_t)sim + (ARRAY_DESC_VA - SIM_BASE);

    /* mode 0: everything must hold, and the array left open is released at exit */
    CHECK(run_program(code, size, 0, &at) == RUN_EXIT);
    CHECK(exit_code == 0);
    CHECK(array_in_use() == 1);
    array_release_all(&J);
    expect_clean();

    /* mode 1: an access one element past the end faults in the window, just after the 2 pages */
    CHECK(run_program(code, size, 1, &at) == RUN_SEGV);
    /* (the host may report any byte of the 8-byte access) */
    CHECK(at >= window + 8192 && at < window + 8192 + 8);
    CHECK(array_is_window(ARRAY_WINDOW_VA + 8192));
    array_release_all(&J);
    expect_clean();

    /* mode 2: a store into the descriptor page faults, and that is not an index trap */
    CHECK(run_program(code, size, 2, &at) == RUN_SEGV);
    CHECK(at >= descp + 8 && at < descp + 16);
    CHECK(!array_is_window(ARRAY_DESC_VA + 8));
    array_release_all(&J);
    expect_clean();
}

int main(int argc, char **argv)
{
    pool_fd = memfd_create("pool", 0);
    if (pool_fd < 0 || ftruncate(pool_fd, (off_t)POOL_PAGES * PAGE_SIZE) != 0) {
        perror("memfd");
        return 2;
    }
    pool = mmap(NULL, (size_t)POOL_PAGES * PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, pool_fd, 0);
    if (pool == MAP_FAILED) {
        perror("mmap pool");
        return 2;
    }

    test_basics();
    test_handles();
    test_directory();
    test_failures();

    if (argc > 1) {
        sim = mmap(NULL, SIM_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (sim == MAP_FAILED) {
            sim = NULL;
            printf("skipped: running the array program on the simulator (cannot reserve 20 GiB)\n");
        } else {
            struct sigaction sa;

            memset(&sa, 0, sizeof sa);
            sa.sa_sigaction = on_segv;
            sa.sa_flags = SA_SIGINFO | SA_NODEFER;
            sigaction(SIGSEGV, &sa, NULL);
            /* the program's own page and stack stay mapped, ordinary memory */
            if (mmap(sim, 2 * PAGE_SIZE, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) {
                perror("mmap code page");
                return 2;
            }
            test_blob(argv[1]);
        }
    }

    if (failures == 0) {
        printf("hosttest_array: all checks passed\n");
        return 0;
    }
    printf("hosttest_array: %d FAILED\n", failures);
    return 1;
}
