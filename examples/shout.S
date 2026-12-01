# A library with one entry point, Shout(char): prints the character in a0 in
# upper case. It uses only a0, t0 and a7, so a caller's other registers are
# untouched.
#
# Build as a library, exporting Shout:
#   rvcfwrap --library -o shout.rvcf shout.elf --export Shout Shout "Shout(char)"

    .section .text
    .globl  Shout
Shout:
    li      t0, 'a'
    blt     a0, t0, 1f
    li      t0, 'z'
    bgt     a0, t0, 1f
    addi    a0, a0, -32             # lower case to upper case
1:  li      a7, 1                   # putchar
    ecall
    ret
