# Small user programs, embedded in the kernel image and copied into a job's
# code page at USER_BASE. They are position independent (PC-relative
# addressing only), so they run correctly wherever they are copied.
#
# System call ABI: a7 = number, a0 = argument.
#   1 = putchar, 2 = exit, 3 = yield
# A job's argument arrives in a0 at entry.

#include "syscall.h"

    .section .rodata

# Prints a string with SYS_PUTCHAR, then exits with code 0.
    .balign 4
    .globl user_hello_start
    .globl user_hello_end
user_hello_start:
    lla     s0, 2f
1:  lbu     a0, 0(s0)
    beqz    a0, 3f
    li      a7, 1
    ecall
    addi    s0, s0, 1
    j       1b
3:  li      a0, 0
    li      a7, 2
    ecall
2:  .asciz  "Hello from user mode!"
user_hello_end:

# Tries to read kernel memory. The kernel's pages have no U bit, so this
# must trap and the job must be killed before it reaches the exit call.
    .balign 4
    .globl user_fault_start
    .globl user_fault_end
user_fault_start:
    li      t0, 0x80200000
    lbu     a0, 0(t0)
    li      a0, 0
    li      a7, 2
    ecall
user_fault_end:

# Cooperative: prints the character in a0 five times, yielding the CPU after
# each one, then exits with code 0.
    .balign 4
    .globl user_yield_start
    .globl user_yield_end
user_yield_start:
    mv      s1, a0
    li      s2, 5
1:  mv      a0, s1
    li      a7, 1
    ecall
    li      a7, 3
    ecall
    addi    s2, s2, -1
    bnez    s2, 1b
    li      a0, 0
    li      a7, 2
    ecall
user_yield_end:

# Never yields: prints the character in a0, burns CPU in a delay loop, and
# repeats 30 times. Only timer preemption lets another job run meanwhile.
# Change the 1500000 below to make the delay shorter or longer.
    .balign 4
    .globl user_spin_start
    .globl user_spin_end
user_spin_start:
    mv      s1, a0
    li      s2, 30
1:  mv      a0, s1
    li      a7, 1
    ecall
    li      t0, 1500000
2:  addi    t0, t0, -1
    bnez    t0, 2b
    addi    s2, s2, -1
    bnez    s2, 1b
    li      a0, 0
    li      a7, 2
    ecall
user_spin_end:

# For the loader test: a program laid out as a two-page code file. The first
# page (from user_reloc_start) is code; the second (user_reloc_data) is data.
# The data page starts with a 64-bit word holding the offset of the message
# from the image start, which the code file lists as a relocation, so after
# loading it must equal the message's real address. A word further into the
# data page lies beyond the stored bytes, so it must read as zero (the
# zero-fill rule). Exits 0 if both hold and the message prints, else 2.
    .balign 4
    .globl user_reloc_start
    .globl user_reloc_data
    .globl user_reloc_end
user_reloc_start:
    lla     s1, user_reloc_data
    ld      s2, 0(s1)               # relocated pointer to the message
    lla     s3, user_reloc_msg
    bne     s2, s3, 9f              # relocation must give the real address
    ld      t0, 256(s1)             # never stored in the file: must be zero
    bnez    t0, 9f
    li      t1, 0x5a5a
    sd      t1, 256(s1)             # data page must be writable
    ld      t2, 256(s1)
    bne     t1, t2, 9f
1:  lbu     a0, 0(s2)
    beqz    a0, 8f
    li      a7, 1
    ecall
    addi    s2, s2, 1
    j       1b
8:  li      a0, 0
    li      a7, 2
    ecall
9:  li      a0, 2
    li      a7, 2
    ecall
    .org    user_reloc_start + 4096
user_reloc_data:
    .quad   user_reloc_msg - user_reloc_start
user_reloc_msg:
    .asciz  "Relocation and zero-fill both work."
user_reloc_end:

# For the binder test: three modules that call each other through import slots.
#
#   user_putc   library, entry Put(char):char. Prints the character in a0 with
#               SYS_PUTCHAR and returns 0x42 in a0.
#   user_twice  library, entry PutTwice(char):char. Calls Put twice through its
#               own import slot (a library using a library) and returns what
#               Put returned.
#   user_bind   program. Calls PutTwice through its import slot for each
#               character of a string, and exits 0 only if every call returned
#               0x42, else 2. A missing or wrong slot makes it fault instead.
#
# user_twice and user_bind are laid out as two-page code files: code in the
# first page, and an 8-byte import slot at the start of the second (at +4096),
# which the binder fills in.
    .balign 4
    .globl user_putc_start
    .globl user_putc_end
user_putc_start:
    li      a7, 1
    ecall
    li      a0, 0x42
    ret
user_putc_end:

    .balign 4
    .globl user_twice_start
    .globl user_twice_data
    .globl user_twice_end
user_twice_start:
    lla     t1, user_twice_data
    mv      t6, ra
    mv      t5, a0
    ld      t0, 0(t1)
    mv      a0, t5
    jalr    t0
    ld      t0, 0(t1)
    mv      a0, t5
    jalr    t0
    jr      t6
    .org    user_twice_start + 4096
user_twice_data:
    .quad   0
user_twice_end:

    .balign 4
    .globl user_bind_start
    .globl user_bind_data
    .globl user_bind_end
user_bind_start:
    lla     s1, user_bind_data
    lla     s2, 2f
1:  lbu     a0, 0(s2)
    beqz    a0, 3f
    ld      t0, 0(s1)
    jalr    t0
    li      t1, 0x42
    bne     a0, t1, 9f
    addi    s2, s2, 1
    j       1b
3:  li      a0, 0
    li      a7, 2
    ecall
9:  li      a0, 2
    li      a7, 2
    ecall
2:  .asciz  "bound"
    .org    user_bind_start + 4096
user_bind_data:
    .quad   0
user_bind_end:

# For the system call test: exercises the file, console and task calls through
# the real MMU and file system. a0 = 0 for an ordinary job, 1 for a job started
# from a compiler file (which may stamp). Exits 0 if every check holds; if one
# fails it exits with that check's number, so the boot test can say which.
#
# It needs BIN/TSTHELLO (a stamped program) and BIN/NOSTAMP (an unstamped one), and
# in compiler mode TMP/STAMPME (valid code, unstamped) and TMP/GARBAGE (a code
# file that is not valid code); code_test.c sets these up.
    .macro  sysc num
    li      a7, \num
    ecall
    .endm

    # fail with code \code unless register \reg equals \val
    .macro  expect reg, val, code
    li      t0, \val
    li      t1, \code
    bne     \reg, t0, user_sys_fail
    .endm

    # a0 = address of the name, a1 = its length (given as a number: GNU as
    # will not take a label difference as the operand of li)
    .macro  namearg label, len
    lla     a0, \label
    li      a1, \len
    .endm

    .balign 4
    .globl user_sys_start
    .globl user_sys_end
user_sys_start:
    j       user_sys_code
n_f1:        .ascii "TMP/F1"
n_hello:     .ascii "BIN/TSTHELLO"
n_nostamp:   .ascii "BIN/NOSTAMP"
n_nosuch:    .ascii "NO/SUCH"
n_stampme:   .ascii "TMP/STAMPME"
n_garbage:   .ascii "TMP/GARBAGE"
msg_hello:   .ascii "hello"
    .balign 4
user_sys_code:
    mv      s0, a0                  # mode
    addi    sp, sp, -256            # scratch space

    sysc    SYS_GETID               # 1: ids start at 1
    li      t1, 1
    blez    a0, user_sys_fail

    namearg n_f1, 6                    # 2, 3: create a file; again is an error
    li      a2, 0
    li      a3, 0
    sysc    SYS_CREATE
    expect  a0, 0, 2
    namearg n_f1, 6
    li      a2, 0
    li      a3, 0
    sysc    SYS_CREATE
    expect  a0, E_EXIST, 3

    namearg n_f1, 6                    # 4: open for reading and writing
    li      a2, OPEN_READ | OPEN_WRITE
    sysc    SYS_OPEN
    li      t1, 4
    blez    a0, user_sys_fail
    mv      s1, a0

    mv      a0, s1                  # 5: write five bytes
    lla     a1, msg_hello
    li      a2, 5
    sysc    SYS_WRITE
    expect  a0, 5, 5

    mv      a0, s1                  # 6: seek back to the start
    li      a1, 0
    li      a2, SEEK_SET
    sysc    SYS_SEEK
    expect  a0, 0, 6

    mv      a0, s1                  # 7, 8, 9: read them back
    mv      a1, sp
    li      a2, 16
    sysc    SYS_READ
    expect  a0, 5, 7
    lbu     t2, 0(sp)
    expect  t2, 104, 8              # 'h'
    lbu     t2, 4(sp)
    expect  t2, 111, 9              # 'o'

    mv      a0, s1                  # 10: now at the end, so 0 bytes
    mv      a1, sp
    li      a2, 16
    sysc    SYS_READ
    expect  a0, 0, 10

    mv      a0, s1                  # 11: reading into kernel memory is refused
    li      a1, 0
    li      a2, SEEK_SET
    sysc    SYS_SEEK
    mv      a0, s1
    li      a1, 0x80200000
    li      a2, 1
    sysc    SYS_READ
    expect  a0, E_FAULT, 11

    namearg n_f1, 6                    # 12, 13: stat reports the size
    mv      a2, sp
    sysc    SYS_STAT
    expect  a0, 0, 12
    ld      t2, 0(sp)
    expect  t2, 5, 13

    mv      a0, s1                  # 14, 15: close, and closing twice is an error
    sysc    SYS_CLOSE
    expect  a0, 0, 14
    mv      a0, s1
    sysc    SYS_CLOSE
    expect  a0, E_BADH, 15

    namearg n_f1, 6                    # 16, 17: remove it; then it is gone
    sysc    SYS_REMOVE
    expect  a0, 0, 16
    namearg n_f1, 6
    mv      a2, sp
    sysc    SYS_STAT
    expect  a0, E_NOENT, 17

    li      a0, 0                   # 18: handle 0 is the console
    lla     a1, msg_hello
    li      a2, 5
    sysc    SYS_WRITE
    expect  a0, 5, 18

    namearg n_hello, 12                # 19-22: run a program and collect its exit code
    li      a2, 0
    li      a3, 0
    li      a4, 0
    sysc    SYS_SPAWN
    li      t1, 19
    blez    a0, user_sys_fail
    mv      s2, a0
    mv      a0, s2
    sysc    SYS_WAIT
    expect  a0, 0, 20
    expect  a1, 0, 21               # the child exited with code 0
    mv      a0, s2
    sysc    SYS_WAIT
    expect  a0, E_CHILD, 22         # it can be waited for only once

    namearg n_nostamp, 11               # 23, 24: an unstamped file cannot be run,
    li      a2, 0                   # and the reason is written to our buffer
    mv      a3, sp
    li      a4, 64
    sysc    SYS_SPAWN
    expect  a0, E_NOEXEC, 23
    lbu     t2, 0(sp)
    li      t1, 24
    beqz    t2, user_sys_fail

    namearg n_nosuch, 7                # 25: a missing file
    li      a2, 0
    li      a3, 0
    li      a4, 0
    sysc    SYS_SPAWN
    expect  a0, E_NOENT, 25

    namearg n_stampme, 11               # 26-28: only a compiler may stamp
    sysc    SYS_STAMP
    bnez    s0, 1f
    expect  a0, E_PERM, 26
    j       2f
1:  expect  a0, 0, 27
    namearg n_garbage, 11               # and only valid code
    sysc    SYS_STAMP
    expect  a0, E_INVAL, 28
2:
    li      a0, 0
    li      a7, SYS_EXIT
    ecall
user_sys_fail:
    mv      a0, t1
    li      a7, SYS_EXIT
    ecall
user_sys_end:

# Floating-point registers must belong to the job. a0 = a pattern (a letter). The job fills
# f0..f31 with (pattern << 8) + register number + (round << 16) as raw bits, sets the
# rounding mode in fcsr to pattern & 7, yields, and checks that all 32 registers and
# the rounding mode are what it left; 50 rounds, each ending with new values (so the
# registers are changed and have to be saved at the next switch). Two jobs with
# different patterns run at the same time, and the timer switches them as well.
# The first FP instruction traps (the unit is off): the kernel turns it on and retries.
# Exits 0 if all is well, else with 1+register number, or 40 for the rounding mode.
    .option push
    .option arch, +d
    .balign 4
    .globl user_fp_start
    .globl user_fp_end
user_fp_start:
    mv      s0, a0                  # pattern
    li      s1, 50                  # rounds left
    li      s2, 0                   # round number
    j       fp_fill

fp_round:
    li      a7, 3                   # yield
    ecall
    slli    t1, s0, 8
    slli    t3, s2, 16
    add     t1, t1, t3
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    addi    t0, t1, \n
    fmv.x.d t2, f\n
    beq     t2, t0, 1f
    slli    a0, s2, 8               # the exit code says which round and which register
    addi    a0, a0, \n + 1
    j       fp_fail
1:
    .endr
    frrm    t2
    andi    t0, s0, 7
    beq     t2, t0, 2f
    slli    a0, s2, 8
    addi    a0, a0, 40              # (40: the rounding mode)
    j       fp_fail
2:  addi    s2, s2, 1
    addi    s1, s1, -1
    beqz    s1, fp_done

fp_fill:
    slli    t1, s0, 8
    slli    t3, s2, 16
    add     t1, t1, t3
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    addi    t0, t1, \n
    fmv.d.x f\n, t0
    .endr
    andi    t0, s0, 7
    fsrm    zero, t0
    j       fp_round

fp_done:
    li      a0, 0
fp_fail:
    li      a7, SYS_EXIT
    ecall
user_fp_end:
    .option pop

# An instruction no hart knows. It traps as illegal but is not an FP instruction, so the
# job must be killed (not given an FP unit).
    .balign 4
    .globl user_illegal_start
    .globl user_illegal_end
user_illegal_start:
    .word   0xffffffff
    li      a0, 0
    li      a7, SYS_EXIT
    ecall
user_illegal_end:

# Descriptor arrays (see syscall.h). a0 = mode:
#   0  the whole test: open, fill, grow, shrink, regrow (zeros, not old data), bad handles, close,
#      a byte array, all 16 handles. Exits 0 if every check held, else a code that names the check.
#   1  open an array of exactly two pages and read the element just past its end: must end the
#      job as an index trap (exit code 1).
#   2  store into the descriptor page, which is read-only: must kill the job (exit code -1).
    .macro ARR_EXPECT reg, val, code        # exit with 'code' unless reg == val (clobbers t6)
    li      t6, \val
    beq     \reg, t6, .Lx\@
    li      a0, \code
    j       array_bye
.Lx\@:
    .endm

    .balign 4
    .globl user_array_start
    .globl user_array_end
user_array_start:
    mv      s0, a0
    li      s1, ARRAY_WINDOW_VA
    li      s2, ARRAY_DESC_VA

    li      a0, 0                       # a private array of 1000 words
    li      a1, 0
    li      a2, ARRAY_CREATE
    li      a3, 1000
    li      a7, SYS_ARRAY_OPEN
    ecall
    ARR_EXPECT  a0, 0, 10
    ld      t0, 8(s2)
    ARR_EXPECT  t0, 8000, 11
    ld      t0, 0(s2)
    sub     t0, t0, s1
    ARR_EXPECT  t0, 0, 12
    ld      t0, 16(s2)
    ARR_EXPECT  t0, 8, 13
    li      t0, 1
    beq     s0, t0, array_oob
    li      t0, 2
    beq     s0, t0, array_desc

    li      t3, 0                       # a[i] = 3i + 1
    li      t4, 1000
    mv      t5, s1
1:  slli    t0, t3, 1
    add     t0, t0, t3
    addi    t0, t0, 1
    sd      t0, 0(t5)
    addi    t5, t5, 8
    addi    t3, t3, 1
    bne     t3, t4, 1b
    li      a1, 1000
    jal     array_chk_pat
    ARR_EXPECT  a0, 0, 14

    li      a1, 3000                    # grow to 3000: old data kept, new part zero
    jal     array_do_resize
    ARR_EXPECT  a0, 0, 20
    ld      t0, 8(s2)
    ARR_EXPECT  t0, 24000, 21
    li      a1, 1000
    jal     array_chk_pat
    ARR_EXPECT  a0, 0, 22
    li      a1, 1000
    li      a2, 3000
    jal     array_chk_zero
    ARR_EXPECT  a0, 0, 23

    li      t0, 23992                   # a[2999] = 77
    add     t0, t0, s1
    li      t1, 77
    sd      t1, 0(t0)

    li      a1, 10                      # shrink to 10 words (frees five pages)
    jal     array_do_resize
    ARR_EXPECT  a0, 0, 30
    ld      t0, 8(s2)
    ARR_EXPECT  t0, 80, 31
    li      a1, 10
    jal     array_chk_pat
    ARR_EXPECT  a0, 0, 32

    li      a1, 100                     # regrow to 100 words inside the same page: zeros
    jal     array_do_resize
    ARR_EXPECT  a0, 0, 33
    li      a1, 10
    jal     array_chk_pat
    ARR_EXPECT  a0, 0, 34
    li      a1, 10
    li      a2, 100
    jal     array_chk_zero
    ARR_EXPECT  a0, 0, 35

    li      a1, 3000                    # and over the pages that were freed: zeros again
    jal     array_do_resize
    ARR_EXPECT  a0, 0, 36
    li      a1, 100
    li      a2, 3000
    jal     array_chk_zero
    ARR_EXPECT  a0, 0, 37

    li      a0, 0                       # too long: E_INVAL, the array is as it was
    li      a1, 0x7fffffffffffffff
    li      a7, SYS_ARRAY_RESIZE
    ecall
    ARR_EXPECT  a0, E_INVAL, 40
    ld      t0, 8(s2)
    ARR_EXPECT  t0, 24000, 41
    li      a0, 5                       # handles that are not open
    li      a1, 1
    li      a7, SYS_ARRAY_RESIZE
    ecall
    ARR_EXPECT  a0, E_BADH, 42
    li      a0, 7
    li      a7, SYS_ARRAY_CLOSE
    ecall
    ARR_EXPECT  a0, E_BADH, 43
    li      a0, 16
    li      a7, SYS_ARRAY_CLOSE
    ecall
    ARR_EXPECT  a0, E_BADH, 44

    li      a0, 0                       # close: the descriptor is empty again
    li      a7, SYS_ARRAY_CLOSE
    ecall
    ARR_EXPECT  a0, 0, 45
    ld      t0, 8(s2)
    ARR_EXPECT  t0, 0, 46
    ld      t0, 0(s2)
    ARR_EXPECT  t0, 0, 47

    li      a0, 0                       # a byte array of 5000: the handle is used again
    li      a1, 0
    li      a2, ARRAY_CREATE | ARRAY_BYTES
    li      a3, 5000
    li      a7, SYS_ARRAY_OPEN
    ecall
    ARR_EXPECT  a0, 0, 50
    ld      t0, 16(s2)
    ARR_EXPECT  t0, 1, 51
    ld      t0, 8(s2)
    ARR_EXPECT  t0, 5000, 52
    li      t0, 4999
    add     t0, t0, s1
    li      t1, 0x5a
    sb      t1, 0(t0)
    lbu     t2, 0(t0)
    ARR_EXPECT  t2, 0x5a, 53
    li      a1, 5
    jal     array_do_resize
    ARR_EXPECT  a0, 0, 54
    ld      t0, 8(s2)
    ARR_EXPECT  t0, 5, 55
    li      a0, 0
    li      a7, SYS_ARRAY_CLOSE
    ecall
    ARR_EXPECT  a0, 0, 56

    li      s3, 0                       # all 16 handles, then one too many
1:  li      a0, 0
    li      a1, 0
    li      a2, ARRAY_CREATE
    li      a3, 1
    li      a7, SYS_ARRAY_OPEN
    ecall
    sub     t0, a0, s3
    ARR_EXPECT  t0, 0, 60
    addi    s3, s3, 1
    li      t0, SYS_MAX_ARRAYS
    bne     s3, t0, 1b
    li      a0, 0
    li      a1, 0
    li      a2, ARRAY_CREATE
    li      a3, 1
    li      a7, SYS_ARRAY_OPEN
    ecall
    ARR_EXPECT  a0, E_NOHANDLE, 61
    li      s3, 0
2:  mv      a0, s3
    li      a7, SYS_ARRAY_CLOSE
    ecall
    ARR_EXPECT  a0, 0, 62
    addi    s3, s3, 1
    li      t0, SYS_MAX_ARRAYS
    bne     s3, t0, 2b

    li      a0, 0                       # leave one array open: job exit must free it
    li      a1, 0
    li      a2, ARRAY_CREATE
    li      a3, 20000
    li      a7, SYS_ARRAY_OPEN
    ecall
    ARR_EXPECT  a0, 0, 70
    li      a0, 0
    j       array_bye

array_oob:
    li      a1, 1024                    # exactly two pages
    jal     array_do_resize
    ARR_EXPECT  a0, 0, 80
    li      t1, 8192
    add     t1, t1, s1
    ld      t0, 0(t1)                   # one element past the end: page fault in the window
    li      a0, 99
    j       array_bye

array_desc:
    sd      zero, 8(s2)                 # the descriptor page is read-only
    li      a0, 98
array_bye:
    li      a7, SYS_EXIT
    ecall

array_chk_pat:                          # a1 = count: a0 = 0 if a[i] == 3i + 1 for every i < count
    li      t3, 0
    mv      t5, s1
1:  beq     t3, a1, 3f
    slli    t0, t3, 1
    add     t0, t0, t3
    addi    t0, t0, 1
    ld      t1, 0(t5)
    bne     t0, t1, 2f
    addi    t5, t5, 8
    addi    t3, t3, 1
    j       1b
2:  li      a0, 1
    ret
3:  li      a0, 0
    ret

array_chk_zero:                         # a1 = from, a2 = to: a0 = 0 if a[i] == 0 for from <= i < to
    slli    t5, a1, 3
    add     t5, t5, s1
1:  bge     a1, a2, 3f
    ld      t1, 0(t5)
    bnez    t1, 2f
    addi    t5, t5, 8
    addi    a1, a1, 1
    j       1b
2:  li      a0, 1
    ret
3:  li      a0, 0
    ret

array_do_resize:                        # a1 = new length of handle 0: a0 = result
    li      a0, 0
    li      a7, SYS_ARRAY_RESIZE
    ecall
    ret
user_array_end:
