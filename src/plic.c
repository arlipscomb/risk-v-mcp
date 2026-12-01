/* PLIC driver for the QEMU virt machine. See plic.h. */

#include <stdint.h>

#include "panic.h"
#include "plic.h"

#define PLIC_VIRT_BASE 0x0c000000UL

#define PLIC_PRIORITY(src)  (base + 4UL * (src))
#define PLIC_ENABLE(ctx)    (base + 0x2000UL + 0x80UL * (ctx))
#define PLIC_THRESHOLD(ctx) (base + 0x200000UL + 0x1000UL * (ctx))
#define PLIC_CLAIM(ctx)     (PLIC_THRESHOLD(ctx) + 4UL)

static uint64_t base = PLIC_VIRT_BASE;
static int64_t configured_context = -1;
static uint32_t context; /* this hart's supervisor-mode context */

void plic_configure(uint64_t address, int64_t ctx)
{
    base = address;
    configured_context = ctx;
}

static volatile uint32_t *reg(uint64_t addr)
{
    return (volatile uint32_t *)(uintptr_t)addr;
}

void plic_init(uint64_t hartid)
{
    context = configured_context >= 0 ? (uint32_t)configured_context : (uint32_t)(2 * hartid + 1);
    *reg(PLIC_ENABLE(context)) = 0;     /* no source yet */
    *reg(PLIC_THRESHOLD(context)) = 0;  /* every priority above 0 gets through */
}

void plic_enable(uint32_t source)
{
    if (source == 0 || source > 1023) {
        panic("plic_enable: source out of range");
    }
    *reg(PLIC_PRIORITY(source)) = 1;
    *reg(PLIC_ENABLE(context) + 4UL * (source / 32)) |= 1U << (source % 32);
}

uint32_t plic_claim(void)
{
    return *reg(PLIC_CLAIM(context));
}

void plic_complete(uint32_t source)
{
    *reg(PLIC_CLAIM(context)) = source;
}
