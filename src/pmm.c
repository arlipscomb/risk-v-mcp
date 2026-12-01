/* Physical page allocator: a LIFO free list of 4 KiB pages.
 *
 * Free pages hold the list link in their first word. While the MMU is off,
 * physical and virtual addresses are the same, and afterwards the kernel
 * identity-maps all of RAM, so pointers are used directly.
 */

#include <stdint.h>

#include "dt.h"
#include "mem.h"
#include "panic.h"
#include "pmm.h"
#include "lockcheck.h"

#define POISON_BYTE 0xaa

extern char __kernel_end[]; /* from linker.ld, page aligned */

struct free_page {
    struct free_page *next;
};

static struct free_page *free_list;
static uint64_t free_count;
static uint64_t total_count;
static uint64_t pool_start;
static uint64_t pool_end;

/* True if any part of the page at pa lies in a reserved range. */
static int is_reserved(uint64_t pa)
{
    for (unsigned i = 0; i < dt_reserved_count(); i++) {
        struct dt_range r = dt_reserved(i);

        if (pa < r.base + r.size && r.base < pa + PAGE_SIZE) {
            return 1;
        }
    }
    return 0;
}

void pmm_init(void)
{
    uint64_t start = ((uint64_t)(uintptr_t)__kernel_end + PAGE_SIZE - 1) &
                     ~(PAGE_SIZE - 1);
    uint64_t end = dt_ram_end() & ~(PAGE_SIZE - 1);

    pool_start = start;
    pool_end = end;
    free_list = NULL;
    free_count = 0;

    for (uint64_t pa = start; pa + PAGE_SIZE <= end; pa += PAGE_SIZE) {
        if (is_reserved(pa)) {
            continue;
        }
        pmm_free((void *)(uintptr_t)pa);
    }
    total_count = free_count;
}

void *pmm_alloc(void)
{
    LOCK_CHECK();
    struct free_page *page = free_list;

    if (page == NULL) {
        return NULL;
    }
    free_list = page->next;
    free_count--;

    memset(page, 0, PAGE_SIZE);
    return page;
}

void pmm_free(void *page)
{
    LOCK_CHECK();
    uint64_t pa = (uint64_t)(uintptr_t)page;

    if ((pa & (PAGE_SIZE - 1)) != 0 || pa < pool_start ||
        pa + PAGE_SIZE > pool_end) {
        panic("pmm_free: bad page address");
    }

    /* Poison the page so use-after-free shows up as 0xaaaa... values. */
    memset(page, POISON_BYTE, PAGE_SIZE);

    struct free_page *fp = page;
    fp->next = free_list;
    free_list = fp;
    free_count++;
}

uint64_t pmm_free_pages(void)
{
    return free_count;
}

uint64_t pmm_total_pages(void)
{
    return total_count;
}

uint64_t pmm_pool_start(void)
{
    return pool_start;
}

uint64_t pmm_pool_end(void)
{
    return pool_end;
}
