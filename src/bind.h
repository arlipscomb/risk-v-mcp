#ifndef BIND_H
#define BIND_H

#include <stdint.h>

#include "codefile.h"
#include "loadimg.h"
#include "memlayout.h"

/* The binder: resolves a program's imports.
 *
 * Every import names a library and an entry point, and carries the hash of
 * the signature the caller was compiled against. The binder finds the library
 * file, maps a private copy of it into the job's address space, and stores the
 * address of the entry point in the import's slot, but only if the library
 * exports that entry with the same signature hash. A call that would pass the
 * wrong kind of arguments is therefore refused before the program runs.
 *
 * Libraries are private to a job: each job that imports a library gets its own
 * copy, with its own data, in its own address space. Nothing is shared between
 * jobs, so the MMU isolation is complete. (Shared library state is a separate,
 * later design question.) A library may import other libraries; each library
 * is mapped once per job however many modules import it, and import cycles
 * are fine.
 *
 * Address space: the program is at USER_BASE; library number i is at
 * BIND_LIB_BASE + i * BIND_LIB_SPAN, numbered in the order they are found. The
 * program's stack lies below USER_STACK_TOP, below the first library.
 *
 * Libraries must pass the same trust rule as programs: a code file that
 * carries the compiler stamp. */

#define BIND_LIB_BASE (USER_BASE + 0x200000UL)
#define BIND_LIB_SPAN ((uint64_t)RVCF_MAX_IMAGE)

/* Resolve the imports of prog, which image_load has already mapped into im.
 * Maps every library needed and fills in every slot. Returns 0, or -1 with a
 * message in *why (valid until the next call); the caller must then call
 * image_release. A program with no imports needs no libraries and always
 * succeeds. */
int bind_image(struct image *im, const struct rvcf_file *prog, const char **why);

#endif /* BIND_H */
