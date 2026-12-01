#include "sbi.h"

#define SBI_EXT_IPI        0x735049UL
#define SBI_IPI_SEND       0
#define SBI_EXT_HSM        0x48534DUL
#define SBI_HSM_HART_START 0

static struct sbiret sbi_call(uint64_t ext, uint64_t fid, uint64_t arg0, uint64_t arg1,
                              uint64_t arg2)
{
    register uint64_t a0 __asm__("a0") = arg0;
    register uint64_t a1 __asm__("a1") = arg1;
    register uint64_t a2 __asm__("a2") = arg2;
    register uint64_t a6 __asm__("a6") = fid;
    register uint64_t a7 __asm__("a7") = ext;

    __asm__ volatile("ecall" : "+r"(a0), "+r"(a1) : "r"(a2), "r"(a6), "r"(a7) : "memory");

    struct sbiret r = { (int64_t)a0, (int64_t)a1 };

    return r;
}

struct sbiret sbi_hart_start(uint64_t hartid, uint64_t start_addr, uint64_t opaque)
{
    return sbi_call(SBI_EXT_HSM, SBI_HSM_HART_START, hartid, start_addr, opaque);
}

struct sbiret sbi_send_ipi(uint64_t mask, uint64_t base)
{
    return sbi_call(SBI_EXT_IPI, SBI_IPI_SEND, mask, base, 0);
}
