#ifndef RVSIM_H
#define RVSIM_H

/* A small RV64IM simulator for testing generated code on the host (no QEMU needed).
 *
 * It runs user-mode code: RV64I, the M extension and the double-precision part of D
 * (FLD, FSD, the arithmetic, fused multiply-add, comparison, conversion and move
 * instructions, and the fflags/frm/fcsr registers), in 32-bit instructions only (no
 * compressed code, no single precision, no atomics, no other CSRs). Memory is one block at a
 * given base address. The simulator is strict where real hardware would let a bug go
 * unnoticed: misaligned loads, stores and jumps are faults, so a code generator that
 * emits them is caught. ECALL is handed to a callback (the system call layer of the test). */

#include <stddef.h>
#include <stdint.h>

enum rv_stop {
    RV_RETURNED,   /* pc reached stop_pc (a function returned to the magic address) */
    RV_EXITED,     /* the ecall callback asked to stop */
    RV_FAULT,      /* see fault below */
    RV_LIMIT       /* ran max_steps instructions */
};

enum rv_fault {
    RVF_NONE,
    RVF_FETCH,     /* instruction fetch outside memory */
    RVF_ILLEGAL,   /* an instruction this simulator does not implement */
    RVF_LOAD,      /* load outside memory */
    RVF_STORE,     /* store outside memory */
    RVF_MISALIGNED,/* misaligned load, store or jump target */
    RVF_ECALL,     /* ECALL with no callback */
    RVF_EBREAK
};

struct rvsim;

/* Called for ECALL. Return 0 to continue after it, non-zero to stop with RV_EXITED. */
typedef int (*rv_ecall_fn)(struct rvsim *s, void *user);

struct rvsim {
    uint64_t x[32];          /* x[0] always reads as 0 */
    uint64_t pc;
    uint64_t f[32];          /* floating-point registers, as raw bits */
    uint32_t fcsr;           /* fflags in bits 4..0, frm in bits 7..5 */
    uint8_t *mem;            /* owned by the caller */
    uint64_t base, size;     /* the block covers [base, base + size) */
    uint64_t stop_pc;        /* run returns RV_RETURNED when pc becomes this */
    uint64_t steps;          /* instructions executed so far */
    uint64_t max_steps;      /* 0 = no limit */
    rv_ecall_fn ecall;
    void *ecall_user;
    enum rv_fault fault;
    uint64_t fault_pc;       /* the instruction that faulted */
    uint64_t fault_addr;     /* the address it used, for load/store faults */
};

void rv_init(struct rvsim *s, uint8_t *mem, uint64_t base, uint64_t size);

/* Copy bytes in and out of simulated memory; return 0 or -1 if outside it. */
int rv_write(struct rvsim *s, uint64_t addr, const void *data, size_t n);
int rv_read(const struct rvsim *s, uint64_t addr, void *data, size_t n);

/* Run from s->pc until something in enum rv_stop happens. */
enum rv_stop rv_run(struct rvsim *s);

const char *rv_fault_name(enum rv_fault f);

#endif /* RVSIM_H */
