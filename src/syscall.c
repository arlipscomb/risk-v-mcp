#include <stdint.h>

#include "array.h"
#include "console.h"
#include "event.h"
#include "job.h"
#include "load.h"
#include "mem.h"
#include "sysfile.h"
#include "syscall.h"
#include "timer.h"
#include "trap.h"
#include "uaccess.h"
#include "lockcheck.h"

#define REG_A0 10
#define REG_A1 11
#define REG_A2 12
#define REG_A3 13
#define REG_A4 14
#define REG_A7 17

/* Copy a failure message to the caller's buffer, if it gave one. A bad buffer
 * is ignored: the error code already says the call failed. */
static void give_message(struct job *j, uint64_t buf, uint64_t size, const char *msg)
{
    char text[128];
    uint64_t n = 0;

    if (buf == 0 || size == 0) {
        return;
    }
    while (msg[n] != '\0' && n < sizeof text - 1 && n < size - 1) {
        text[n] = msg[n];
        n++;
    }
    text[n] = '\0';
    (void)copy_to_user(j->space, buf, text, n + 1);
}

static int64_t sys_spawn(struct job *j, uint64_t name, uint64_t name_len, uint64_t arg,
                         uint64_t msg, uint64_t msg_size)
{
    char path[FS_NAME_MAX + 1];
    const char *why = NULL;
    int status = LOAD_OK;
    int e = sys_get_name(j, name, name_len, path);

    if (e != 0) {
        return e;
    }
    struct job *child = load_program_ex(path, arg, &why, &status);

    if (child == NULL) {
        give_message(j, msg, msg_size, why);
        return status == LOAD_NOENT ? E_NOENT : status == LOAD_NOMEM ? E_NOMEM : E_NOEXEC;
    }
    child->parent = j->id; /* nothing else runs between the load and here */
    return child->id;
}

void syscall_dispatch(struct trap_frame *tf)
{
    LOCK_CHECK();
    struct job *job = job_current();
    uint64_t number = tf->regs[REG_A7];
    uint64_t a0 = tf->regs[REG_A0];
    uint64_t a1 = tf->regs[REG_A1];
    uint64_t a2 = tf->regs[REG_A2];
    uint64_t a3 = tf->regs[REG_A3];
    uint64_t a4 = tf->regs[REG_A4];
    int64_t result;

    switch (number) {
    case SYS_PUTCHAR: {
        uint8_t c = (uint8_t)a0;

        console_write_job(job, &c, 1);
        result = 0;
        break;
    }
    case SYS_EXIT:
        job_exit((int64_t)a0);
    case SYS_YIELD:
        tf->regs[REG_A0] = 0;
        job_yield();
        return;
    case SYS_WRITE:  result = sys_write(job, a0, a1, a2); break;
    case SYS_READ:   result = sys_read(job, a0, a1, a2); break;
    case SYS_OPEN:   result = sys_open(job, a0, a1, a2); break;
    case SYS_CLOSE:  result = sys_close(job, a0); break;
    case SYS_SEEK:   result = sys_seek(job, a0, a1, a2); break;
    case SYS_STAT:   result = sys_stat(job, a0, a1, a2); break;
    case SYS_LIST:   result = sys_list(job, a0, a1); break;
    case SYS_CREATE: result = sys_create(job, a0, a1, a2, a3); break;
    case SYS_REMOVE: result = sys_remove(job, a0, a1); break;
    case SYS_STAMP:  result = sys_stamp(job, a0, a1); break;
    case SYS_GETID:  result = job != NULL ? (int64_t)job->id : 0; break;
    case SYS_SPAWN:  result = sys_spawn(job, a0, a1, a2, a3, a4); break;
    case SYS_NEW:
        result = job != NULL ? (int64_t)image_heap_alloc(&job->img, a0) : 0;
        break;
    case SYS_EVENT_OPEN: {
        char name[FS_NAME_MAX + 1];
        int e = sys_get_name(job, a0, a1, name);

        result = e != 0 ? e : ev_open(job, name, a2);
        break;
    }
    case SYS_EVENT_CLOSE: result = ev_close(job, a0); break;
    case SYS_EVENT_CAUSE: result = ev_cause(job, a0); break;
    case SYS_EVENT_RESET: result = ev_reset(job, a0); break;
    case SYS_EVENT_PROBE: result = ev_probe(job, a0); break;
    case SYS_EVENT_WAIT:  result = job_event_wait(a0, (int64_t)a1); break;
    case SYS_ARRAY_OPEN: {
        char name[FS_NAME_MAX + 1];
        int e = a1 == 0 ? 0 : sys_get_name(job, a0, a1, name);

        result = e != 0 ? e : array_open(job, a1 == 0 ? NULL : name, a2, a3);
        break;
    }
    case SYS_ARRAY_RESIZE: result = array_resize(job, a0, a1); break;
    case SYS_ARRAY_CLOSE:  result = array_close(job, a0); break;
    case SYS_CPUID:       result = (int64_t)job_cpu_index(); break;
    case SYS_TICKS:       result = (int64_t)timer_ticks(); break;
    case SYS_WAIT: {
        int64_t code = 0;

        if (job_wait((uint32_t)a0, &code) != 0) {
            result = E_CHILD;
        } else {
            result = 0;
            tf->regs[REG_A1] = (uint64_t)code;
        }
        break;
    }
    default:
        result = E_NOSYS;
        break;
    }
    tf->regs[REG_A0] = (uint64_t)result;
}
