#ifndef SYSCALL_H
#define SYSCALL_H

/* The user-to-kernel interface.
 *
 * A program makes a system call with `ecall`: the number goes in a7, up to six
 * arguments in a0 to a5, and the result comes back in a0 (wait also returns a
 * second value in a1). A result that is negative is an error, one of the E_*
 * codes below; zero or positive is success. Every other register is preserved.
 *
 * Addresses are in the caller's own address space and are checked by the
 * kernel before it touches them (see uaccess.h): a bad address gives E_FAULT
 * and never harms the kernel. Names are passed as (address, length), not as
 * C strings, and may be at most 47 bytes (FS_NAME_MAX).
 *
 * Handles. open returns a small number that names an open file in later calls.
 * Handle 0 is always open: it is the console. Writing it prints, in the
 * caller's colour. Reading it returns one line at a time (see conin.h): the
 * kernel echoes what is typed and handles backspace, and the read waits until
 * Enter is pressed. The line comes back with its '\n'. Ctrl-D on an empty line
 * is end of file (0 bytes).
 * Each job has 16 handles. They are closed when the job ends.
 *
 * Files have no owners or permissions yet: any job may open, change or remove
 * any file. Changing a code file removes its compiler stamp (see SYS_STAMP).
 *
 * This header is also included by assembler (user_blobs.S) for the numbers. */

/* ---- system call numbers ---- */

#define SYS_PUTCHAR 1  /* a0 = character. Returns 0. */
#define SYS_EXIT    2  /* a0 = exit code. Does not return. */
#define SYS_YIELD   3  /* Give up the CPU. Returns 0 when next scheduled. */
#define SYS_WRITE   4  /* a0 = handle, a1 = buffer, a2 = length. Writes at the handle's
                          position, at most 4096 bytes per call; returns the number
                          written (may be less than asked: call again). */
#define SYS_READ    5  /* a0 = handle, a1 = buffer, a2 = length. At most 4096 bytes per
                          call; returns the number read, 0 at end of file. */
#define SYS_OPEN    6  /* a0 = name, a1 = name length, a2 = OPEN_* flags. Returns a
                          handle (1 or more). */
#define SYS_CLOSE   7  /* a0 = handle. Returns 0. */
#define SYS_SEEK    8  /* a0 = handle, a1 = offset (signed), a2 = SEEK_* whence.
                          Returns the new position. */
#define SYS_STAT    9  /* a0 = name, a1 = name length, a2 = struct user_stat to fill. */
#define SYS_LIST    10 /* a0 = index (from 0), a1 = struct user_stat to fill. Lists the
                          files in no particular order; E_NOENT past the last. */
#define SYS_CREATE  11 /* a0 = name, a1 = name length, a2 = kind (0 data, 1 text,
                          2 code), a3 = record size (0 for a byte stream). */
#define SYS_REMOVE  12 /* a0 = name, a1 = name length. */
#define SYS_STAMP   13 /* a0 = name, a1 = name length. Marks a valid code file as
                          compiler output. Only a job started from a file with the
                          compiler attribute may do this; others get E_PERM. */
#define SYS_GETID   14 /* Returns the caller's job id (1 or more). */
#define SYS_SPAWN   15 /* a0 = program name, a1 = name length, a2 = argument for the new
                          job's a0, a3 = buffer for a failure message (0 for none),
                          a4 = its size. Starts the program as a new job, which is
                          then a child of the caller. Returns the new job's id. */
#define SYS_WAIT    16 /* a0 = id of a child job. Blocks until it has exited. Returns
                          a0 = 0 and a1 = its exit code, or a0 = E_CHILD. A child
                          can be waited for once. */

#define SYS_NEW     17 /* a0 = size in bytes. Returns the address of that much zeroed memory
                          (16-byte aligned, from the job's heap, never freed before the job
                          ends), or 0 if the size is 0 or too large or memory has run out.
                          Used by NEW in compiled languages; 0 is not an error code. */

/* Events. An event is a kernel object with a name that jobs share by opening
 * the same name (jobs cannot share memory, so the name is how they meet). Each
 * job holds up to SYS_MAX_EVENTS event handles, numbered from 0. An event
 * disappears when the last job holding it closes it or ends.
 *
 * A normal event is either "happened" or not (as in the Burroughs MCP): CAUSE
 * makes it happen and wakes every job waiting for it, it stays happened until
 * RESET, and WAIT on a happened event returns at once. A counting event
 * (EVENT_COUNTING) is a semaphore: CAUSE adds one to its count, and WAIT takes
 * one away, waiting while the count is zero; of several waiters, one gets each
 * CAUSE. */
#define SYS_EVENT_OPEN  18 /* a0 = name, a1 = name length (1 to SYS_EVENT_NAME_MAX),
                              a2 = EVENT_* flags. Returns a handle, or E_NOENT (no such
                              event and no EVENT_CREATE), E_INVAL (a bad name or flags, or
                              the event exists with the other kind), E_NOHANDLE (this job
                              holds SYS_MAX_EVENTS) or E_NOMEM (the system has no room for
                              another event). */
#define SYS_EVENT_CLOSE 19 /* a0 = handle. Returns 0. */
#define SYS_EVENT_CAUSE 20 /* a0 = handle. Returns 0. */
#define SYS_EVENT_WAIT  21 /* a0 = handle, a1 = how long to wait, in milliseconds: 0 to
                              only look, EVENT_FOREVER for no limit. Returns 0 (the event
                              had happened, or a count was taken), or E_TIMEOUT. A job
                              that waits when no job could ever cause the event is
                              stopped by the kernel (exit code E_DEADLOCK). */
#define SYS_EVENT_RESET 22 /* a0 = handle. A normal event becomes "not happened", a
                              counting one goes to 0. Returns 0. */
#define SYS_EVENT_PROBE 23 /* a0 = handle. Returns 1 or 0 for a normal event (has it
                              happened), the count for a counting one. Does not wait. */

#define SYS_CPUID       24 /* No arguments. Returns the number of the processor the job is
                              running on right now (0..n-1; a job can move between
                              processors at every time slice). */
#define SYS_TICKS       25 /* No arguments. Returns the clock: timer ticks since boot,
                              TIMER_HZ (100) of them a second. */

/* ---- flags and constants ---- */

/* Arrays (Burroughs style). An array is a kernel object: it lives in pages the kernel maps
 * for the job, and the job refers to it by a handle (0 to SYS_MAX_ARRAYS - 1). For each handle
 * the kernel keeps a 32-byte descriptor in a page the job can read but not write:
 *
 *   ARRAY_DESC_VA + 32 * h:   +0 base    address of element 0 (0 while the handle is free)
 *                             +8 nbytes  the length in bytes (0 while the handle is free)
 *                             +16 elsize 1 or 8
 *                             +24 flags  ARRAY_READONLY / ARRAY_SHARED
 *
 * Compiled code indexes an array by reading its descriptor and comparing the index with the
 * length, with no system call. The data of handle h always starts at ARRAY_WINDOW_VA +
 * ARRAY_SLOT * h, and that range is the only place pages are ever mapped for arrays, so
 * growing never moves an array. A page of the slot beyond the length is not mapped: touching it
 * ends the job as an index trap (exit code 1, the code Oberon uses for a bad index). */
#define ARRAY_DESC_VA    0x180000000
#define ARRAY_WINDOW_VA  0x200000000
#define ARRAY_SLOT       0x40000000 /* address space reserved per handle: at most 1 GiB */
#define SYS_MAX_ARRAYS   16         /* array handles per job */
#define ARRAY_DESC_SIZE  32

#define ARRAY_CREATE   0x1 /* SYS_ARRAY_OPEN flags: make the array if there is none (a private
                              array is always made) */
#define ARRAY_READONLY 0x2 /* map it read-only (for an array that exists already) */
#define ARRAY_BYTES    0x4 /* elements are 1 byte (CHAR, BYTE, BOOLEAN), not 8 (INTEGER, REAL, SET) */

#define SYS_ARRAY_OPEN   26 /* a0 = name, a1 = name length (0 = a private array), a2 = ARRAY_*
                               flags, a3 = length in elements (the new length when it is made).
                               Returns a handle, or E_INVAL (bad name, flags or length; named
                               arrays are not available yet), E_NOHANDLE (SYS_MAX_ARRAYS in use)
                               or E_NOMEM. */
#define SYS_ARRAY_RESIZE 27 /* a0 = handle, a1 = new length in elements. Growing adds zeroed
                               elements; shrinking returns memory to the system, and growing again
                               gives zeros, not the old contents. Returns 0, E_BADH, E_INVAL (too
                               long: more than ARRAY_SLOT bytes) or E_NOMEM (the array is as it
                               was). */
#define SYS_ARRAY_CLOSE  28 /* a0 = handle. Returns 0 or E_BADH. The memory goes back to the system
                               when the last job holding the array closes it or ends. */

#define OPEN_READ   0x1 /* SYS_OPEN flags: at least one of READ and WRITE */
#define OPEN_WRITE  0x2
#define OPEN_CREATE 0x4 /* create the file (as data) if it does not exist; needs WRITE */

#define EVENT_CREATE   0x1 /* SYS_EVENT_OPEN flags: make the event if there is none */
#define EVENT_COUNTING 0x2 /* ... and, when making it, as a counting event; when it exists
                              already, it must be of that kind */
#define EVENT_FOREVER  (-1) /* SYS_EVENT_WAIT: no time limit */

#define SYS_MAX_EVENTS      8  /* event handles per job */
#define SYS_EVENT_NAME_MAX  31

#define SEEK_SET 0 /* from the start */
#define SEEK_CUR 1 /* from the current position */
#define SEEK_END 2 /* from the end of the file */

#define SYS_MAX_HANDLES 16
#define SYS_IO_MAX      4096 /* most bytes one read or write call moves */

#define SYS_FLAG_STAMPED  0x1 /* in user_stat.flags (code files) */
#define SYS_FLAG_COMPILER 0x2

/* ---- error codes ---- */

#define E_NOSYS    (-1)  /* no such system call */
#define E_FAULT    (-2)  /* a bad address */
#define E_INVAL    (-3)  /* a bad argument (or, for stamp, a file that is not valid code) */
#define E_NOENT    (-4)  /* no such file, or the file under a handle has gone */
#define E_EXIST    (-5)  /* the file already exists */
#define E_NOSPC    (-6)  /* the disk is full */
#define E_IO       (-7)  /* a disk error, or no file system */
#define E_BADH     (-8)  /* not an open handle */
#define E_NOHANDLE (-9)  /* all handles are in use */
#define E_PERM     (-10) /* not allowed: wrong open mode, or not a compiler */
#define E_CHILD    (-11) /* not a child of the caller (or already waited for) */
#define E_NOMEM    (-12) /* out of memory or job slots */
#define E_NOEXEC   (-13) /* the file cannot be run: not a stamped program, or a
                            library it needs cannot be bound */
#define E_TIMEOUT  (-14) /* an event wait ran out of time */
#define E_DEADLOCK (-15) /* not returned by a call: the exit code of a job the kernel stopped
                            because it waited for an event that no job could cause */

#ifndef __ASSEMBLER__

#include <stdint.h>

/* A user program defines SYSCALL_USER before including this header to get the
 * numbers, codes and struct user_stat without the kernel's own declarations. */
#ifndef SYSCALL_USER
#include "trap.h"
#endif

/* Filled in by SYS_STAT and SYS_LIST. */
struct user_stat {
    uint64_t size;        /* bytes */
    uint32_t kind;        /* 0 data, 1 text, 2 code */
    uint32_t flags;       /* SYS_FLAG_* */
    uint32_t record_size; /* 0 = byte stream */
    uint32_t blocks;      /* disk blocks used */
    char name[48];        /* NUL-terminated */
};

_Static_assert(sizeof(struct user_stat) == 72, "user_stat is part of the interface");

#ifndef SYSCALL_USER
/* Called from the trap handler for an ecall from U-mode. */
void syscall_dispatch(struct trap_frame *tf);
#endif

#endif /* __ASSEMBLER__ */

#endif /* SYSCALL_H */
