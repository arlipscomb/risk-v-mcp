/* Descriptor arrays. See array.h and syscall.h.
 *
 * An array's pages are owned by its table entry, which lists them in a two-level directory
 * (a page of pointers to pages of page addresses: 512 x 512 pages = 1 GiB, the most an array can
 * hold, and nothing is spent on an array that is small). A job's mapping of the array is a
 * range of that job's slot for the handle. Mappings never own pages: vm_unmap is always called
 * without freeing, and the pages go back to pmm only when the last handle is closed or the array
 * shrinks.
 *
 * Order matters, because other code may be reading the descriptor while the kernel works (jobs
 * on other harts run without the kernel lock):
 *   grow:   allocate everything, map everything, only then publish the larger length;
 *   shrink: publish the smaller length first, then unmap, then free the pages.
 * Before pages of an array a second job can see are freed, every hart that may hold a stale
 * translation must be flushed. A private array has one job, which is running on the hart making
 * the call, and vm_unmap flushes that hart, so nothing more is needed yet.
 */

#include <stddef.h>
#include <stdint.h>

#include "array.h"
#include "lockcheck.h"
#include "mem.h"
#include "memlayout.h"
#include "pmm.h"
#include "syscall.h"
#include "vm.h"

_Static_assert(ARRAY_DESC_VA == USER_BASE + 0x80000000UL, "descriptor page address");
_Static_assert(ARRAY_WINDOW_VA == USER_BASE + 0x100000000UL, "array window address");
_Static_assert(ARRAY_WINDOW_VA + (uint64_t)SYS_MAX_ARRAYS * ARRAY_SLOT <= USER_TOP,
               "array window must fit below USER_TOP");
_Static_assert(ARRAY_SLOT == 512UL * 512UL * 4096UL, "a slot is what the directory can hold");
_Static_assert((uint64_t)SYS_MAX_ARRAYS * ARRAY_DESC_SIZE <= 4096, "descriptors must fit one page");

struct array_desc {
    uint64_t base;
    uint64_t nbytes;
    uint64_t elsize;
    uint64_t flags;
};

_Static_assert(sizeof(struct array_desc) == ARRAY_DESC_SIZE, "descriptor layout");

struct array_obj {
    int used;
    unsigned refs;     /* handles held by jobs */
    uint64_t elsize;   /* 1 or 8 */
    uint64_t nbytes;   /* length in bytes */
    uint64_t npages;   /* pages that exist: ceil(nbytes / PAGE_SIZE) */
    uint64_t *dir;     /* 512 pointers to leaves; NULL while the array has no pages */
};

static struct array_obj table[MAX_ARRAYS];

#define ALL_FLAGS (ARRAY_CREATE | ARRAY_READONLY | ARRAY_BYTES)

unsigned array_in_use(void)
{
    unsigned n = 0;

    for (int i = 0; i < MAX_ARRAYS; i++) {
        n += table[i].used != 0;
    }
    return n;
}

int array_is_window(uint64_t va)
{
    return va >= ARRAY_WINDOW_VA && va < ARRAY_WINDOW_VA + (uint64_t)SYS_MAX_ARRAYS * ARRAY_SLOT;
}

/* ---- the page directory ---- */

static uint64_t page_of(const struct array_obj *o, uint64_t i)
{
    const uint64_t *leaf = (const uint64_t *)(uintptr_t)o->dir[i >> 9];

    return leaf[i & 511];
}

/* Add page number i (the next one). Returns 0, or -1 if memory has run out, in which case
 * nothing new is left allocated. */
static int add_page(struct array_obj *o, uint64_t i)
{
    int fresh_dir = 0;
    int fresh_leaf = 0;

    if (o->dir == NULL) {
        o->dir = pmm_alloc();
        if (o->dir == NULL) {
            return -1;
        }
        fresh_dir = 1;
    }
    uint64_t *leaf = (uint64_t *)(uintptr_t)o->dir[i >> 9];

    if (leaf == NULL) {
        leaf = pmm_alloc();
        if (leaf == NULL) {
            goto fail;
        }
        o->dir[i >> 9] = (uint64_t)(uintptr_t)leaf;
        fresh_leaf = 1;
    }
    void *page = pmm_alloc();

    if (page == NULL) {
        goto fail;
    }
    leaf[i & 511] = (uint64_t)(uintptr_t)page;
    return 0;

fail:
    if (fresh_leaf) {
        pmm_free((void *)(uintptr_t)o->dir[i >> 9]);
        o->dir[i >> 9] = 0;
    }
    if (fresh_dir) {
        pmm_free(o->dir);
        o->dir = NULL;
    }
    return -1;
}

/* Free pages [keep, top), last one first, and the leaves and directory that become empty. */
static void drop_pages(struct array_obj *o, uint64_t keep, uint64_t top)
{
    for (uint64_t i = top; i > keep;) {
        i--;
        uint64_t *leaf = (uint64_t *)(uintptr_t)o->dir[i >> 9];

        pmm_free((void *)(uintptr_t)leaf[i & 511]);
        leaf[i & 511] = 0;
        if ((i & 511) == 0) {
            pmm_free(leaf);
            o->dir[i >> 9] = 0;
        }
    }
    if (keep == 0 && o->dir != NULL) {
        pmm_free(o->dir);
        o->dir = NULL;
    }
}

/* ---- the job side ---- */

static uint64_t slot_va(uint64_t h)
{
    return ARRAY_WINDOW_VA + h * ARRAY_SLOT;
}

static struct array_desc *desc_of(struct job *j, uint64_t h)
{
    return &((struct array_desc *)j->array_desc)[h];
}

static struct array_obj *obj_of(struct job *j, uint64_t h)
{
    if (h >= SYS_MAX_ARRAYS || j->arrays[h] == 0) {
        return NULL;
    }
    return &table[j->arrays[h] - 1];
}

/* The job's descriptor page, made on first use. */
static int ensure_desc_page(struct job *j)
{
    if (j->array_desc != NULL) {
        return 0;
    }
    void *page = pmm_alloc();

    if (page == NULL) {
        return -1;
    }
    if (vm_map(j->space, ARRAY_DESC_VA, (uint64_t)(uintptr_t)page, PAGE_SIZE,
               PTE_R | PTE_U) != 0) {
        pmm_free(page);
        return -1;
    }
    j->array_desc = page;
    return 0;
}

int64_t array_resize(struct job *j, uint64_t h, uint64_t n)
{
    LOCK_CHECK();
    struct array_obj *o = obj_of(j, h);

    if (o == NULL) {
        return E_BADH;
    }
    if (n > ARRAY_SLOT / o->elsize) {
        return E_INVAL;
    }

    uint64_t nbytes = n * o->elsize;
    uint64_t old_pages = o->npages;
    uint64_t new_pages = (nbytes + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t va = slot_va(h);

    if (new_pages > old_pages) {
        uint64_t added = 0; /* pages added to the directory so far */
        uint64_t mapped = 0;

        for (; old_pages + added < new_pages; added++) {
            if (add_page(o, old_pages + added) != 0) {
                goto grow_failed;
            }
        }
        for (; mapped < added; mapped++) {
            uint64_t i = old_pages + mapped;

            if (vm_map(j->space, va + i * PAGE_SIZE, page_of(o, i), PAGE_SIZE,
                       PTE_R | PTE_W | PTE_U) != 0) {
                goto grow_failed;
            }
        }
        o->npages = new_pages;
        o->nbytes = nbytes;
        desc_of(j, h)->nbytes = nbytes; /* the pages are all there: publish the length */
        return 0;

    grow_failed:
        if (mapped > 0) {
            vm_unmap(j->space, va + old_pages * PAGE_SIZE, mapped * PAGE_SIZE, 0);
        }
        drop_pages(o, old_pages, old_pages + added);
        return E_NOMEM;
    }

    /* The same number of pages, or fewer. */
    o->nbytes = nbytes;
    desc_of(j, h)->nbytes = nbytes; /* publish first: nothing may index the pages that go */
    if (new_pages < old_pages) {
        vm_unmap(j->space, va + new_pages * PAGE_SIZE, (old_pages - new_pages) * PAGE_SIZE, 0);
        drop_pages(o, new_pages, old_pages);
        o->npages = new_pages;
    }
    /* What lies beyond the new length in the last page must read as zero if the array grows
     * again, as a new element does. (This also covers a shrink within one page.) */
    if (new_pages > 0 && (nbytes % PAGE_SIZE) != 0) {
        uint8_t *page = (uint8_t *)(uintptr_t)page_of(o, new_pages - 1);

        memset(page + nbytes % PAGE_SIZE, 0, PAGE_SIZE - nbytes % PAGE_SIZE);
    }
    return 0;
}

int64_t array_close(struct job *j, uint64_t h)
{
    LOCK_CHECK();
    struct array_obj *o = obj_of(j, h);

    if (o == NULL) {
        return E_BADH;
    }
    /* This job's view goes first (length 0, then the pages), whatever the others do. */
    desc_of(j, h)->nbytes = 0;
    desc_of(j, h)->base = 0;
    desc_of(j, h)->elsize = 0;
    desc_of(j, h)->flags = 0;
    if (o->npages > 0) {
        vm_unmap(j->space, slot_va(h), o->npages * PAGE_SIZE, 0);
    }
    j->arrays[h] = 0;
    if (--o->refs == 0) {
        drop_pages(o, 0, o->npages);
        memset(o, 0, sizeof *o);
    }
    return 0;
}

int64_t array_open(struct job *j, const char *name, uint64_t flags, uint64_t n)
{
    LOCK_CHECK();
    uint64_t elsize = (flags & ARRAY_BYTES) != 0 ? 1 : 8;
    uint64_t h = 0;
    struct array_obj *o = NULL;

    if ((flags & ~(uint64_t)ALL_FLAGS) != 0 || name != NULL || (flags & ARRAY_READONLY) != 0 ||
        n > ARRAY_SLOT / elsize) {
        return E_INVAL; /* (named and read-only arrays come with the sharing step) */
    }
    while (h < SYS_MAX_ARRAYS && j->arrays[h] != 0) {
        h++;
    }
    if (h == SYS_MAX_ARRAYS) {
        return E_NOHANDLE;
    }
    for (int i = 0; i < MAX_ARRAYS; i++) {
        if (!table[i].used) {
            o = &table[i];
            break;
        }
    }
    if (o == NULL || ensure_desc_page(j) != 0) {
        return E_NOMEM;
    }

    memset(o, 0, sizeof *o);
    o->used = 1;
    o->refs = 1;
    o->elsize = elsize;
    j->arrays[h] = (uint8_t)(o - table + 1);
    desc_of(j, h)->base = slot_va(h);
    desc_of(j, h)->nbytes = 0;
    desc_of(j, h)->elsize = elsize;
    desc_of(j, h)->flags = 0;

    if (n > 0) {
        int64_t e = array_resize(j, h, n);

        if (e != 0) {
            (void)array_close(j, h);
            return e;
        }
    }
    return (int64_t)h;
}

void array_release_all(struct job *j)
{
    LOCK_CHECK();
    for (uint64_t h = 0; h < SYS_MAX_ARRAYS; h++) {
        if (j->arrays[h] != 0) {
            (void)array_close(j, h);
        }
    }
    if (j->array_desc != NULL) {
        vm_unmap(j->space, ARRAY_DESC_VA, PAGE_SIZE, 1);
        j->array_desc = NULL;
    }
}
