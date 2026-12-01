# Entry point of a user program written in C: the loader starts the job here
# with the argument in a0 and the stack set up. main's result is the exit code.
#include "syscall.h"

    .section .text.start, "ax"
    .globl  _start
_start:
    call    main
    li      a7, SYS_EXIT
    ecall
1:  j       1b
