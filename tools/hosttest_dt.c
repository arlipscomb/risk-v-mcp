/* Host-side test of the device tree reader (src/dt.c, src/fdt.c): builds device
 * tree blobs the way QEMU's virt machine does (a UART, a PLIC with one
 * context pair per hart, harts with their own interrupt controllers), plus
 * damaged variants, and checks what the kernel would configure from them.
 * dt.c keeps its results in static variables, so each scenario runs in its own
 * child process. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "dt.h"
#include "fdt.h"

char __kernel_start[64]; /* dt_init wants the kernel inside a RAM region */

static const char *panic_msg;

void panic(const char *msg)
{
    printf("panic: %s\n", msg);
    exit(42);
}

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define EQ(a, b) do { long long x_ = (long long)(a), y_ = (long long)(b); \
    if (x_ != y_) { printf("FAIL line %d: %s is %lld, wanted %lld\n", __LINE__, #a, x_, y_); failures++; } } while (0)

/* ---- a blob builder ---- */

static uint8_t st[8192];   /* structure block */
static size_t st_n;
static char strs[2048];    /* strings block */
static size_t strs_n;
static uint8_t blob[16384];

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void w32(uint32_t v)
{
    put32(st + st_n, v);
    st_n += 4;
}

static void pad4(void)
{
    while (st_n % 4 != 0) {
        st[st_n++] = 0;
    }
}

static void begin(const char *name)
{
    w32(1);
    memcpy(st + st_n, name, strlen(name) + 1);
    st_n += strlen(name) + 1;
    pad4();
}

static void end(void) { w32(2); }

static uint32_t str_off(const char *name)
{
    for (size_t i = 0; i < strs_n; i += strlen(strs + i) + 1) {
        if (strcmp(strs + i, name) == 0) {
            return (uint32_t)i;
        }
    }
    memcpy(strs + strs_n, name, strlen(name) + 1);
    strs_n += strlen(name) + 1;
    return (uint32_t)(strs_n - strlen(name) - 1);
}

static void prop(const char *name, const void *value, uint32_t len)
{
    w32(3);
    w32(len);
    w32(str_off(name));
    memcpy(st + st_n, value, len);
    st_n += len;
    pad4();
}

static void prop_str(const char *name, const char *s) { prop(name, s, (uint32_t)strlen(s) + 1); }

static void prop_cells(const char *name, int n, const uint32_t *cells)
{
    uint8_t b[64];

    for (int i = 0; i < n; i++) {
        put32(b + 4 * i, cells[i]);
    }
    prop(name, b, (uint32_t)(4 * n));
}

static void prop_u32(const char *name, uint32_t v) { prop_cells(name, 1, &v); }

#define CELLS(...) (const uint32_t[]){ __VA_ARGS__ }
#define PROPC(name, ...) prop_cells(name, (int)(sizeof(CELLS(__VA_ARGS__)) / 4), CELLS(__VA_ARGS__))

struct options {
    int harts;            /* number of cpu nodes */
    int hart_id_base;     /* hart ids start here (they need not start at 0) */
    int plic;             /* 0: no plic node, 1: with interrupts-extended, 2: without it */
    int uart_irq;         /* 0: leave out "interrupts" */
    int uart;             /* 0: no uart node */
    uint64_t plic_base;
    uint64_t uart_base;
    int plic_compat_old;  /* "riscv,plic0" only */
    int nine_first;       /* each hart's contexts in the order S, M (not the virt order) */
};

static void build(const struct options *o)
{
    uint64_t ram = (uint64_t)(uintptr_t)__kernel_start & ~0xfffULL;

    st_n = 0;
    strs_n = 0;
    begin("");
    prop_u32("#address-cells", 2);
    prop_u32("#size-cells", 2);

    begin("cpus");
    prop_u32("#address-cells", 1);
    prop_u32("#size-cells", 0);
    prop_u32("timebase-frequency", 10000000);
    for (int h = 0; h < o->harts; h++) {
        char name[32];

        snprintf(name, sizeof name, "cpu@%d", h + o->hart_id_base);
        begin(name);
        prop_str("device_type", "cpu");
        prop_u32("reg", (uint32_t)(h + o->hart_id_base));
        begin("interrupt-controller");
        prop_str("compatible", "riscv,cpu-intc");
        prop_u32("phandle", (uint32_t)(0x10 + h));
        end();
        end();
    }
    end();

    begin("memory@80000000"); /* named like virt's, placed where the test's "kernel" is */
    prop_str("device_type", "memory");
    PROPC("reg", (uint32_t)(ram >> 32), (uint32_t)ram, 0, 0x100000);
    end();

    begin("soc");
    prop_u32("#address-cells", 2);
    prop_u32("#size-cells", 2);
    if (o->plic != 0) {
        begin("plic@c000000");
        if (o->plic_compat_old) {
            prop_str("compatible", "riscv,plic0");
        } else { /* the list is "sifive,plic-1.0.0", "riscv,plic0" */
            prop("compatible", "sifive,plic-1.0.0\0riscv,plic0", 30);
        }
        PROPC("reg", (uint32_t)(o->plic_base >> 32), (uint32_t)o->plic_base, 0, 0x600000);
        if (o->plic == 1) {
            uint32_t ext[64];
            int n = 0;

            for (int h = 0; h < o->harts; h++) {
                uint32_t ph = (uint32_t)(0x10 + h);

                ext[n++] = ph;
                ext[n++] = o->nine_first ? 9 : 11;
                ext[n++] = ph;
                ext[n++] = o->nine_first ? 11 : 9;
            }
            prop_cells("interrupts-extended", n, ext);
        }
        end();
    }
    if (o->uart != 0) {
        begin("serial@10000000");
        prop_str("compatible", "ns16550a");
        PROPC("reg", (uint32_t)(o->uart_base >> 32), (uint32_t)o->uart_base, 0, 0x100);
        if (o->uart_irq != 0) {
            prop_u32("interrupts", (uint32_t)o->uart_irq);
        }
        end();
    }
    end();
    end(); /* root */
    w32(9);

    /* header, an empty reservation block, the structure and strings blocks */
    size_t off_rsv = 40, off_st = off_rsv + 16, off_str = off_st + st_n, total = off_str + strs_n;

    memset(blob, 0, sizeof blob);
    put32(blob + 0, 0xd00dfeed);
    put32(blob + 4, (uint32_t)total);
    put32(blob + 8, (uint32_t)off_st);
    put32(blob + 12, (uint32_t)off_str);
    put32(blob + 16, (uint32_t)off_rsv);
    put32(blob + 20, 17);
    put32(blob + 24, 16);
    put32(blob + 28, 0);
    put32(blob + 32, (uint32_t)strs_n);
    put32(blob + 36, (uint32_t)st_n);
    memcpy(blob + off_st, st, st_n);
    memcpy(blob + off_str, strs, strs_n);
}

static struct options virt(int harts)
{
    return (struct options){ .harts = harts, .plic = 1, .uart = 1, .uart_irq = 10,
                             .plic_base = 0x0c000000, .uart_base = 0x10000000 };
}

/* ---- scenarios, each in a child process ---- */

static const struct dt_device *find_plic(void)
{
    const struct dt_device *p = dt_find_compatible("sifive,plic-1.0.0", 0);

    return p != NULL ? p : dt_find_compatible("riscv,plic0", 0);
}

static void scenario_virt(void)
{
    struct options o = virt(2);

    build(&o);
    dt_init((uint64_t)(uintptr_t)blob);
    const struct dt_device *u = dt_find_compatible("ns16550a", 0);
    const struct dt_device *p = find_plic();

    CHECK(u != NULL && p != NULL);
    EQ(u->base, 0x10000000);
    EQ(u->irq, 10);
    EQ(p->base, 0x0c000000);
    EQ(p->size, 0x600000);
    EQ(dt_cpu_count(), 2);
    EQ(dt_cpu_hartid(0), 0);
    EQ(dt_cpu_hartid(1), 1);
    EQ(dt_plic_context(p, 0), 1);       /* hart 0: contexts 0 (M) and 1 (S) */
    EQ(dt_plic_context(p, 1), 3);       /* hart 1: contexts 2 and 3 */
    EQ(dt_plic_context(p, 2), -1);      /* no such hart */
    EQ(dt_plic_context(NULL, 0), -1);
    EQ(dt_timebase_hz(), 10000000);
}

static void scenario_nine_first(void)
{
    struct options o = virt(2);

    o.nine_first = 1; /* an unusual order: the S context is first for each hart */
    build(&o);
    dt_init((uint64_t)(uintptr_t)blob);
    const struct dt_device *p = find_plic();

    EQ(dt_plic_context(p, 0), 0);
    EQ(dt_plic_context(p, 1), 2);
}

static void scenario_hart_ids(void)
{
    struct options o = virt(3);

    o.hart_id_base = 5; /* harts 5, 6, 7: not the same as their position */
    build(&o);
    dt_init((uint64_t)(uintptr_t)blob);
    const struct dt_device *p = find_plic();

    EQ(dt_cpu_count(), 3);
    EQ(dt_cpu_hartid(0), 5);
    EQ(dt_cpu_hartid(1), 6);
    EQ(dt_cpu_hartid(2), 7);
    EQ(dt_cpu_hartid(3), (uint64_t)-1);
    EQ(dt_plic_context(p, 5), 1);
    EQ(dt_plic_context(p, 6), 3);
    EQ(dt_plic_context(p, 7), 5);
    EQ(dt_plic_context(p, 0), -1);
}

static void scenario_other_board(void)
{
    struct options o = virt(1);

    o.uart_base = 0x20001000;
    o.uart_irq = 33;       /* beyond 31: needs the second enable word */
    o.plic_base = 0x0e000000;
    o.plic_compat_old = 1;
    build(&o);
    dt_init((uint64_t)(uintptr_t)blob);
    const struct dt_device *u = dt_find_compatible("ns16550a", 0);
    const struct dt_device *p = find_plic();

    CHECK(u != NULL && p != NULL);
    EQ(u->base, 0x20001000);
    EQ(u->irq, 33);
    EQ(p->base, 0x0e000000);
    EQ(dt_plic_context(p, 0), 1);
}

static void scenario_no_ext(void)
{
    struct options o = virt(1);

    o.plic = 2; /* a plic that does not say which context is whose */
    build(&o);
    dt_init((uint64_t)(uintptr_t)blob);
    const struct dt_device *p = find_plic();

    CHECK(p != NULL);
    EQ(dt_plic_context(p, 0), -1);
}

static void scenario_no_irq(void)
{
    struct options o = virt(1);

    o.uart_irq = 0;
    build(&o);
    dt_init((uint64_t)(uintptr_t)blob);
    const struct dt_device *u = dt_find_compatible("ns16550a", 0);

    CHECK(u != NULL);
    EQ(u->irq, 0);
}

static void scenario_no_devices(void)
{
    struct options o = virt(1);

    o.uart = 0;
    o.plic = 0;
    build(&o);
    dt_init((uint64_t)(uintptr_t)blob);
    CHECK(dt_find_compatible("ns16550a", 0) == NULL);
    CHECK(find_plic() == NULL);
    EQ(dt_plic_context(NULL, 0), -1);
    EQ(dt_cpu_count(), 1); /* cpus are listed whether or not devices are */
}

static const struct {
    const char *name;
    void (*fn)(void);
} scenarios[] = {
    { "virt machine, two harts", scenario_virt },
    { "contexts in the other order", scenario_nine_first },
    { "hart ids that are not 0..n-1", scenario_hart_ids },
    { "another board: old plic name, irq above 31", scenario_other_board },
    { "plic without interrupts-extended", scenario_no_ext },
    { "uart without interrupts", scenario_no_irq },
    { "no uart and no plic", scenario_no_devices },
};

int main(void)
{
    for (size_t i = 0; i < sizeof scenarios / sizeof scenarios[0]; i++) {
        fflush(stdout);
        pid_t pid = fork();

        if (pid == 0) {
            scenarios[i].fn();
            exit(failures == 0 ? 0 : 1);
        }
        int status = 0;

        waitpid(pid, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            printf("FAIL scenario: %s\n", scenarios[i].name);
            failures++;
        }
    }
    (void)panic_msg;
    if (failures == 0) {
        printf("device tree host test: all checks passed\n");
        return 0;
    }
    printf("device tree host test: %d failure(s)\n", failures);
    return 1;
}
