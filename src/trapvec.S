# Supervisor trap entry and exit, for traps from both S-mode and U-mode.
#
# sscratch convention:
#   0                   the hart is running kernel code
#   kernel stack top    the hart is running user code; the first trap uses
#                       this stack, then sscratch is cleared
#
# Entry swaps sp and sscratch. If sp is then 0, the trap came from kernel
# code: swap back and carry on with the stack we were on. Otherwise sp is
# the job's kernel stack and sscratch holds the user's sp.
#
# Every register plus sepc, scause, stval and sstatus is saved in a
# struct trap_frame (see trap.h): regs[0..31] at offsets 0..248, then
# sepc 256, scause 264, stval 272, sstatus 280. Total 288 bytes.
#
# Exit (trap_return) restores everything from the frame at sp. When the
# frame is for U-mode it also re-arms sscratch with the stack top, which is
# sp + 288 because the frame sits at the top of the kernel stack. enter_user
# reuses that path to start a job by pointing sp at a hand-built frame.

    .section .text
    .balign 4
    .globl trap_entry
trap_entry:
    csrrw   sp, sscratch, sp
    bnez    sp, 1f
    csrrw   sp, sscratch, sp        # from the kernel: undo the swap
1:
    addi    sp, sp, -288

    # Save every register except sp (x2), which is handled below.
    .irp n, 1,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    sd      x\n, \n*8(sp)
    .endr

    # Work out the pre-trap sp from sstatus.SPP, not from sscratch's value
    # (a user sp of 0 must not be mistaken for a kernel trap).
    csrr    t1, sstatus
    andi    t1, t1, 0x100
    bnez    t1, 2f
    csrr    t0, sscratch            # from U-mode: the user's sp
    ld      tp, 288(sp)             # user code may have changed tp: reload this hart's
    j       3f                      # struct cpu from the top of the kernel stack
2:  addi    t0, sp, 288             # from S-mode: sp before the frame
3:  sd      t0, 2*8(sp)
    csrw    sscratch, zero          # now running kernel code

    csrr    t0, sepc
    sd      t0, 32*8(sp)
    csrr    t0, scause
    sd      t0, 33*8(sp)
    csrr    t0, stval
    sd      t0, 34*8(sp)
    csrr    t0, sstatus
    sd      t0, 35*8(sp)

    mv      a0, sp
    call    trap_handler

    .globl trap_return
trap_return:
    # The handler may have changed sepc (skipping an ebreak or ecall).
    ld      t0, 32*8(sp)
    csrw    sepc, t0
    ld      t0, 35*8(sp)
    csrw    sstatus, t0

    # Returning to U-mode: arm sscratch for the next trap from user code.
    andi    t1, t0, 0x100
    bnez    t1, 1f
    addi    t1, sp, 288
    csrw    sscratch, t1
1:
    .irp n, 1,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    ld      x\n, \n*8(sp)
    .endr

    ld      sp, 2*8(sp)
    sret

# void enter_user(struct trap_frame *tf): start running the context in tf.
# Never returns.
    .globl enter_user
enter_user:
    mv      sp, a0
    j       trap_return
