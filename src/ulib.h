#ifndef ULIB_H
#define ULIB_H

/* A very small runtime for user programs written in C: the system calls as
 * functions, and a few helpers. There is no C library. See syscall.h for what
 * each call does.
 *
 * Rules for C code that is turned into a code file (tools/build_user.sh):
 *  - no static data that holds an address (a table of strings, a table of
 *    functions): the loader relocates only what rvcfwrap is told about, and
 *    the build script refuses such code;
 *  - no libc; use the u_* and out_* functions here. */

#include <stddef.h>
#include <stdint.h>

#define SYSCALL_USER
#include "syscall.h"

#define U_NAME_MAX 47

/* ---- system calls ---- */

#ifdef HOST_TEST
/* The host test supplies a pretend kernel. */
long host_syscall(long n, long a0, long a1, long a2, long a3, long a4);
long host_wait(long id, long *code);
static inline long u_call(long n, long a0, long a1, long a2, long a3, long a4)
{
    return host_syscall(n, a0, a1, a2, a3, a4);
}
static inline long u_wait(long id, long *code)
{
    return host_wait(id, code);
}
#else
static inline long u_call(long n, long a0, long a1, long a2, long a3, long a4)
{
    register long r0 __asm__("a0") = a0;
    register long r1 __asm__("a1") = a1;
    register long r2 __asm__("a2") = a2;
    register long r3 __asm__("a3") = a3;
    register long r4 __asm__("a4") = a4;
    register long r7 __asm__("a7") = n;

    __asm__ volatile("ecall" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory");
    return r0;
}

/* Returns 0 or E_CHILD; the child's exit code goes in *code. */
static inline long u_wait(long id, long *code)
{
    register long r0 __asm__("a0") = id;
    register long r1 __asm__("a1") = 0;
    register long r7 __asm__("a7") = SYS_WAIT;

    __asm__ volatile("ecall" : "+r"(r0), "+r"(r1) : "r"(r7) : "memory");
    *code = r1;
    return r0;
}
#endif

size_t u_strlen(const char *s);
int u_streq(const char *a, const char *b);

static inline long u_write(long h, const void *buf, size_t n)
{
    return u_call(SYS_WRITE, h, (long)(uintptr_t)buf, (long)n, 0, 0);
}
static inline long u_read(long h, void *buf, size_t n)
{
    return u_call(SYS_READ, h, (long)(uintptr_t)buf, (long)n, 0, 0);
}
static inline long u_open(const char *name, long flags)
{
    return u_call(SYS_OPEN, (long)(uintptr_t)name, (long)u_strlen(name), flags, 0, 0);
}
static inline long u_close(long h)
{
    return u_call(SYS_CLOSE, h, 0, 0, 0, 0);
}
static inline long u_stat(const char *name, struct user_stat *st)
{
    return u_call(SYS_STAT, (long)(uintptr_t)name, (long)u_strlen(name), (long)(uintptr_t)st, 0, 0);
}
static inline long u_list(long index, struct user_stat *st)
{
    return u_call(SYS_LIST, index, (long)(uintptr_t)st, 0, 0, 0);
}
static inline long u_create(const char *name, long kind, long record_size)
{
    return u_call(SYS_CREATE, (long)(uintptr_t)name, (long)u_strlen(name), kind, record_size, 0);
}
static inline long u_remove(const char *name)
{
    return u_call(SYS_REMOVE, (long)(uintptr_t)name, (long)u_strlen(name), 0, 0, 0);
}
static inline long u_getid(void)
{
    return u_call(SYS_GETID, 0, 0, 0, 0, 0);
}
/* Start a program; on failure a reason is written to msg (size msg_size). */
static inline long u_spawn(const char *name, long arg, char *msg, size_t msg_size)
{
    return u_call(SYS_SPAWN, (long)(uintptr_t)name, (long)u_strlen(name), arg,
                  (long)(uintptr_t)msg, (long)msg_size);
}
/* Events (see syscall.h): flags are EVENT_CREATE and EVENT_COUNTING; u_event_wait takes
 * milliseconds (0 to only look, EVENT_FOREVER for no limit). */
static inline long u_event_open(const char *name, long flags)
{
    return u_call(SYS_EVENT_OPEN, (long)(uintptr_t)name, (long)u_strlen(name), flags, 0, 0);
}
static inline long u_event_close(long h)
{
    return u_call(SYS_EVENT_CLOSE, h, 0, 0, 0, 0);
}
static inline long u_event_cause(long h)
{
    return u_call(SYS_EVENT_CAUSE, h, 0, 0, 0, 0);
}
static inline long u_event_wait(long h, long ms)
{
    return u_call(SYS_EVENT_WAIT, h, ms, 0, 0, 0);
}
static inline long u_event_reset(long h)
{
    return u_call(SYS_EVENT_RESET, h, 0, 0, 0, 0);
}
static inline long u_event_probe(long h)
{
    return u_call(SYS_EVENT_PROBE, h, 0, 0, 0, 0);
}
static inline long u_cpuid(void)
{
    return u_call(SYS_CPUID, 0, 0, 0, 0, 0);
}
static inline long u_ticks(void)
{
    return u_call(SYS_TICKS, 0, 0, 0, 0, 0);
}
static inline void u_exit(long code)
{
    u_call(SYS_EXIT, code, 0, 0, 0, 0);
}

/* A short text for an E_* code. */
const char *u_errstr(long e);

/* ---- buffered output to the console ---- */

void out_flush(void);
void out_buf(const char *s, size_t n);
void out_str(const char *s);
void out_ch(char c);
void out_dec(long v);
/* out_dec padded on the left with spaces to at least width characters. */
void out_dec_pad(long v, int width);
/* out_str padded on the right with spaces to at least width characters. */
void out_str_pad(const char *s, int width);

#endif /* ULIB_H */
