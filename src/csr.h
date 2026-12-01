#ifndef CSR_H
#define CSR_H

#include <stdint.h>

/* Read or write a CSR by name, e.g. csr_read(scause), csr_write(stvec, x). */
#define csr_read(name)                                          \
    ({                                                          \
        uint64_t csr_value_;                                    \
        __asm__ volatile("csrr %0, " #name : "=r"(csr_value_)); \
        csr_value_;                                             \
    })

#define csr_write(name, value) \
    __asm__ volatile("csrw " #name ", %0" ::"r"((uint64_t)(value)))

/* Set the bits in mask in a CSR. */
#define csr_set(name, mask) \
    __asm__ volatile("csrs " #name ", %0" ::"r"((uint64_t)(mask)))

/* Clear the bits in mask in a CSR. */
#define csr_clear(name, mask) \
    __asm__ volatile("csrc " #name ", %0" ::"r"((uint64_t)(mask)))

/* sstatus.SUM: lets S-mode load/store pages that have the U bit set. */
#define SSTATUS_SUM (1UL << 18)

/* sstatus.SPP: privilege before the trap (1 = S-mode, 0 = U-mode).
 * sstatus.SPIE: interrupt-enable state that sret restores into SIE. */
#define SSTATUS_SPP  (1UL << 8)
#define SSTATUS_SPIE (1UL << 5)

/* sstatus.SIE: global enable for supervisor-mode interrupts. */
#define SSTATUS_SIE (1UL << 1)

#endif /* CSR_H */
