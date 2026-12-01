/* Host test of fp_insn_uses_fpu: the instruction words are the ones an assembler gives. */
#include <stdint.h>
#include <stdio.h>

#include "fpdecode.h"

static int failures, checks;

#define CHECK(insn, want, what)                                                        \
    do {                                                                               \
        checks++;                                                                      \
        if (fp_insn_uses_fpu(insn) != (want)) {                                        \
            printf("FAIL: %s (0x%llx) expected %d\n", what, (unsigned long long)(insn), want); \
            failures++;                                                                \
        }                                                                              \
    } while (0)

int main(void)
{
    /* The words are what llvm-mc gives for the instruction in each message. */
    /* FP: */
    CHECK(0x00053007u, 1, "fld ft0, 0(a0)");
    CHECK(0x00a53027u, 1, "fsd fa0, 0(a0)");
    CHECK(0x00052007u, 1, "flw ft0, 0(a0)");
    CHECK(0x02b57553u, 1, "fadd.d fa0, fa0, fa1");
    CHECK(0xe2050553u, 1, "fmv.x.d a0, fa0");
    CHECK(0xf2058053u, 1, "fmv.d.x ft0, a1");
    CHECK(0x5a007053u, 1, "fsqrt.d ft0, ft0");
    CHECK(0x62b57543u, 1, "fmadd.d");
    CHECK(0x62b57547u, 1, "fmsub.d");
    CHECK(0x62b5754bu, 1, "fnmsub.d");
    CHECK(0x62b5754fu, 1, "fnmadd.d");
    CHECK(0x00302573u, 1, "frcsr a0");
    CHECK(0x00201573u, 1, "fsrm a0, zero");
    CHECK(0x00102573u, 1, "frflags a0");
    CHECK(0x2108u, 1, "c.fld fa0, 0(a0)");
    CHECK(0xa108u, 1, "c.fsd fa0, 0(a0)");
    CHECK(0x2522u, 1, "c.fldsp fa0, 8(sp)");
    CHECK(0xa42au, 1, "c.fsdsp fa0, 8(sp)");
    /* Not FP: */
    CHECK(0x00000000u, 0, "all zero");
    CHECK(0xffffffffu, 0, "all ones (opcode 0x7f)");
    CHECK(0x00053503u, 0, "ld a0, 0(a0)");
    CHECK(0x00a53023u, 0, "sd a0, 0(a0)");
    CHECK(0x00b50533u, 0, "add a0, a0, a1");
    CHECK(0x00000073u, 0, "ecall");
    CHECK(0xc0002573u, 0, "rdcycle a0");
    CHECK(0x10002573u, 0, "csrr a0, sstatus");
    CHECK(0x00402573u, 0, "csrr a0, csr 4 (not fcsr)");
    CHECK(0x0000006fu, 0, "jal zero, 0");
    CHECK(0x6108u, 0, "c.ld a0, 0(a0)");
    CHECK(0xe108u, 0, "c.sd a0, 0(a0)");
    CHECK(0x6522u, 0, "c.ldsp a0, 8(sp)");
    CHECK(0x2505u, 0, "c.addiw a0, 1");
    CHECK(0x0001u, 0, "c.nop");
    CHECK(0x4501u, 0, "c.li a0, 0");

    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
