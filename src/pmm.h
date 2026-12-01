#ifndef PMM_H
#define PMM_H

#include <stdint.h>

#define PAGE_SIZE 4096UL

/* Build the free list from the RAM between the end of the kernel image and
 * the end of RAM, skipping every range the device tree reserves. Needs
 * dt_init() to have run. */
void pmm_init(void);

/* Returns one zeroed page, or NULL if memory is exhausted. */
void *pmm_alloc(void);

/* Returns a page obtained from pmm_alloc. */
void pmm_free(void *page);

uint64_t pmm_free_pages(void);
uint64_t pmm_total_pages(void);

/* The managed range, for diagnostics. */
uint64_t pmm_pool_start(void);
uint64_t pmm_pool_end(void);

#endif /* PMM_H */
