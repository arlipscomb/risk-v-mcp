/* Loading programs from the file system. See load.h.
 *
 * This is where the trust rule is enforced: a file is run only if it is a code
 * file carrying the compiler stamp. fs_write clears the stamp on any change, so
 * a stamped file is exactly what a trusted compiler wrote. */

#include <stddef.h>
#include <stdint.h>

#include "codefile.h"
#include "fs.h"
#include "job.h"
#include "load.h"

static uint8_t load_buf[LOAD_MAX_FILE] __attribute__((aligned(16)));

static int str_equal(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* Read a code file into buf and check it. If require_stamp is set the file
 * must carry the compiler stamp. Returns NULL or a message; *flags gets the
 * file system flags when the file was found (flags may be NULL). */
static const char *read_code_file(const char *name, void *buf, uint64_t cap, uint32_t kind,
                                  struct rvcf_file *f, int require_stamp, uint32_t *flags)
{
    int ino = fs_lookup(name);
    if (ino < 0) {
        return ino == FS_ERR_NOENT ? LOAD_MSG_NOENT : fs_strerror(ino);
    }

    struct fs_info info;
    int r = fs_stat(ino, &info);
    if (r != FS_OK) {
        return fs_strerror(r);
    }
    if (flags != NULL) {
        *flags = info.flags;
    }
    if (info.kind != FS_KIND_CODE) {
        return "not a code file";
    }
    if (require_stamp && (info.flags & FS_FLAG_STAMPED) == 0) {
        return LOAD_ERR_NOSTAMP;
    }
    if (info.size > cap) {
        return "file is too large for the loader";
    }

    int64_t got = fs_read(ino, 0, buf, info.size);
    if (got < 0 || (uint64_t)got != info.size) {
        return "could not read the file";
    }

    const char *problem = rvcf_open(buf, info.size, f);
    if (problem != NULL) {
        return problem;
    }
    if (kind != 0 && f->hdr->kind != kind) {
        return kind == RVCF_KIND_PROGRAM ? "a library cannot be run as a program"
                                         : "not a library";
    }
    return NULL;
}

const char *load_code_file(const char *name, void *buf, uint64_t cap,
                           uint32_t kind, struct rvcf_file *f)
{
    return read_code_file(name, buf, cap, kind, f, 1, NULL);
}

const char *load_stampable(const char *name)
{
    struct rvcf_file f;

    return read_code_file(name, load_buf, sizeof load_buf, 0, &f, 0, NULL);
}

struct job *load_program_ex(const char *name, uint64_t arg, const char **why, int *status)
{
    const char *unused;
    int unused_status;
    struct rvcf_file f;
    uint32_t flags = 0;

    if (why == NULL) {
        why = &unused;
    }
    if (status == NULL) {
        status = &unused_status;
    }

    const char *problem = read_code_file(name, load_buf, sizeof load_buf,
                                         RVCF_KIND_PROGRAM, &f, 1, &flags);
    if (problem == NULL) {
        struct job *j = job_create_image(&f, arg, why);

        if (j != NULL) {
            *status = LOAD_OK;
            j->privileged = (flags & FS_FLAG_STAMPED) != 0 && (flags & FS_FLAG_COMPILER) != 0;
            return j;
        }
        problem = *why;
    }
    *why = problem;
    *status = str_equal(problem, LOAD_MSG_NOENT) ? LOAD_NOENT
            : (str_equal(problem, LOAD_MSG_NOMEM) || str_equal(problem, "out of memory"))
                  ? LOAD_NOMEM : LOAD_BAD;
    return NULL;
}

struct job *load_program(const char *name, uint64_t arg, const char **why)
{
    return load_program_ex(name, arg, why, NULL);
}
