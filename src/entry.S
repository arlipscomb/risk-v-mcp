# Boot entry for RV64 on QEMU virt, entered from OpenSBI in S-mode.
#
# On entry (SBI convention):
#   a0 = hart ID
#   a1 = physical address of the device tree blob
#   MMU off, interrupts off
#
# a0 and a1 are left untouched so they arrive in kmain(hartid, dtb).

    .section .text.entry
    .globl _start
_start:
    la      sp, __stack_top
    la      tp, cpu_table           # the boot hart is entry 0 (see cpu.h)

    # Clear BSS, 8 bytes at a time (the linker script aligns it to 16).
    la      t0, __bss_start
    la      t1, __bss_end
1:  bgeu    t0, t1, 2f
    sd      zero, 0(t0)
    addi    t0, t0, 8
    j       1b

2:  call    kmain

    # kmain should never return; park the hart if it does.
3:  wfi
    j       3b

# Where a secondary hart starts (SBI hart_start, see smp.c). It arrives in
# S-mode with the MMU and interrupts off: a0 = its hart id, a1 = its struct
# cpu (offset 16 holds the top of its kernel stack). BSS is not cleared here:
# the boot hart did that long ago.
    .balign 4
    .globl secondary_entry
secondary_entry:
    fence                           # see what the boot hart wrote before starting us
    mv      tp, a1
    ld      sp, 16(a1)
    mv      a0, a1
    call    secondary_main
4:  wfi
    j       4b
