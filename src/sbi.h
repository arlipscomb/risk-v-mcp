#ifndef SBI_H
#define SBI_H

#include <stdint.h>

/* Calls into the firmware (OpenSBI) from S-mode. */

struct sbiret {
    int64_t error; /* 0 on success, else a negative SBI_ERR_* */
    int64_t value;
};

#define SBI_ERR_FAILED            (-1)
#define SBI_ERR_NOT_SUPPORTED     (-2)
#define SBI_ERR_INVALID_PARAM     (-3)
#define SBI_ERR_DENIED            (-4)
#define SBI_ERR_INVALID_ADDRESS   (-5)
#define SBI_ERR_ALREADY_AVAILABLE (-6)
#define SBI_ERR_ALREADY_STARTED   (-7)
#define SBI_ERR_ALREADY_STOPPED   (-8)

/* Inter-processor interrupt: raise a supervisor software interrupt on the harts
 * whose bit is set in mask, bit k standing for hart base + k. */
struct sbiret sbi_send_ipi(uint64_t mask, uint64_t base);

/* Hart State Management: start a stopped hart. It begins in S-mode at physical
 * address start_addr with a0 = its hart id, a1 = opaque, the MMU off and
 * interrupts off. Returns once the hart has been told to start, not when it runs. */
struct sbiret sbi_hart_start(uint64_t hartid, uint64_t start_addr, uint64_t opaque);

#endif /* SBI_H */
