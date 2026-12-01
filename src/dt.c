/* Device tree parsing: RAM, reserved ranges, timebase and a device table.
 *
 * A single pass over the tree with a small state machine. Each node's
 * properties are collected while it is open and acted on when it closes,
 * using the #address-cells and #size-cells of its parent to decode "reg".
 * Per the device tree spec those two properties are not inherited: a node
 * that does not set them gives its children the defaults (2 and 1).
 */

#include <stddef.h>
#include <stdint.h>

#include "dt.h"
#include "fdt.h"
#include "panic.h"

#define MAX_DEPTH   16
#define MAX_RAM     4
#define MAX_RANGES  16
#define MAX_DEVICES 64
#define MAX_HARTS   16

#define IRQ_S_EXTERNAL 9 /* the interrupt number of a hart's supervisor external interrupt */

extern char __kernel_start[];

struct node {
    const char *name;
    const void *compat;
    uint32_t compat_len;
    const void *reg;
    uint32_t reg_len;
    const void *irq;      /* "interrupts" */
    uint32_t irq_len;
    const void *irq_ext;  /* "interrupts-extended": (phandle, number...) entries */
    uint32_t irq_ext_len;
    uint32_t phandle;
    int is_memory;
};

struct parser {
    struct node nodes[MAX_DEPTH];
    uint32_t addr_cells[MAX_DEPTH]; /* cells for children of nodes[depth] */
    uint32_t size_cells[MAX_DEPTH];
};

static struct parser parser;

static struct dt_range ram[MAX_RAM];
static unsigned ram_count;
static struct dt_range kernel_ram;

static struct dt_range reserved[MAX_RANGES];
static unsigned reserved_count;

static struct dt_device devices[MAX_DEVICES];
static unsigned device_count;

/* The interrupt controller of each hart (a child of its cpu node), by phandle. */
static struct {
    uint64_t hartid;
    uint32_t phandle;
} cpu_intc[MAX_HARTS];
static unsigned cpu_intc_count;

/* The hart id of every cpu node, in tree order. */
static uint64_t cpu_ids[MAX_HARTS];
static unsigned cpu_count;

static uint64_t timebase_hz;
static uint64_t blob_addr;
static uint64_t blob_size;

static uint64_t read_cells(const uint8_t *p, uint32_t cells)
{
    return cells == 2 ? fdt_read64(p) : fdt_read32(p);
}

/* Decode the index-th (address, size) pair of n's "reg". Returns 0, or -1 if
 * there is no such entry or the cell counts are not 1 or 2. */
static int reg_entry(const struct node *n, uint32_t ac, uint32_t sc,
                     unsigned index, uint64_t *base, uint64_t *size)
{
    if (ac < 1 || ac > 2 || sc < 1 || sc > 2) {
        return -1;
    }

    uint32_t entry_len = (ac + sc) * 4;
    uint64_t off = (uint64_t)index * entry_len;

    if (off + entry_len > n->reg_len) {
        return -1;
    }

    const uint8_t *p = (const uint8_t *)n->reg + off;
    *base = read_cells(p, ac);
    *size = read_cells(p + ac * 4, sc);
    return 0;
}

static void add_ram(uint64_t base, uint64_t size)
{
    if (size == 0) {
        return;
    }
    if (ram_count == MAX_RAM) {
        panic("dt: too many memory regions");
    }
    ram[ram_count].base = base;
    ram[ram_count].size = size;
    ram_count++;
}

static void add_reserved(uint64_t base, uint64_t size)
{
    if (size == 0) {
        return;
    }
    if (reserved_count == MAX_RANGES) {
        panic("dt: too many reserved ranges");
    }
    reserved[reserved_count].base = base;
    reserved[reserved_count].size = size;
    reserved_count++;
}

static void finish_node(struct parser *ps, int depth)
{
    struct node *n = &ps->nodes[depth];

    if (depth >= 2 && n->phandle != 0 && fdt_strstarts(n->name, "interrupt-controller") &&
        fdt_strstarts(ps->nodes[depth - 1].name, "cpu@") && ps->nodes[depth - 1].reg != NULL &&
        cpu_intc_count < MAX_HARTS) {
        /* the cpu node's "reg" is its hart id, in the cells of the "cpus" node */
        uint32_t ac = ps->addr_cells[depth - 2];

        if (ac >= 1 && ac <= 2 && ps->nodes[depth - 1].reg_len >= ac * 4) {
            cpu_intc[cpu_intc_count].hartid = read_cells(ps->nodes[depth - 1].reg, ac);
            cpu_intc[cpu_intc_count].phandle = n->phandle;
            cpu_intc_count++;
        }
    }
    if (depth == 2 && fdt_strstarts(n->name, "cpu@") && n->reg != NULL && cpu_count < MAX_HARTS) {
        uint32_t cac = ps->addr_cells[1];

        if (cac >= 1 && cac <= 2 && n->reg_len >= cac * 4) {
            cpu_ids[cpu_count++] = read_cells(n->reg, cac);
        }
    }
    if (depth == 0 || n->reg == NULL) {
        return;
    }

    uint32_t ac = ps->addr_cells[depth - 1];
    uint32_t sc = ps->size_cells[depth - 1];
    int in_reserved_memory =
        depth == 2 && fdt_streq(ps->nodes[1].name, "reserved-memory");
    uint64_t base;
    uint64_t size;

    for (unsigned i = 0; reg_entry(n, ac, sc, i, &base, &size) == 0; i++) {
        if (n->is_memory) {
            add_ram(base, size);
        } else if (in_reserved_memory) {
            add_reserved(base, size);
        } else if (i == 0 && n->compat != NULL && device_count < MAX_DEVICES) {
            struct dt_device *d = &devices[device_count++];

            d->name = n->name;
            d->compatible = n->compat;
            d->compat_len = n->compat_len;
            d->base = base;
            d->size = size;
            d->irq = n->irq != NULL && n->irq_len >= 4 ? fdt_read32(n->irq) : 0;
            d->irq_ext = n->irq_ext;
            d->irq_ext_len = n->irq_ext_len;
        }
    }
}

static void visit(void *ctx, enum fdt_event event, int depth, const char *name,
                  const void *value, uint32_t len)
{
    struct parser *ps = ctx;

    if (depth >= MAX_DEPTH) {
        return; /* too deep to matter for anything recorded here */
    }

    switch (event) {
    case FDT_EV_BEGIN_NODE:
        ps->nodes[depth] = (struct node){ .name = name };
        ps->addr_cells[depth] = 2;
        ps->size_cells[depth] = 1;
        break;

    case FDT_EV_END_NODE:
        finish_node(ps, depth);
        break;

    case FDT_EV_PROP: {
        struct node *n = &ps->nodes[depth];

        if (fdt_streq(name, "#address-cells") && len == 4) {
            ps->addr_cells[depth] = fdt_read32(value);
        } else if (fdt_streq(name, "#size-cells") && len == 4) {
            ps->size_cells[depth] = fdt_read32(value);
        } else if (fdt_streq(name, "compatible")) {
            n->compat = value;
            n->compat_len = len;
        } else if (fdt_streq(name, "reg")) {
            n->reg = value;
            n->reg_len = len;
        } else if (fdt_streq(name, "interrupts")) {
            n->irq = value;
            n->irq_len = len;
        } else if (fdt_streq(name, "interrupts-extended")) {
            n->irq_ext = value;
            n->irq_ext_len = len;
        } else if (fdt_streq(name, "phandle") && len == 4) {
            n->phandle = fdt_read32(value);
        } else if (fdt_streq(name, "device_type")) {
            n->is_memory = fdt_stringlist_contains(value, len, "memory");
        } else if (fdt_streq(name, "timebase-frequency") && timebase_hz == 0) {
            if (len == 4) {
                timebase_hz = fdt_read32(value);
            } else if (len == 8) {
                timebase_hz = fdt_read64(value);
            }
        }
        break;
    }
    }
}

void dt_init(uint64_t dtb)
{
    struct fdt fdt;

    if (dtb == 0 || fdt_open(&fdt, (const void *)(uintptr_t)dtb) != 0) {
        panic("dt: invalid device tree blob");
    }
    if (fdt_walk(&fdt, visit, &parser) != 0) {
        panic("dt: malformed device tree");
    }

    blob_addr = dtb;
    blob_size = fdt.total_size;

    uint64_t base;
    uint64_t size;
    for (unsigned i = 0; fdt_rsvmap(&fdt, i, &base, &size) == 0; i++) {
        add_reserved(base, size);
    }
    add_reserved(blob_addr, blob_size);

    uint64_t kernel = (uint64_t)(uintptr_t)__kernel_start;
    int found = 0;
    for (unsigned i = 0; i < ram_count; i++) {
        if (kernel >= ram[i].base && kernel - ram[i].base < ram[i].size) {
            kernel_ram = ram[i];
            found = 1;
            break;
        }
    }
    if (!found) {
        panic("dt: no memory region contains the kernel");
    }
    if (timebase_hz == 0) {
        panic("dt: no timebase-frequency");
    }
}

uint64_t dt_blob_addr(void)
{
    return blob_addr;
}

uint64_t dt_blob_size(void)
{
    return blob_size;
}

uint64_t dt_ram_base(void)
{
    return kernel_ram.base;
}

uint64_t dt_ram_size(void)
{
    return kernel_ram.size;
}

uint64_t dt_ram_end(void)
{
    return kernel_ram.base + kernel_ram.size;
}

uint64_t dt_timebase_hz(void)
{
    return timebase_hz;
}

unsigned dt_reserved_count(void)
{
    return reserved_count;
}

struct dt_range dt_reserved(unsigned index)
{
    if (index >= reserved_count) {
        panic("dt_reserved: index out of range");
    }
    return reserved[index];
}

const struct dt_device *dt_find_compatible(const char *compat, unsigned nth)
{
    for (unsigned i = 0; i < device_count; i++) {
        if (fdt_stringlist_contains(devices[i].compatible,
                                    devices[i].compat_len, compat)) {
            if (nth == 0) {
                return &devices[i];
            }
            nth--;
        }
    }
    return NULL;
}

unsigned dt_cpu_count(void)
{
    return cpu_count;
}

uint64_t dt_cpu_hartid(unsigned index)
{
    return index < cpu_count ? cpu_ids[index] : (uint64_t)-1;
}

int64_t dt_plic_context(const struct dt_device *plic, uint64_t hartid)
{
    uint32_t phandle = 0;

    for (unsigned i = 0; i < cpu_intc_count; i++) {
        if (cpu_intc[i].hartid == hartid) {
            phandle = cpu_intc[i].phandle;
        }
    }
    if (plic == NULL || phandle == 0 || plic->irq_ext == NULL) {
        return -1;
    }
    /* One entry (phandle, interrupt number) per context: the one for this
     * hart's supervisor external interrupt is the context. */
    const uint8_t *p = plic->irq_ext;

    for (uint32_t i = 0; (i + 1) * 8 <= plic->irq_ext_len; i++) {
        if (fdt_read32(p + 8 * i) == phandle && fdt_read32(p + 8 * i + 4) == IRQ_S_EXTERNAL) {
            return (int64_t)i;
        }
    }
    return -1;
}
