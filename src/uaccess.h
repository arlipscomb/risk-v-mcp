#ifndef UACCESS_H
#define UACCESS_H

#include <stdint.h>

#include "vm.h"

/* Copying between the kernel and a job's memory, for system calls.
 *
 * A program passes addresses in its own address space. The kernel never
 * dereferences one directly: it walks the job's page tables, page by page,
 * and only touches pages that are user pages with the right permission. A
 * pointer into the kernel, into unmapped memory, to a read-only page (for
 * copy_to_user) or that wraps around the address space is refused.
 *
 * Both return 0, or -1 if any byte of the range is not accessible. A failed
 * copy_to_user may already have written the pages before the bad one. A
 * length of 0 always succeeds. */
int copy_from_user(pagetable_t space, void *dst, uint64_t uva, uint64_t n);
int copy_to_user(pagetable_t space, uint64_t uva, const void *src, uint64_t n);

#endif /* UACCESS_H */
