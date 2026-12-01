#include "fpdecode.h"

int fp_insn_uses_fpu(uint64_t insn)
{
    if ((insn & 3) != 3) {
        /* 16 bits: C.FLD and C.FLDSP (funct3 001), C.FSD and C.FSDSP (101). Quadrants 0 and
         * 2 only. (Quadrant 1 and the funct3 values 011/111 mean something else on RV64.) */
        uint32_t quadrant = (uint32_t)(insn & 3);
        uint32_t funct3 = (uint32_t)((insn >> 13) & 7);

        return (quadrant == 0 || quadrant == 2) && (funct3 == 1 || funct3 == 5);
    }

    switch (insn & 0x7f) {
    case 0x07: /* LOAD-FP */
    case 0x27: /* STORE-FP */
    case 0x43: /* FMADD */
    case 0x47: /* FMSUB */
    case 0x4b: /* FNMSUB */
    case 0x4f: /* FNMADD */
    case 0x53: /* OP-FP */
        return 1;
    case 0x73: { /* SYSTEM: a CSR instruction (funct3 != 0) on fflags, frm or fcsr */
        uint32_t funct3 = (uint32_t)((insn >> 12) & 7);
        uint32_t csr = (uint32_t)((insn >> 20) & 0xfff);

        return funct3 != 0 && csr >= 1 && csr <= 3;
    }
    default:
        return 0;
    }
}
