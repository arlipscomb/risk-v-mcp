#ifndef FPDECODE_H
#define FPDECODE_H

#include <stdint.h>

/* Does this instruction need the floating-point unit? insn is the value the hart put in
 * stval for an illegal-instruction trap: the 32 bits of a normal instruction, or the low
 * 16 bits of a compressed one. A job whose sstatus.FS is Off traps on every such
 * instruction; the kernel then turns the unit on for it (see fpstate.c). Anything else
 * that traps as illegal is a real error. Returns 1 for: the loads and stores (FLD, FSD and
 * the W forms), the arithmetic and fused multiply-add opcodes, the CSR instructions on
 * fflags, frm and fcsr, and the compressed FP loads and stores. */
int fp_insn_uses_fpu(uint64_t insn);

#endif /* FPDECODE_H */
