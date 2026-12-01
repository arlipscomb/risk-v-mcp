# Test programs for the floating-point part of the RV64 simulator (test_rvsim_fp.c). Assembled
# by a real assembler so the decoder is checked against encodings it did not produce itself.
# test_rvsim_fp_code.h is generated from this file by gen_rvsim_code.sh (see its usage).
#
# Convention, as the Oberon compiler will use: doubles travel as raw bits in a0, a1, a2; the
# result comes back in a0 (a double as raw bits, an integer or flag as itself).

    .text
    .option norelax

# a0 = a0 op a1, rounding mode from frm (the default for the assembler)
.macro F2 name, insn
\name:
    fmv.d.x ft0, a0
    fmv.d.x ft1, a1
    \insn   ft0, ft0, ft1
    fmv.x.d a0, ft0
    ret
.endm
# the same with a fixed rounding mode
.macro F2R name, insn, rm
\name:
    fmv.d.x ft0, a0
    fmv.d.x ft1, a1
    \insn   ft0, ft0, ft1, \rm
    fmv.x.d a0, ft0
    ret
.endm
.macro F3 name, insn
\name:
    fmv.d.x ft0, a0
    fmv.d.x ft1, a1
    fmv.d.x ft2, a2
    \insn   ft0, ft0, ft1, ft2
    fmv.x.d a0, ft0
    ret
.endm
.macro CMP name, insn
\name:
    fmv.d.x ft0, a0
    fmv.d.x ft1, a1
    \insn   a0, ft0, ft1
    ret
.endm

F2  f_add, fadd.d
F2  f_sub, fsub.d
F2  f_mul, fmul.d
F2  f_div, fdiv.d
F2R f_add_rne, fadd.d, rne
F2R f_add_rtz, fadd.d, rtz
F2R f_add_rdn, fadd.d, rdn
F2R f_add_rup, fadd.d, rup
F2R f_div_rtz, fdiv.d, rtz
F2R f_div_rup, fdiv.d, rup
F2  f_min, fmin.d
F2  f_max, fmax.d
F2  f_sgnj, fsgnj.d
F2  f_sgnjn, fsgnjn.d
F2  f_sgnjx, fsgnjx.d
F3  f_madd, fmadd.d
F3  f_msub, fmsub.d
F3  f_nmsub, fnmsub.d
F3  f_nmadd, fnmadd.d
CMP f_feq, feq.d
CMP f_flt, flt.d
CMP f_fle, fle.d

f_sqrt:
    fmv.d.x ft0, a0
    fsqrt.d ft0, ft0
    fmv.x.d a0, ft0
    ret

.macro TOINT name, text
\name:
    fmv.d.x ft0, a0
    \text
    ret
.endm

TOINT f_cvt_l_rne, "fcvt.l.d a0, ft0, rne"
TOINT f_cvt_l_rtz, "fcvt.l.d a0, ft0, rtz"
TOINT f_cvt_l_rdn, "fcvt.l.d a0, ft0, rdn"
TOINT f_cvt_l_rup, "fcvt.l.d a0, ft0, rup"
TOINT f_cvt_l_rmm, "fcvt.l.d a0, ft0, rmm"
TOINT f_cvt_l_dyn, "fcvt.l.d a0, ft0"
TOINT f_cvt_lu_rtz, "fcvt.lu.d a0, ft0, rtz"
TOINT f_cvt_w_rtz, "fcvt.w.d a0, ft0, rtz"
TOINT f_cvt_wu_rtz, "fcvt.wu.d a0, ft0, rtz"
TOINT f_class, "fclass.d a0, ft0"

# integer to double: a0 = bits of (double)a0, rounding mode from frm
.macro FROMINT name, insn
\name:
    \insn   ft0, a0
    fmv.x.d a0, ft0
    ret
.endm
FROMINT f_cvt_d_l, fcvt.d.l
FROMINT f_cvt_d_lu, fcvt.d.lu
FROMINT f_cvt_d_w, fcvt.d.w
FROMINT f_cvt_d_wu, fcvt.d.wu

f_sqrt_rtz:
    fmv.d.x ft0, a0
    fsqrt.d ft0, ft0, rtz
    fmv.x.d a0, ft0
    ret

# fld and fsd with offsets: a0 = source - 16, a1 = destination + 24
f_ldst:
    fld     ft3, 16(a0)
    fsd     ft3, -24(a1)
    ret

# a high register, and every register number: sum of (a0 + i) over i = 0..31 as raw integers
f_move31:
    fmv.d.x f31, a0
    fmv.x.d a0, f31
    ret
f_allregs:
.irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    addi    t0, a0, \n
    fmv.d.x f\n, t0
.endr
    li      t1, 0
.irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    fmv.x.d t0, f\n
    add     t1, t1, t0
.endr
    mv      a0, t1
    ret

# fcsr: a0 = new fcsr; returns fcsr read back
f_csr_write:
    fscsr   zero, a0
    frcsr   a0
    ret
# fcsr = a0, then fflags |= a1; returns fcsr
f_csr_set:
    fscsr   zero, a0
    csrs    fflags, a1
    frcsr   a0
    ret
f_csr_clear:
    fscsr   zero, a0
    csrc    fflags, a1
    frcsr   a0
    ret
# immediates: fcsr = a0, frm = 3 by csrwi, fflags |= 5 by csrsi, then fflags &= ~1 by csrci
f_csr_imm:
    fscsr   zero, a0
    csrwi   frm, 3
    csrsi   fflags, 5
    csrci   fflags, 1
    frcsr   a0
    ret
# the old value comes back in rd: a0 = old frm after setting it to a1; a0 was the old fcsr
f_csr_old:
    fscsr   zero, a0
    fsrm    a0, a1
    ret

# Not implemented here: each must be an illegal instruction.
f_single_add:
    fadd.s  ft0, ft0, ft1
    ret
f_flw:
    flw     ft0, 0(a0)
    ret
f_cvt_s_d:
    fcvt.s.d ft0, ft1
    ret
f_fsw:
    fsw     ft0, 0(a0)
    ret
f_fmadd_s:
    fmadd.s ft0, ft0, ft1, ft2
    ret
# fld at the address in a0 / fsd of ft0 to the address in a0
f_fld0:
    fld     ft0, 0(a0)
    ret
f_fsd0:
    fsd     ft0, 0(a0)
    ret
