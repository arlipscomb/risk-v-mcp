/* Floating-point state of jobs; see fpu.h for the rules. */

#include <stddef.h>

#include "fpdecode.h"
#include "fpu.h"
#include "job.h"
#include "lockcheck.h"
#include "mem.h"

static struct fp_stats stats;

struct fp_stats fp_stats_get(void)
{
    return stats;
}

int fp_enable_on_trap(struct job *j, struct trap_frame *tf)
{
    LOCK_CHECK();
    if (j == NULL || tf->scause != 2 /* illegal instruction */ ||
        (tf->sstatus & SSTATUS_FS) != SSTATUS_FS_OFF || !fp_insn_uses_fpu(tf->stval)) {
        return 0;
    }
    memset(&j->fp, 0, sizeof j->fp);
    fpu_clear(); /* the registers still hold whatever job ran here before */
    j->fp_used = 1;
    stats.enables++;
    tf->sstatus = (tf->sstatus & ~SSTATUS_FS) | SSTATUS_FS_INITIAL;
    return 1;
}

void fp_dispatch(struct job *j)
{
    LOCK_CHECK();
    if (!j->fp_used) {
        return;
    }
    struct trap_frame *tf = job_frame(j);

    fpu_load(&j->fp);
    stats.loads++;
    tf->sstatus = (tf->sstatus & ~SSTATUS_FS) | SSTATUS_FS_CLEAN;
}

void fp_leave(struct job *j)
{
    LOCK_CHECK();
    if (!j->fp_used) {
        return;
    }
    struct trap_frame *tf = job_frame(j);

    if ((tf->sstatus & SSTATUS_FS) == SSTATUS_FS_DIRTY) {
        fpu_save(&j->fp);
        stats.saves++;
        tf->sstatus = (tf->sstatus & ~SSTATUS_FS) | SSTATUS_FS_CLEAN;
    }
}
