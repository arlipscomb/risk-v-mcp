# A program that calls the library in shout.S through an import slot.
#
# shout_slot is 8 bytes of zeroed data. The binder stores the address of
# Shout there when the program is loaded, and the program calls through it. If
# the library is missing, unstamped, or lacks a Shout with the same signature,
# the program is refused before it runs.
#
# Build:
#   rvcfwrap -o useshout.rvcf useshout.elf \
#            --import LIB/SHOUT Shout "Shout(char)" shout_slot

    .section .text
    .globl  _start
_start:
    lla     s1, shout_slot
    lla     s2, msg
1:  lbu     a0, 0(s2)
    beqz    a0, 2f
    ld      t0, 0(s1)               # the address of Shout, filled in by the binder
    jalr    t0
    addi    s2, s2, 1
    j       1b
2:  li      a0, 0                   # exit(0)
    li      a7, 2
    ecall

msg:
    .asciz  "shouted through a library"

    .section .bss
    .balign 8
shout_slot:
    .skip   8
