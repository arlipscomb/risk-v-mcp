/* File and console system calls. See sysfile.h and syscall.h. */

#include <stddef.h>
#include <stdint.h>

#include "conin.h"
#include "console.h"
#include "fs.h"
#include "job.h"
#include "kprintf.h"
#include "load.h"
#include "mem.h"
#include "sysfile.h"
#include "syscall.h"
#include "uart.h"
#include "uaccess.h"
#include "vm.h"
#include "lockcheck.h"

_Static_assert(SYS_FLAG_STAMPED == FS_FLAG_STAMPED, "user and file system flags must agree");
_Static_assert(SYS_FLAG_COMPILER == FS_FLAG_COMPILER, "user and file system flags must agree");
_Static_assert(SYS_IO_MAX <= 4096, "the bounce buffer is one page");

/* Each job's output gets its own colour, so output from jobs that run side by
 * side can be told apart. */
static const char *const job_colors[] = {
    ANSI_GREEN, ANSI_YELLOW, ANSI_BLUE, ANSI_MAGENTA, ANSI_CYAN, ANSI_RED
};
#define JOB_COLOR_COUNT (sizeof job_colors / sizeof job_colors[0])

/* Data moves between the file system and a job through this page, in chunks
 * of at most SYS_IO_MAX. The kernel runs one system call at a time. */
static uint8_t io_buf[SYS_IO_MAX];

void sysfile_init(struct job *j)
{
    memset(j->handles, 0, sizeof j->handles);
    j->handles[0].type = HANDLE_CONSOLE;
    j->handles[0].rights = HANDLE_READ | HANDLE_WRITE;
}

static size_t cstr_len(const char *s)
{
    size_t n = 0;

    while (s[n] != '\0') {
        n++;
    }
    return n;
}

void console_reserve(size_t n)
{
    while (uart_tx_space() < n) {
        if (job_current() != NULL) {
            job_block_console(); /* the transmit interrupt wakes us when there is room */
        } else {
            uart_flush(); /* no job to block: wait for the UART instead */
        }
    }
}

void console_write_job(const struct job *j, const uint8_t *buf, size_t n)
{
    LOCK_CHECK();
    uint32_t id = j != NULL ? j->id : 0;
    const char *color = job_colors[id % JOB_COLOR_COUNT];

    console_reserve(CONSOLE_ROOM(n)); /* normally already so: sys_write reserved it first */
    kputs_queued(color, cstr_len(color));
    kputs_queued((const char *)buf, n);
    kputs_queued(ANSI_RESET, cstr_len(ANSI_RESET));
}

static int64_t fs_error(int64_t e)
{
    switch (e) {
    case FS_ERR_NOENT: return E_NOENT;
    case FS_ERR_EXIST: return E_EXIST;
    case FS_ERR_NOSPC: return E_NOSPC;
    case FS_ERR_INVAL: return E_INVAL;
    default:           return E_IO; /* FS_ERR_IO, FS_ERR_NOFS */
    }
}

static int str_equal(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

int sys_get_name(struct job *j, uint64_t name, uint64_t name_len, char *out)
{
    if (name_len == 0 || name_len > FS_NAME_MAX) {
        return E_INVAL;
    }
    if (copy_from_user(j->space, out, name, name_len) != 0) {
        return E_FAULT;
    }
    out[name_len] = '\0';
    return 0;
}

/* The handle for h, or NULL if h is not an open handle. */
static struct handle *get_handle(struct job *j, uint64_t h)
{
    if (h >= MAX_HANDLES || j->handles[h].type == HANDLE_FREE) {
        return NULL;
    }
    return &j->handles[h];
}

/* A file handle must still refer to the file it was opened on: the file may
 * have been removed since, and its inode given to a new file. */
static int64_t check_file(const struct handle *hp)
{
    struct fs_info info;

    if (fs_stat(hp->ino, &info) != FS_OK || !str_equal(info.name, hp->name)) {
        return E_NOENT;
    }
    return 0;
}

int64_t sys_write(struct job *j, uint64_t h, uint64_t buf, uint64_t len)
{
    LOCK_CHECK();
    struct handle *hp = get_handle(j, h);
    uint64_t n = len < SYS_IO_MAX ? len : SYS_IO_MAX;

    if (hp == NULL) {
        return E_BADH;
    }
    if ((hp->rights & HANDLE_WRITE) == 0) {
        return E_PERM;
    }
    if (n == 0) {
        return 0;
    }
    if (hp->type == HANDLE_CONSOLE) {
        /* In pieces, each waiting for room in the output queue before its
         * bytes are taken from the job: a job that waits does not hold io_buf. */
        for (uint64_t done = 0; done < n;) {
            uint64_t piece = n - done < CONSOLE_PIECE ? n - done : CONSOLE_PIECE;

            console_reserve(CONSOLE_ROOM(piece));
            if (copy_from_user(j->space, io_buf, buf + done, piece) != 0) {
                return done > 0 ? (int64_t)done : E_FAULT;
            }
            console_write_job(j, io_buf, (size_t)piece);
            done += piece;
        }
        return (int64_t)n;
    }
    if (copy_from_user(j->space, io_buf, buf, n) != 0) {
        return E_FAULT;
    }

    int64_t r = check_file(hp);
    if (r != 0) {
        return r;
    }
    int64_t w = fs_write(hp->ino, hp->pos, io_buf, n);
    if (w < 0) {
        return fs_error(w);
    }
    hp->pos += (uint64_t)w;
    return w;
}

int64_t sys_read(struct job *j, uint64_t h, uint64_t buf, uint64_t len)
{
    LOCK_CHECK();
    struct handle *hp = get_handle(j, h);
    uint64_t n = len < SYS_IO_MAX ? len : SYS_IO_MAX;

    if (hp == NULL) {
        return E_BADH;
    }
    if ((hp->rights & HANDLE_READ) == 0) {
        return E_PERM;
    }
    if (n == 0) {
        return 0;
    }
    if (hp->type == HANDLE_CONSOLE) {
        /* Refuse a bad buffer before taking any typed input. (A buffer that
         * goes bad after its first page still loses that line.) */
        if (vm_user_pa(j->space, buf, PTE_W) == 0) {
            return E_FAULT;
        }
        int64_t line = conin_read(j, io_buf, n);

        if (line > 0 && copy_to_user(j->space, buf, io_buf, (uint64_t)line) != 0) {
            return E_FAULT;
        }
        return line;
    }

    int64_t r = check_file(hp);
    if (r != 0) {
        return r;
    }
    int64_t got = fs_read(hp->ino, hp->pos, io_buf, n);
    if (got < 0) {
        return fs_error(got);
    }
    if (got > 0 && copy_to_user(j->space, buf, io_buf, (uint64_t)got) != 0) {
        return E_FAULT; /* the position does not move */
    }
    hp->pos += (uint64_t)got;
    return got;
}

int64_t sys_open(struct job *j, uint64_t name, uint64_t name_len, uint64_t flags)
{
    LOCK_CHECK();
    char path[FS_NAME_MAX + 1];
    int e = sys_get_name(j, name, name_len, path);
    uint32_t slot = 0;

    if (e != 0) {
        return e;
    }
    if ((flags & ~(uint64_t)(OPEN_READ | OPEN_WRITE | OPEN_CREATE)) != 0 ||
        (flags & (OPEN_READ | OPEN_WRITE)) == 0 ||
        ((flags & OPEN_CREATE) != 0 && (flags & OPEN_WRITE) == 0)) {
        return E_INVAL;
    }

    /* Find the handle first, so a full table does not leave a created file. */
    for (uint32_t i = 1; i < MAX_HANDLES; i++) {
        if (j->handles[i].type == HANDLE_FREE) {
            slot = i;
            break;
        }
    }
    if (slot == 0) {
        return E_NOHANDLE;
    }

    int ino = fs_lookup(path);
    if (ino == FS_ERR_NOENT && (flags & OPEN_CREATE) != 0) {
        ino = fs_create(path, FS_KIND_DATA, 0);
    }
    if (ino < 0) {
        return fs_error(ino);
    }

    struct handle *hp = &j->handles[slot];
    memset(hp, 0, sizeof *hp);
    hp->type = HANDLE_FILE;
    hp->rights = (uint8_t)(((flags & OPEN_READ) ? HANDLE_READ : 0) |
                           ((flags & OPEN_WRITE) ? HANDLE_WRITE : 0));
    hp->ino = ino;
    for (uint32_t i = 0; i <= FS_NAME_MAX; i++) {
        hp->name[i] = path[i];
    }
    return slot;
}

int64_t sys_close(struct job *j, uint64_t h)
{
    LOCK_CHECK();
    struct handle *hp = get_handle(j, h);

    if (hp == NULL || hp->type == HANDLE_CONSOLE) {
        return E_BADH; /* the console handle stays open */
    }
    memset(hp, 0, sizeof *hp);
    return 0;
}

int64_t sys_seek(struct job *j, uint64_t h, uint64_t offset, uint64_t whence)
{
    LOCK_CHECK();
    struct handle *hp = get_handle(j, h);
    int64_t off = (int64_t)offset;
    int64_t base;

    if (hp == NULL) {
        return E_BADH;
    }
    if (hp->type != HANDLE_FILE) {
        return E_INVAL;
    }
    if (whence == SEEK_SET) {
        base = 0;
    } else if (whence == SEEK_CUR) {
        base = (int64_t)hp->pos;
    } else if (whence == SEEK_END) {
        struct fs_info info;

        if (check_file(hp) != 0 || fs_stat(hp->ino, &info) != FS_OK) {
            return E_NOENT;
        }
        base = (int64_t)info.size;
    } else {
        return E_INVAL;
    }

    /* The new position must be between 0 and the largest file. Checking the
     * offset against that range first keeps the sum from overflowing. */
    if (off < -(int64_t)FS_MAX_FILE_SIZE || off > (int64_t)FS_MAX_FILE_SIZE) {
        return E_INVAL;
    }
    int64_t pos = base + off;
    if (pos < 0 || pos > (int64_t)FS_MAX_FILE_SIZE) {
        return E_INVAL;
    }
    hp->pos = (uint64_t)pos;
    return pos;
}

static void fill_stat(struct user_stat *out, const struct fs_info *info)
{
    memset(out, 0, sizeof *out);
    out->size = info->size;
    out->kind = info->kind;
    out->flags = info->flags;
    out->record_size = info->record_size;
    out->blocks = info->blocks;
    for (uint32_t i = 0; i < sizeof out->name - 1 && info->name[i] != '\0'; i++) {
        out->name[i] = info->name[i];
    }
}

int64_t sys_stat(struct job *j, uint64_t name, uint64_t name_len, uint64_t out)
{
    LOCK_CHECK();
    char path[FS_NAME_MAX + 1];
    struct fs_info info;
    struct user_stat st;
    int e = sys_get_name(j, name, name_len, path);

    if (e != 0) {
        return e;
    }
    int ino = fs_lookup(path);
    if (ino < 0) {
        return fs_error(ino);
    }
    int r = fs_stat(ino, &info);
    if (r != FS_OK) {
        return fs_error(r);
    }
    fill_stat(&st, &info);
    return copy_to_user(j->space, out, &st, sizeof st) == 0 ? 0 : E_FAULT;
}

struct list_state {
    uint64_t want;
    uint64_t seen;
    int found;
    struct fs_info info;
};

static void list_nth(void *ctx, int ino, const struct fs_info *info)
{
    struct list_state *s = ctx;

    (void)ino;
    if (!s->found && s->seen++ == s->want) {
        s->info = *info;
        s->found = 1;
    }
}

int64_t sys_list(struct job *j, uint64_t index, uint64_t out)
{
    LOCK_CHECK();
    struct list_state s = { .want = index };
    struct user_stat st;
    int r = fs_list(list_nth, &s);

    if (r != FS_OK) {
        return fs_error(r);
    }
    if (!s.found) {
        return E_NOENT;
    }
    fill_stat(&st, &s.info);
    return copy_to_user(j->space, out, &st, sizeof st) == 0 ? 0 : E_FAULT;
}

int64_t sys_create(struct job *j, uint64_t name, uint64_t name_len, uint64_t kind,
                   uint64_t record_size)
{
    char path[FS_NAME_MAX + 1];
    int e = sys_get_name(j, name, name_len, path);

    if (e != 0) {
        return e;
    }
    if (kind > FS_KIND_CODE || record_size > 0xffffffffULL) {
        return E_INVAL;
    }
    int ino = fs_create(path, (uint32_t)kind, (uint32_t)record_size);

    return ino < 0 ? fs_error(ino) : 0;
}

int64_t sys_remove(struct job *j, uint64_t name, uint64_t name_len)
{
    LOCK_CHECK();
    char path[FS_NAME_MAX + 1];
    int e = sys_get_name(j, name, name_len, path);

    if (e != 0) {
        return e;
    }
    int r = fs_remove(path);

    return r == FS_OK ? 0 : fs_error(r);
}

int64_t sys_stamp(struct job *j, uint64_t name, uint64_t name_len)
{
    LOCK_CHECK();
    char path[FS_NAME_MAX + 1];
    int e = sys_get_name(j, name, name_len, path);

    if (!j->privileged) {
        return E_PERM; /* before anything is learned about the file */
    }
    if (e != 0) {
        return e;
    }
    /* Only a file that is valid code is stamped, as the host tool does. */
    const char *problem = load_stampable(path);

    if (problem != NULL) {
        return str_equal(problem, LOAD_MSG_NOENT) ? E_NOENT : E_INVAL;
    }
    int ino = fs_lookup(path);
    if (ino < 0) {
        return fs_error(ino);
    }
    int r = fs_stamp(ino);

    return r == FS_OK ? 0 : fs_error(r);
}
