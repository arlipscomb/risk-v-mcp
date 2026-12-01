/* Building a job's user memory from a code file. See loadimg.h. */

#include <stddef.h>
#include <stdint.h>

#include "loadimg.h"
#include "mem.h"
#include "memlayout.h"
#include "pmm.h"
#include "vm.h"

_Static_assert(RVCF_PAGE == PAGE_SIZE, "the code file page size must match the kernel's");
_Static_assert(RVCF_MAX_IMAGE + RVCF_MAX_STACK <= USER_STACK_TOP - USER_BASE,
               "the largest image and the largest stack must not overlap");

void image_init(struct image *im, pagetable_t space)
{
    memset(im, 0, sizeof *im);
    im->space = space;
}

int image_add_region(struct image *im, uint64_t va, uint64_t memsz,
                     uint64_t perms, const void *init, uint64_t initsz)
{
    if (memsz == 0 || initsz > memsz || (va & (PAGE_SIZE - 1)) != 0) {
        return -1;
    }
    /* User memory is always readable; never writable and executable. */
    if ((perms & PTE_R) == 0 || (perms & ~(PTE_R | PTE_W | PTE_X)) != 0 ||
        ((perms & PTE_W) != 0 && (perms & PTE_X) != 0)) {
        return -1;
    }
    if (im->map_count == IMAGE_MAX_MAPS) {
        return -1;
    }

    /* Record the region before mapping it, and count each page only once it is
     * mapped, so image_release sees exactly what exists whatever happens. */
    struct image_map *m = &im->maps[im->map_count++];
    m->va = va;
    m->pages = 0;

    uint64_t npages = (memsz + PAGE_SIZE - 1) / PAGE_SIZE;

    for (uint64_t p = 0; p < npages; p++) {
        uint64_t off = p * PAGE_SIZE;
        void *page = pmm_alloc(); /* zeroed */

        if (page == NULL) {
            return -1;
        }
        if (init != NULL && off < initsz) {
            uint64_t n = initsz - off;

            if (n > PAGE_SIZE) {
                n = PAGE_SIZE;
            }
            memcpy(page, (const uint8_t *)init + off, (size_t)n);
        }
        if (vm_map(im->space, va + off, (uint64_t)(uintptr_t)page, PAGE_SIZE,
                   perms | PTE_U) != 0) {
            pmm_free(page);
            return -1;
        }
        m->pages++;
    }
    return 0;
}

int image_map_file(struct image *im, const struct rvcf_file *f, uint64_t base)
{
    const struct rvcf_header *h = f->hdr;
    const uint8_t *file = (const uint8_t *)h;

    for (uint32_t i = 0; i < h->seg_count; i++) {
        const struct rvcf_segment *s = &f->segs[i];
        uint64_t perms = PTE_R;

        if ((s->flags & RVCF_SEG_W) != 0) {
            perms |= PTE_W;
        }
        if ((s->flags & RVCF_SEG_X) != 0) {
            perms |= PTE_X;
        }
        if (image_add_region(im, base + s->vaddr, s->memsz, perms,
                             s->filesz != 0 ? file + s->file_off : NULL,
                             s->filesz) != 0) {
            return -1;
        }
    }

    /* Relocations: each names a 64-bit word that holds an offset from the
     * image base; add the base. The words live in the pages just filled in,
     * which the kernel reaches through its own identity mapping (rvcf_open has
     * already checked that each one is aligned and inside a segment). */
    for (uint32_t i = 0; i < h->rel_count; i++) {
        uint64_t pa = vm_translate(im->space, base + f->rels[i]);

        if (pa == 0) {
            return -1;
        }
        *(uint64_t *)(uintptr_t)pa += base;
    }
    return 0;
}

int image_load(struct image *im, const struct rvcf_file *f)
{
    const struct rvcf_header *h = f->hdr;

    if (h->kind != RVCF_KIND_PROGRAM) {
        return -1;
    }
    if (image_map_file(im, f, USER_BASE) != 0) {
        return -1;
    }

    uint64_t stack = PAGE_SIZE;
    if (h->stack_size != 0) {
        stack = ((uint64_t)h->stack_size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    }
    if (image_add_region(im, USER_STACK_TOP - stack, stack, PTE_R | PTE_W,
                         NULL, 0) != 0) {
        return -1;
    }

    im->entry = USER_BASE + h->entry;
    return 0;
}

int image_load_blob(struct image *im, const void *code, size_t size)
{
    if (size == 0 || size > PAGE_SIZE) {
        return -1;
    }
    if (image_add_region(im, USER_BASE, PAGE_SIZE, PTE_R | PTE_X, code, size) != 0 ||
        image_add_region(im, USER_STACK_TOP - PAGE_SIZE, PAGE_SIZE,
                         PTE_R | PTE_W, NULL, 0) != 0) {
        return -1;
    }
    im->entry = USER_BASE;
    return 0;
}

uint64_t image_heap_alloc(struct image *im, uint64_t size)
{
    if (size == 0 || size > IMAGE_HEAP_MAX) {
        return 0;
    }
    size = (size + 15) & ~(uint64_t)15;
    if (size > IMAGE_HEAP_MAX - im->heap_used) {
        return 0;
    }
    if (im->heap_map == 0) {
        if (im->map_count == IMAGE_MAX_MAPS) {
            return 0;
        }
        im->maps[im->map_count].va = IMAGE_HEAP_BASE;
        im->maps[im->map_count].pages = 0;
        im->map_count++;
        im->heap_map = im->map_count; /* 1 + its index */
    }

    struct image_map *m = &im->maps[im->heap_map - 1];
    uint64_t need_pages = (im->heap_used + size + PAGE_SIZE - 1) / PAGE_SIZE;

    while (m->pages < need_pages) { /* each page is counted once it is mapped */
        void *page = pmm_alloc(); /* zeroed */

        if (page == NULL) {
            return 0;
        }
        if (vm_map(im->space, m->va + (uint64_t)m->pages * PAGE_SIZE, (uint64_t)(uintptr_t)page,
                   PAGE_SIZE, PTE_R | PTE_W | PTE_U) != 0) {
            pmm_free(page);
            return 0;
        }
        m->pages++;
    }
    {
        uint64_t va = IMAGE_HEAP_BASE + im->heap_used;

        im->heap_used += size;
        return va;
    }
}

void image_release(struct image *im)
{
    for (uint32_t i = 0; i < im->map_count; i++) {
        struct image_map *m = &im->maps[i];

        if (m->pages != 0) {
            vm_unmap(im->space, m->va, (uint64_t)m->pages * PAGE_SIZE, 1);
            m->pages = 0;
        }
    }
    im->map_count = 0;
    im->heap_map = 0;
    im->heap_used = 0;
}
