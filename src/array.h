#ifndef ARRAY_H
#define ARRAY_H

#include <stdint.h>

#include "job.h"

/* Descriptor arrays: kernel-owned, bounds-checked arrays a job reaches by handle (see the
 * Arrays comment in syscall.h for the layout and for what the job sees). This file keeps the
 * array table, maps and unmaps the pages, and keeps each job's descriptor page up to date.
 * It uses only pmm_alloc/pmm_free and vm_map/vm_unmap, so it is tested natively against stubs
 * (tools/hosttest_array.c).
 *
 * Each takes the calling job and the raw arguments and returns the result for a0 (negative =
 * E_* error). Call with the kernel lock held. */

#define MAX_ARRAYS 32 /* arrays in the system */

/* name is NULL for a private array. */
int64_t array_open(struct job *j, const char *name, uint64_t flags, uint64_t n);
int64_t array_resize(struct job *j, uint64_t h, uint64_t n);
int64_t array_close(struct job *j, uint64_t h);

/* The job is ending: close all its arrays and free its descriptor page. */
void array_release_all(struct job *j);

/* Is va inside the window where array data is mapped (not the descriptor page)? A fault there
 * is an index trap. */
int array_is_window(uint64_t va);

/* Arrays in existence (for tests and leak checks). */
unsigned array_in_use(void);

#endif /* ARRAY_H */
