# Test programs for the RV64IM simulator (test_rvsim.c). They are assembled by a real
# assembler, so that the simulator's decoder is checked against encodings it did not
# produce itself. test_rvsim_code.h is generated from this file by gen_rvsim_code.sh;
# the test file lists the functions in the same order and checks every one.
#
# Convention: arguments in a0, a1, a2; result in a0; return with ret.

    .text
    .option norelax

# ---- register-register ALU: a0 = a0 op a1; 8 bytes each ----
.macro R name
    \name a0, a0, a1
    ret
.endm
    .balign 8
alu_rr:
    R add
    R sub
    R sll
    R slt
    R sltu
    R xor
    R srl
    R sra
    R or
    R and
    R mul
    R mulh
    R mulhsu
    R mulhu
    R div
    R divu
    R rem
    R remu
    R addw
    R subw
    R sllw
    R srlw
    R sraw
    R mulw
    R divw
    R divuw
    R remw
    R remuw

# ---- register-immediate ALU: a0 = a0 op imm; 8 bytes each ----
.macro I name, imm
    \name a0, a0, \imm
    ret
.endm
    .balign 8
alu_ri:
    I addi, -5
    I addi, 2047
    I addi, -2048
    I slti, 5
    I slti, -1
    I sltiu, 5
    I sltiu, -1
    I xori, -1
    I xori, 0x555
    I ori, 0x0f0
    I andi, 0xff
    I andi, -16
    I slli, 3
    I slli, 63
    I srli, 7
    I srli, 63
    I srai, 7
    I srai, 63
    I addiw, -1
    I addiw, 100
    I slliw, 3
    I slliw, 31
    I srliw, 3
    I srliw, 31
    I sraiw, 3
    I sraiw, 31

# ---- conditional branches: a0 = (a0 cond a1); 32 bytes each ----
.macro B name
    \name a0, a1, 1f
    li a0, 0
    ret
1:  li a0, 1
    ret
    .balign 32
.endm
    .balign 32
branches:
    B beq
    B bne
    B blt
    B bge
    B bltu
    B bgeu

# ---- loads and stores: address in a0 (loads), a0 and value a1 (stores); 8 bytes each ----
    .balign 8
loadstore:
    lb a0, 0(a0)
    ret
    lbu a0, 0(a0)
    ret
    lh a0, 0(a0)
    ret
    lhu a0, 0(a0)
    ret
    lw a0, 0(a0)
    ret
    lwu a0, 0(a0)
    ret
    ld a0, 0(a0)
    ret
    sb a1, 0(a0)
    ret
    sh a1, 0(a0)
    ret
    sw a1, 0(a0)
    ret
    sd a1, 0(a0)
    ret
    lw a0, 4(a0)
    ret
    lw a0, -4(a0)
    ret
    sd a1, -8(a0)
    ret
    sd a1, 2040(a0)
    ret
    ld a0, -2048(a0)
    ret

# ---- constants built by li, lui, auipc; 64 bytes each ----
.macro C val
    li a0, \val
    ret
    .balign 64
.endm
    .balign 64
consts:
    C 0x123456789abcdef0
    C -1
    C 0x7fffffff
    C 0x80000000
    C 0xffffffff
    C 0x8000000000000000
    C 0xdeadbeef
    C -0x800
    C 0x800
    C 0x7ff
    C 0x12345678
    C 0xfffff800
    C 0x7fffffffffffffff
    C 0x00000001ffffffff
    lui a0, 0x80000
    ret
    .balign 64
    lui a0, 0x7ffff
    ret
    .balign 64
    auipc a0, 1
    ret
    .balign 64
    auipc a0, 0xfffff
    ret
    .balign 64

# ---- small programs ----
    .balign 16
progs:
# sum(n) = n + (n-1) + ... + 1
sum:
    li t0, 0
1:  beqz a0, 2f
    add t0, t0, a0
    addi a0, a0, -1
    j 1b
2:  mv a0, t0
    ret

    .balign 16
# fact(n), recursive, with a stack frame
fact:
    addi sp, sp, -16
    sd ra, 8(sp)
    sd a0, 0(sp)
    li t0, 2
    blt a0, t0, 1f
    addi a0, a0, -1
    jal ra, fact
    ld t1, 0(sp)
    mul a0, a0, t1
    j 2f
1:  li a0, 1
2:  ld ra, 8(sp)
    addi sp, sp, 16
    ret

    .balign 16
# bsort(a0 = address of 64-bit integers, a1 = count): bubble sort, ascending
bsort:
    addi a1, a1, -1
1:  blez a1, 5f
    li t0, 0
    mv t1, a0
2:  bge t0, a1, 4f
    ld t2, 0(t1)
    ld t3, 8(t1)
    ble t2, t3, 3f
    sd t3, 0(t1)
    sd t2, 8(t1)
3:  addi t0, t0, 1
    addi t1, t1, 8
    j 2b
4:  addi a1, a1, -1
    j 1b
5:  ret

    .balign 16
# cstrlen(a0 = address of a 0-terminated string)
cstrlen:
    mv t0, a0
1:  lbu t1, 0(t0)
    beqz t1, 2f
    addi t0, t0, 1
    j 1b
2:  sub a0, t0, a0
    ret

    .balign 16
# bcopy(a0 = dst, a1 = src, a2 = n bytes)
bcopy:
    beqz a2, 2f
1:  lbu t0, 0(a1)
    sb t0, 0(a0)
    addi a0, a0, 1
    addi a1, a1, 1
    addi a2, a2, -1
    bnez a2, 1b
2:  ret

    .balign 16
# gcd(a0, a1) by repeated remainder
gcd:
1:  beqz a1, 2f
    remu t0, a0, a1
    mv a0, a1
    mv a1, t0
    j 1b
2:  ret

    .balign 16
# collatz(n): number of steps to reach 1
collatz:
    li t0, 0
    li t3, 3
1:  li t1, 1
    beq a0, t1, 3f
    andi t2, a0, 1
    bnez t2, 2f
    srli a0, a0, 1
    j 4f
2:  mul a0, a0, t3
    addi a0, a0, 1
4:  addi t0, t0, 1
    j 1b
3:  mv a0, t0
    ret

    .balign 16
# bswap-ish: reverse the bytes of a0 using shifts and masks (32-bit ops mixed in)
rev32:
    li t0, 0
    li t1, 4
1:  slliw t0, t0, 8
    andi t2, a0, 0xff
    or t0, t0, t2
    srliw a0, a0, 8
    addi t1, t1, -1
    bnez t1, 1b
    mv a0, t0
    ret
