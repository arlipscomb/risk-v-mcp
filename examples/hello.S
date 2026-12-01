# A complete user program: prints a message with SYS_PUTCHAR, then exits 0.
#
# It also shows relocation. msg_ptr, in the data segment, holds the *absolute*
# address of msg. The linker puts the image at address 0, so it stores msg's
# offset from the image base; listing msg_ptr in .rvcf_reloc tells the loader
# to add the real base when it loads the program.
#
# System call ABI: a7 = number, a0 = argument.  1 = putchar, 2 = exit, 3 = yield
# Build:  tools/build_examples.sh build/examples

    .section .text
    .globl  _start
_start:
    lla     s1, msg_ptr
    ld      s0, 0(s1)               # the relocated address of msg
1:  lbu     a0, 0(s0)
    beqz    a0, 2f
    li      a7, 1                   # putchar
    ecall
    addi    s0, s0, 1
    j       1b
2:  li      a0, 0                   # exit(0)
    li      a7, 2
    ecall

msg:
    .asciz  "Hello from a real code file!"

    .section .data
    .balign 8
msg_ptr:
    .quad   msg

    .section .rvcf_reloc,"",@progbits
    .word   msg_ptr
