#ifndef LOADIMG_H
#define LOADIMG_H

#include <stddef.h>
#include <stdint.h>

#include "codefile.h"
#include "vm.h"

/* Builds a job's user memory: allocates pages, maps them into the job's
 * address space, copies initial contents, applies relocations. It keeps a
 * record of every mapping it makes, so a load that fails halfway, or a job
 * that is finished with, is cleaned up by image_release alone.
 *
 * The code here uses only pmm_alloc/pmm_free and the vm_* functions, so it can
 * be tested natively against stubs (see tools/hosttest_loader.c).
 *
 * Layout in the job's address space:
 *   USER_BASE + segment vaddr     each segment of a code file
 *   USER_STACK_TOP - stack bytes  the stack, growing down from USER_STACK_TOP
 * The image (RVCF_MAX_IMAGE) and the largest stack (RVCF_MAX_STACK) cannot
 * overlap; loadimg.c checks that at compile time. */

/* A job holds its program plus a private copy of each library it uses. */
#define IMAGE_MAX_LIBS 8U
#define IMAGE_MAX_MAPS (RVCF_MAX_SEGMENTS * (1U + IMAGE_MAX_LIBS) + 2U) /* every segment, the stack, the heap */

/* The heap: one region that starts empty at IMAGE_HEAP_BASE (far above every image and
 * library) and grows one page at a time up to IMAGE_HEAP_MAX bytes. */
#define IMAGE_HEAP_BASE (USER_BASE + 0x40000000UL)
#define IMAGE_HEAP_MAX  0x40000000UL

struct image_map {
    uint64_t va;
    uint32_t pages; /* pages mapped so far; only complete pages are counted */
};

struct image {
    pagetable_t space;
    struct image_map maps[IMAGE_MAX_MAPS];
    uint32_t map_count;
    uint64_t entry; /* user address where execution starts */
    uint32_t heap_map;   /* 1 + index in maps of the heap region; 0 while there is none */
    uint64_t heap_used;  /* bytes handed out so far */
};

/* Start an empty image in the given address space. */
void image_init(struct image *im, pagetable_t space);

/* Allocate zeroed pages for [va, va + memsz), map them with perms (any of
 * PTE_R/PTE_W/PTE_X; PTE_R is required, and W with X is refused), and copy
 * initsz bytes of init to the start. The rest of the region stays zero. va
 * must be page aligned. Returns 0, or -1, in which case the region may be
 * partly mapped and image_release must still be called. */
int image_add_region(struct image *im, uint64_t va, uint64_t memsz,
                     uint64_t perms, const void *init, uint64_t initsz);

/* Map every segment of a validated code file (program or library) with the
 * image base at base, and apply its relocations. Used for the program
 * (base USER_BASE) and for each library (see bind.h). Returns 0, or -1 on
 * failure (call image_release). */
int image_map_file(struct image *im, const struct rvcf_file *f, uint64_t base);

/* Load a validated program (see rvcf_open): map every segment, add the stack,
 * apply relocations, set the entry point. The file is not modified. Returns
 * 0, or -1 on failure (call image_release). */
int image_load(struct image *im, const struct rvcf_file *f);

/* Load a small position-independent blob (at most one page) as the code at
 * USER_BASE, with a one-page stack. For the programs embedded in the kernel. */
int image_load_blob(struct image *im, const void *code, size_t size);

/* Hand out `size` bytes (rounded up to a multiple of 16) from the heap, growing it with
 * zeroed pages as needed. The memory is zero, 16-byte aligned, and never reused (there is
 * no way to free it; the pages go back when the image is released). Returns the user
 * address, or 0 if size is 0, is more than the heap can ever hold, or memory has run out
 * (nothing is handed out then). */
uint64_t image_heap_alloc(struct image *im, uint64_t size);

/* Unmap everything the image mapped and return the pages. Safe to call after
 * a failed load, and more than once. The address space itself is not freed. */
void image_release(struct image *im);

#endif /* LOADIMG_H */
