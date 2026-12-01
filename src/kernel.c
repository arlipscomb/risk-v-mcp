/* Boot sequence and self-tests: device tree, memory, paging, block device,
 * file system, timer, user-mode jobs under the scheduler, then an idle loop
 * with a live status line. */

#include <stddef.h>
#include <stdint.h>

#include "array.h"
#include "blk.h"
#include "console.h"
#include "cpu.h"
#include "csr.h"
#include "dt.h"
#include "fpu.h"
#include "fs.h"
#include "irq.h"
#include "job.h"
#include "load.h"
#include "mem.h"
#include "memlayout.h"
#include "panic.h"
#include "pmm.h"
#include "rxring.h"
#include "smp.h"
#include "timer.h"
#include "trap.h"
#include "uart.h"
#include "vm.h"

#define TEST_MAGIC 0x1234abcd5678ef01UL

/* User programs embedded by user_blobs.S. */
extern const unsigned char user_hello_start[];
extern const unsigned char user_hello_end[];
extern const unsigned char user_fault_start[];
extern const unsigned char user_fault_end[];
extern const unsigned char user_yield_start[];
extern const unsigned char user_yield_end[];
extern const unsigned char user_spin_start[];
extern const unsigned char user_fp_start[], user_fp_end[];
extern const unsigned char user_illegal_start[], user_illegal_end[];
extern const unsigned char user_spin_end[];
extern const unsigned char user_array_start[], user_array_end[];

static int irq_dt_missing; /* what irq_configure_from_dt did not find, to report */

/* Summarise what the device tree told us. */
static void dt_report(uint64_t hartid)
{
    con_section("device tree");
    con_kv("blob", "0x%016lx  %lu bytes", dt_blob_addr(), dt_blob_size());
    con_kv("ram", "0x%016lx  %lu MiB", dt_ram_base(),
           dt_ram_size() / (1024 * 1024));
    con_kv("timebase", "%lu Hz", dt_timebase_hz());

    for (unsigned i = 0; i < dt_reserved_count(); i++) {
        struct dt_range r = dt_reserved(i);

        con_kv("reserved", "0x%016lx + 0x%lx", r.base, r.size);
    }

    if ((irq_dt_missing & IRQ_DT_NO_UART) != 0) {
        con_warn("no usable ns16550a uart in the device tree: using 0x%lx, irq %u",
                 uart_base(), uart_irq_source());
    } else {
        con_ok("uart: ns16550a at 0x%lx, irq %u (from the device tree)", uart_base(),
               uart_irq_source());
    }
    if ((irq_dt_missing & IRQ_DT_NO_PLIC) != 0) {
        con_warn("no plic in the device tree: using the virt machine's");
    } else if ((irq_dt_missing & IRQ_DT_NO_CONTEXT) != 0) {
        con_warn("plic: no context for hart %lu in the device tree: using 2h+1", hartid);
    } else {
        con_ok("plic: interrupt context for this hart from the device tree");
    }

    unsigned virtio = 0;
    while (dt_find_compatible("virtio,mmio", virtio) != NULL) {
        virtio++;
    }
    con_kv("virtio-mmio", "%u devices", virtio);
}

static void pmm_selftest(void)
{
    uint64_t free_before = pmm_free_pages();
    void *a = pmm_alloc();
    void *b = pmm_alloc();
    void *c = pmm_alloc();

    if (a == NULL || b == NULL || c == NULL) {
        panic("pmm_selftest: out of memory");
    }
    con_kv("alloc", "a=%p b=%p c=%p", a, b, c);

    pmm_free(b);
    void *d = pmm_alloc();
    if (d == b) {
        con_ok("a freed page is handed out again first");
    } else {
        con_fail("freed page was not reused (got %p, expected %p)", d, b);
    }

    pmm_free(a);
    pmm_free(c);
    pmm_free(d);
    if (pmm_free_pages() == free_before) {
        con_ok("all pages returned (%lu free)", pmm_free_pages());
    } else {
        con_fail("page leak: %lu free, expected %lu", pmm_free_pages(),
                 free_before);
    }
}

/* Create a job address space, map one private page into it, write through
 * that mapping, then read the page back through the kernel's own mapping.
 * The kernel space must not see USER_BASE at all. */
static void vm_selftest(void)
{
    uint64_t free_before = pmm_free_pages();

    pagetable_t job = vm_new_space();
    void *page = pmm_alloc();
    if (job == NULL || page == NULL) {
        panic("vm_selftest: out of memory");
    }
    if (vm_map(job, USER_BASE, (uint64_t)(uintptr_t)page, PAGE_SIZE,
               PTE_R | PTE_W | PTE_U) != 0) {
        panic("vm_selftest: vm_map failed");
    }

    con_kv("job space", "USER_BASE -> 0x%lx", vm_translate(job, USER_BASE));
    con_kv("kernel space", "USER_BASE -> 0x%lx (0 = unmapped)",
           vm_translate(vm_kernel_root(), USER_BASE));

    /* The page has the U bit, so S-mode needs SUM set to touch it. */
    vm_activate(job);
    csr_set(sstatus, SSTATUS_SUM);
    *(volatile uint64_t *)USER_BASE = TEST_MAGIC;
    csr_clear(sstatus, SSTATUS_SUM);
    vm_activate(vm_kernel_root());

    uint64_t seen = *(volatile uint64_t *)page;
    if (seen == TEST_MAGIC) {
        con_ok("a write through the job mapping shows up in the kernel mapping");
    } else {
        con_fail("the job and kernel views of the page differ");
    }

    vm_unmap(job, USER_BASE, PAGE_SIZE, 1);
    vm_free_space(job);
    if (pmm_free_pages() == free_before) {
        con_ok("address space torn down, no pages leaked");
    } else {
        con_fail("page leak after tearing down the address space");
    }
}

static void blk_io_test(uint8_t *saved, uint8_t *pattern, uint8_t *readback)
{
    char text[61];
    unsigned n = 0;

    if (blk_read(0, readback, 1) != 0) {
        con_fail("read of sector 0");
        return;
    }
    while (n < sizeof text - 1 && readback[n] >= 0x20 && readback[n] < 0x7f) {
        text[n] = (char)readback[n];
        n++;
    }
    text[n] = '\0';
    con_kv("sector 0", "\"%s\"", text);

    if (blk_read(0, readback, BLK_MAX_SECTORS) != 0) {
        con_fail("multi-sector read");
        return;
    }
    con_ok("multi-sector read (%u sectors)", BLK_MAX_SECTORS);

    if (blk_read_only()) {
        con_warn("read-only device, skipping the write test");
        return;
    }

    /* Sector 1: save it, overwrite it, read it back, then restore it. */
    if (blk_read(1, saved, 1) != 0) {
        con_fail("read of sector 1");
        return;
    }
    for (unsigned i = 0; i < BLK_SECTOR_SIZE; i++) {
        pattern[i] = (uint8_t)(i * 7 + 13);
    }
    if (blk_write(1, pattern, 1) != 0 || blk_read(1, readback, 1) != 0) {
        con_fail("write or read-back of sector 1");
        return;
    }
    if (memcmp(pattern, readback, BLK_SECTOR_SIZE) == 0) {
        con_ok("write and read-back of sector 1");
    } else {
        con_fail("sector 1 read back differently from what was written");
    }
    if (blk_write(1, saved, 1) != 0) {
        con_warn("could not restore sector 1");
    }
}

static void blk_selftest(void)
{
    con_section("block device");

    if (blk_init() != 0) {
        con_warn("no virtio-blk device found (is disk.img attached? see the Makefile)");
        return;
    }

    uint64_t sectors = blk_sector_count();
    con_kv("capacity", "%lu sectors (%lu MiB)%s", sectors,
           sectors * BLK_SECTOR_SIZE / (1024 * 1024),
           blk_read_only() ? ", read-only" : "");

    uint64_t free_before = pmm_free_pages();
    uint8_t *saved = pmm_alloc();
    uint8_t *pattern = pmm_alloc();
    uint8_t *readback = pmm_alloc();
    if (saved == NULL || pattern == NULL || readback == NULL) {
        panic("blk_selftest: out of memory");
    }

    blk_io_test(saved, pattern, readback);

    pmm_free(saved);
    pmm_free(pattern);
    pmm_free(readback);
    if (pmm_free_pages() != free_before) {
        con_fail("page leak in the block device test");
    }
}

static void spawn(const unsigned char *start, const unsigned char *end,
                  uint64_t arg)
{
    if (job_create(start, (size_t)(end - start), arg) == NULL) {
        panic("user: job_create failed");
    }
}

static void user_selftest(void)
{
    uint64_t free_before = pmm_free_pages();

    con_section("user mode and scheduler");

    kprintf("  a normal job and a job that touches kernel memory:\n  ");
    spawn(user_hello_start, user_hello_end, 0);
    spawn(user_fault_start, user_fault_end, 0);
    sched_run();

    kprintf("\n  two cooperative jobs (yield system call):\n  ");
    spawn(user_yield_start, user_yield_end, 'X');
    spawn(user_yield_start, user_yield_end, 'Y');
    sched_run();

    kprintf("\n  two busy jobs, switched by the timer:\n  ");
    uint64_t ticks_before = timer_ticks();
    spawn(user_spin_start, user_spin_end, 'A');
    spawn(user_spin_start, user_spin_end, 'B');
    sched_run();
    con_kv("ticks", "%lu elapsed", timer_ticks() - ticks_before);

    kprintf("\n  two jobs that each fill the floating-point registers, and one illegal instruction:\n  ");
    uint32_t bad_before = job_nonzero_exits();
    uint64_t fp_ticks = timer_ticks();
    struct fp_stats fp_before = fp_stats_get();
    spawn(user_fp_start, user_fp_end, 'A');
    spawn(user_fp_start, user_fp_end, 'B');
    spawn(user_illegal_start, user_illegal_end, 0);
    sched_run();
    kprint_ensure_newline();
    uint32_t bad = job_nonzero_exits() - bad_before;
    struct fp_stats fp_after = fp_stats_get();

    if (bad == 1 && fp_after.enables - fp_before.enables != 2) {
        con_fail("the FP unit was switched on %u times for two FP jobs (it must be exactly 2: jobs start with it Off)",
                 fp_after.enables - fp_before.enables);
    } else if (bad == 1) {
        con_ok("each job kept its own floating-point registers; the illegal instruction killed only its job");
    } else {
        struct fp_stats st = fp_stats_get();

        con_fail("%u jobs ended badly (only the illegal-instruction job should)", bad);
        kprintf("  (an exit code of N means: round N/256, register N%%256 - 1; FP unit given %u, loaded %u, "
                "saved %u times; %lu ticks)\n",
                st.enables, st.loads, st.saves, timer_ticks() - fp_ticks);
    }

    if (pmm_free_pages() == free_before) {
        con_ok("all job memory returned");
    } else {
        con_fail("page leak after the jobs finished");
    }
}

/* Descriptor arrays, from a program that grows, shrinks and closes them (see user_blobs.S). */
static void array_selftest(void)
{
    uint64_t free_before = pmm_free_pages();
    struct {
        uint64_t mode;
        int64_t want;
        const char *what;
    } runs[] = {
        {0, 0, "grow, shrink, regrow gives zeros, bad handles, close, 16 handles"},
        {1, 1, "an access past the end of an array ends the job as an index trap"},
        {2, -1, "the descriptor page is read-only"},
    };

    con_section("arrays");
    for (unsigned i = 0; i < sizeof runs / sizeof runs[0]; i++) {
        spawn(user_array_start, user_array_end, runs[i].mode);
        sched_run();
        kprint_ensure_newline();
        if (job_last_exit_code() == runs[i].want) {
            con_ok("%s", runs[i].what);
        } else {
            con_fail("%s: the job ended with code %ld, expected %ld", runs[i].what,
                     (long)job_last_exit_code(), (long)runs[i].want);
        }
    }
    if (pmm_free_pages() == free_before && array_in_use() == 0) {
        con_ok("all array memory returned, including the array left open");
    } else {
        con_fail("array leak: %lu pages free, expected %lu; %u arrays left",
                 pmm_free_pages(), free_before, array_in_use());
    }
}

#define RESTART_QUICK_MAX 5 /* runs of BIN/INIT shorter than a second that stop the restarting */

/* Run BIN/INIT from the disk, if there is one: the first program that is not
 * part of the kernel. See `make install-demo`. */
static void run_init(void)
{
    const char *why = NULL;

    con_section("init");
    if (fs_lookup("BIN/INIT") < 0) {
        kprintf("  no BIN/INIT on the disk (try: make install-demo)\n");
        return;
    }
    rx_clear(); /* keys pressed during the boot tests are not for the first program */

    /* Like init on Unix: when the program ends, run it again, so that leaving
     * the shell gives a new one. If it keeps ending at once (it is broken, or
     * cannot start), give up instead of looping for ever. */
    unsigned quick = 0;

    for (;;) {
        uint64_t started = timer_ticks();

        kprintf("  BIN/INIT: ");
        if (load_program("BIN/INIT", 0, &why) == NULL) {
            kprint_ensure_newline();
            con_fail("BIN/INIT was not run: %s", why);
            return;
        }
        sched_run();
        kprintf("\n");

        quick = timer_ticks() - started < TIMER_HZ ? quick + 1 : 0;
        if (quick >= RESTART_QUICK_MAX) {
            con_warn("BIN/INIT ended %u times in a row within a second: not restarting", quick);
            return;
        }
        kprint_ensure_newline();
        con_ok("BIN/INIT ended; starting it again");
        rx_clear(); /* typed-ahead keys belong to the old program */
    }
}

/* Called from entry.S with the SBI boot arguments. */
void kmain(uint64_t hartid, uint64_t dtb)
{
    cpu_boot_init(hartid);
    kernel_lock(); /* held from here on, except while the hart waits in wfi */

#if CON_CLEAR_ON_BOOT
    con_clear();
#endif
    con_banner("RV64 Burroughs-style OS",
               "prototype kernel  -  built " __DATE__ " " __TIME__);

    con_section("boot");
    con_kv("hart", "%lu", hartid);
    con_kv("dtb", "0x%016lx", dtb);
    trap_init();
    con_ok("trap vector installed");

    dt_init(dtb);
    irq_dt_missing = irq_configure_from_dt(hartid);
    dt_report(hartid);

    con_section("memory");
    pmm_init();
    con_kv("pool", "0x%016lx - 0x%016lx", pmm_pool_start(), pmm_pool_end());
    con_kv("pages", "%lu free (%lu MiB)", pmm_total_pages(),
           pmm_total_pages() * PAGE_SIZE / (1024 * 1024));
    pmm_selftest();

    con_section("paging");
    kvm_init();
    /* If the machine hangs here, this line stays on screen; on success it
     * is replaced by the result. */
    kprintf("  enabling Sv39 ...");
    kvm_enable();
    con_clear_line();
    con_ok("Sv39 enabled, kernel mapped with W^X");
    vm_selftest();

    blk_selftest();
    if (blk_sector_count() != 0) {
        fs_selftest(); /* only when a disk was found */
    }

    con_section("timer");
    timer_init();
    con_ok("timer running at %d Hz", TIMER_HZ);
    irq_init(hartid);
    irq_selftest();

    smp_start();

    user_selftest();
    array_selftest();
    if (fs_total_blocks() != 0) {
        code_selftest(); /* needs the file system */
        smp_release();   /* the tests above run on this hart alone; now the others join in */
        run_init();
    }

    /* To see the kernel mappings enforce permissions, uncomment one and
     * expect a trap report, then a halt:
     *   store to kernel text -> store page fault (cause 15):
     *     *(volatile uint8_t *)0x80200000 = 0;
     *   read of the firmware region, left unmapped -> load page fault (13):
     *     (void)*(volatile uint8_t *)0x80000000;
     */

    con_section("running");
    kprintf("  idle; leave QEMU with Ctrl-A then X\n\n");

    /* A status line that updates in place, a few times a second. */
    static const char spinner[] = "|/-\\";
    uint64_t last_step = (uint64_t)-1;

    for (;;) {
        kernel_unlock();
        __asm__ volatile("wfi");
        kernel_lock();

        uint64_t ticks = timer_ticks();
        uint64_t step = ticks / (TIMER_HZ / 4);

        if (step == last_step) {
            continue;
        }
        last_step = step;

        con_clear_line();
        kprintf("  %c uptime %lu s   free pages %lu/%lu", spinner[step % 4],
                ticks / TIMER_HZ, pmm_free_pages(), pmm_total_pages());
    }
}
