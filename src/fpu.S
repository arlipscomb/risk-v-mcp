# Saving, loading and clearing the floating-point registers. The kernel is built without
# the F and D extensions (and never runs FP code), so this file switches them on for the
# assembler, and each routine turns sstatus.FS on while it runs and back Off at the end.

    .option push
    .option arch, +d

    .section .text

#define FS_ON  (1 << 13)
#define FS_ALL (3 << 13)

# void fpu_save(struct fp_state *a0)
    .globl fpu_save
fpu_save:
    li      t0, FS_ON
    csrs    sstatus, t0
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    fsd     f\n, \n*8(a0)
    .endr
    frcsr   t1
    sd      t1, 32*8(a0)
    li      t0, FS_ALL
    csrc    sstatus, t0
    ret

# void fpu_load(const struct fp_state *a0)
    .globl fpu_load
fpu_load:
    li      t0, FS_ON
    csrs    sstatus, t0
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    fld     f\n, \n*8(a0)
    .endr
    ld      t1, 32*8(a0)
    fscsr   t1
    li      t0, FS_ALL
    csrc    sstatus, t0
    ret

# void fpu_clear(void): every register and fcsr to zero
    .globl fpu_clear
fpu_clear:
    li      t0, FS_ON
    csrs    sstatus, t0
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    fmv.d.x f\n, zero
    .endr
    fscsr   zero
    li      t0, FS_ALL
    csrc    sstatus, t0
    ret

    .option pop
