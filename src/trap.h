#ifndef TRAP_H
#define TRAP_H

#include <stdint.h>

/* Layout is shared with trapvec.S; trap.c has static asserts on the offsets.
 * regs[n] holds register xn, so regs[0] is unused. */
struct trap_frame {
    uint64_t regs[32];
    uint64_t sepc;
    uint64_t scause;
    uint64_t stval;
    uint64_t sstatus;
};

void trap_init(void);

#endif /* TRAP_H */
