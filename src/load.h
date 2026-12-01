#ifndef LOAD_H
#define LOAD_H

#include <stdint.h>

#include "codefile.h"

struct job;

/* Largest code file the loader accepts. The file is read into one static
 * buffer, then copied into the job's pages. */
#define LOAD_MAX_FILE (128U * 1024U)

/* Largest library the binder accepts (see bind.c). */
#define LOAD_MAX_LIB (64U * 1024U)

/* Messages that other code may want to recognise. */
#define LOAD_MSG_NOENT "no such file"
#define LOAD_MSG_NOMEM "out of memory or no free job slot"
#define LOAD_ERR_NOSTAMP "no compiler stamp; refusing to run it"

/* Read a code file into buf (cap bytes, 16-byte aligned) and check it: it must
 * be a code file that carries the compiler stamp, fit in cap, pass rvcf_open,
 * and be of the given kind (RVCF_KIND_PROGRAM or RVCF_KIND_LIBRARY). Fills in
 * *f, which points into buf. Returns NULL, or a message saying what is wrong.
 * This is the one place the trust rule is enforced, for programs and
 * libraries alike. */
const char *load_code_file(const char *name, void *buf, uint64_t cap,
                           uint32_t kind, struct rvcf_file *f);

/* How a load attempt ended, for callers that need more than a message. */
enum load_status {
    LOAD_OK = 0,
    LOAD_NOENT, /* no file with that name */
    LOAD_NOMEM, /* out of memory or job slots */
    LOAD_BAD    /* the file cannot be run: wrong kind, unstamped, invalid, or an import cannot be bound */
};

/* Load a program from the file system and make it a runnable job, passing arg
 * to it in a0. The file must pass load_code_file as a program, and every
 * library it imports (see bind.h) must be available and match.
 *
 * Returns the job, or NULL with a message in *why (if why is not NULL). */
struct job *load_program(const char *name, uint64_t arg, const char **why);

/* As load_program, and also reports how the attempt ended in *status (if not
 * NULL). A job started from a stamped file that has the compiler attribute is
 * marked privileged (see SYS_STAMP). */
struct job *load_program_ex(const char *name, uint64_t arg, const char **why, int *status);

/* Checks that name is a code file that passes rvcf_open, whether or not it is
 * stamped. Returns NULL if it may be stamped, or a message. Used by the stamp
 * system call, so that only valid code is ever stamped. */
const char *load_stampable(const char *name);

/* Boot-time test of the loader, in code_test.c. Needs a mounted file system. */
void code_selftest(void);

#endif /* LOAD_H */
