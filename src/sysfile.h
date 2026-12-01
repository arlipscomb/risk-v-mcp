#ifndef SYSFILE_H
#define SYSFILE_H

#include <stddef.h>
#include <stdint.h>

#include "fs.h"
#include "syscall.h"

/* The file and console system calls, and the per-job handle table they use.
 * syscall.c dispatches to these; each takes the calling job and the raw
 * argument registers, and returns the result for a0 (negative = E_* error).
 * They are in their own file so they can be tested natively. */

#define MAX_HANDLES SYS_MAX_HANDLES

struct job;

enum handle_type {
    HANDLE_FREE = 0,
    HANDLE_CONSOLE,
    HANDLE_FILE
};

#define HANDLE_READ  0x1
#define HANDLE_WRITE 0x2

struct handle {
    uint8_t type;   /* enum handle_type */
    uint8_t rights; /* HANDLE_READ, HANDLE_WRITE */
    int ino;
    uint64_t pos;
    char name[FS_NAME_MAX + 1]; /* to notice if the file was removed */
};

/* Set up a new job's handles: handle 0 is the console, the rest are free. */
void sysfile_init(struct job *j);

/* Console output goes into the UART's transmit queue (uart.h). The most bytes
 * one piece of a write puts there, and the room that needs: every byte may
 * become two (newline), plus the colour codes. */
#define CONSOLE_PIECE   512
#define CONSOLE_ROOM(n) (2 * (n) + 32)

/* Wait until the queue has room for n bytes: the current job blocks (and is
 * woken by the transmit interrupt), or, with no job, the kernel polls. After
 * it returns, up to n bytes can be queued without waiting. */
void console_reserve(size_t n);

/* Print bytes for a job, in the job's colour. */
void console_write_job(const struct job *j, const uint8_t *buf, size_t n);

int64_t sys_write(struct job *j, uint64_t h, uint64_t buf, uint64_t len);
int64_t sys_read(struct job *j, uint64_t h, uint64_t buf, uint64_t len);
int64_t sys_open(struct job *j, uint64_t name, uint64_t name_len, uint64_t flags);
int64_t sys_close(struct job *j, uint64_t h);
int64_t sys_seek(struct job *j, uint64_t h, uint64_t offset, uint64_t whence);
int64_t sys_stat(struct job *j, uint64_t name, uint64_t name_len, uint64_t out);
int64_t sys_list(struct job *j, uint64_t index, uint64_t out);
int64_t sys_create(struct job *j, uint64_t name, uint64_t name_len, uint64_t kind,
                   uint64_t record_size);
int64_t sys_remove(struct job *j, uint64_t name, uint64_t name_len);
int64_t sys_stamp(struct job *j, uint64_t name, uint64_t name_len);

/* Copy a name argument into out (FS_NAME_MAX + 1 bytes) and terminate it.
 * Returns 0, E_FAULT or E_INVAL. Also used by the task calls. */
int sys_get_name(struct job *j, uint64_t name, uint64_t name_len, char *out);

#endif /* SYSFILE_H */
