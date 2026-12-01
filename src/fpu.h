#ifndef FPU_H
#define FPU_H

#include <stdint.h>

#include "trap.h"

/* sstatus.FS: the state of the floating-point unit for the code that runs now.
 * Off: any FP instruction traps as illegal. Initial: on, registers zero. Clean: on, the
 * registers equal what was last loaded or saved. Dirty: on, changed since. The hart sets
 * Dirty itself when an FP instruction writes a register. */
#define SSTATUS_FS         (3UL << 13)
#define SSTATUS_FS_OFF     (0UL << 13)
#define SSTATUS_FS_INITIAL (1UL << 13)
#define SSTATUS_FS_CLEAN   (2UL << 13)
#define SSTATUS_FS_DIRTY   (3UL << 13)

/* The floating-point registers and fcsr of a job that is not running. */
struct fp_state {
    uint64_t f[32];
    uint64_t fcsr;
};

/* fpu.S. These turn the unit on in sstatus for their own duration and leave it Off. */
void fpu_save(struct fp_state *s);
void fpu_load(const struct fp_state *s);
void fpu_clear(void);

struct job;

/* Called for a trap from user mode: if it is an illegal-instruction trap for an FP
 * instruction in a job whose FP unit is Off, give the job a zeroed FP unit and return 1
 * (the instruction is then retried). Otherwise return 0. Kernel lock held. */
int fp_enable_on_trap(struct job *j, struct trap_frame *tf);

/* Just before a job is switched to a hart, and just after it is switched away from: load
 * its FP registers into the hart, or save them from it (if it changed them). Both do
 * nothing for a job that never used floating point. The kernel itself never uses the
 * FP unit, so nothing else needs saving, and a job can move between harts. */
void fp_dispatch(struct job *j);
void fp_leave(struct job *j);

/* How often the FP unit was given to a job, loaded and saved since boot (for the boot
 * test's failure report). */
struct fp_stats {
    uint32_t enables, loads, saves;
};
struct fp_stats fp_stats_get(void);

#endif /* FPU_H */
