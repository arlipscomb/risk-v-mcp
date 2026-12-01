/* Tests for the RV64IM simulator.
 *
 * Most of the code under test comes from test_rvsim.S, assembled by a real assembler
 * (test_rvsim_code.h), and every result is compared with the same operation computed
 * natively here. A few tests use hand-encoded instructions, for faults and odd cases. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rvsim.h"
#include "test_rvsim_code.h"

#define BASE   ((uint64_t)0x100000000ull)
#define MEMSZ  ((uint64_t)0x100000)
#define STOP   ((uint64_t)0xdead0000ull)
#define DATA   (BASE + 0x10000)

static uint8_t memory[MEMSZ];
static struct rvsim s;
static int failures, checks;

static void check(int ok, const char *fmt, ...)
{
    checks++;
    if (!ok) {
        va_list ap;

        failures++;
        va_start(ap, fmt);
        vprintf(fmt, ap);
        va_end(ap);
        printf("\n");
    }
}

static void setup(void)
{
    memset(memory, 0, sizeof memory);
    rv_init(&s, memory, BASE, MEMSZ);
    s.stop_pc = STOP;
    s.max_steps = 1000000;
    rv_write(&s, BASE, rvcode, sizeof rvcode);
}

static uint64_t call(uint64_t off, uint64_t a0, uint64_t a1, uint64_t a2)
{
    enum rv_stop r;

    s.pc = BASE + off;
    s.x[1] = STOP;
    s.x[2] = BASE + MEMSZ - 64;
    s.x[10] = a0;
    s.x[11] = a1;
    s.x[12] = a2;
    s.steps = 0;
    r = rv_run(&s);
    check(r == RV_RETURNED, "function at %#llx stopped: %d, fault %s at pc %#llx",
          (unsigned long long)off, (int)r, rv_fault_name(s.fault), (unsigned long long)s.fault_pc);
    return s.x[10];
}

/* ---- native references, written separately from the simulator ---- */

static uint64_t sext32(uint32_t v) { return (uint64_t)(int64_t)(int32_t)v; }

static uint64_t sra64(uint64_t a, unsigned n)
{
    return n == 0 ? a : (a >> n) | ((a >> 63) ? ~(~(uint64_t)0 >> n) : 0);
}

static uint32_t sra32(uint32_t a, unsigned n)
{
    return n == 0 ? a : (a >> n) | ((a >> 31) ? ~(~(uint32_t)0 >> n) : 0);
}

static uint64_t ref_rr(int op, uint64_t a, uint64_t b)
{
    int64_t sa = (int64_t)a, sb = (int64_t)b;
    uint32_t a32 = (uint32_t)a, b32 = (uint32_t)b;
    int32_t sa32 = (int32_t)a32, sb32 = (int32_t)b32;

    switch (op) {
    case 0: return a + b;
    case 1: return a - b;
    case 2: return a << (b & 63);
    case 3: return sa < sb;
    case 4: return a < b;
    case 5: return a ^ b;
    case 6: return a >> (b & 63);
    case 7: return sra64(a, (unsigned)(b & 63));
    case 8: return a | b;
    case 9: return a & b;
    case 10: return a * b;
    case 11: return (uint64_t)(((__int128)sa * (__int128)sb) >> 64);
    case 12: return (uint64_t)(((__int128)sa * (__int128)b) >> 64);
    case 13: return (uint64_t)(((unsigned __int128)a * b) >> 64);
    case 14:
        if (b == 0) return ~(uint64_t)0;
        if (a == (uint64_t)INT64_MIN && sb == -1) return a;
        return (uint64_t)(sa / sb);
    case 15: return b == 0 ? ~(uint64_t)0 : a / b;
    case 16:
        if (b == 0) return a;
        if (a == (uint64_t)INT64_MIN && sb == -1) return 0;
        return (uint64_t)(sa % sb);
    case 17: return b == 0 ? a : a % b;
    case 18: return sext32(a32 + b32);
    case 19: return sext32(a32 - b32);
    case 20: return sext32(a32 << (b32 & 31));
    case 21: return sext32(a32 >> (b32 & 31));
    case 22: return sext32(sra32(a32, b32 & 31));
    case 23: return sext32(a32 * b32);
    case 24:
        if (b32 == 0) return ~(uint64_t)0;
        if (sa32 == INT32_MIN && sb32 == -1) return sext32(a32);
        return sext32((uint32_t)(sa32 / sb32));
    case 25: return b32 == 0 ? ~(uint64_t)0 : sext32(a32 / b32);
    case 26:
        if (b32 == 0) return sext32(a32);
        if (sa32 == INT32_MIN && sb32 == -1) return 0;
        return sext32((uint32_t)(sa32 % sb32));
    default: return b32 == 0 ? sext32(a32) : sext32(a32 % b32);
    }
}

static const char *rr_names[] = {
    "add", "sub", "sll", "slt", "sltu", "xor", "srl", "sra", "or", "and", "mul", "mulh",
    "mulhsu", "mulhu", "div", "divu", "rem", "remu", "addw", "subw", "sllw", "srlw", "sraw",
    "mulw", "divw", "divuw", "remw", "remuw"
};

static uint64_t ref_ri(int op, uint64_t a)
{
    uint32_t a32 = (uint32_t)a;

    switch (op) {
    case 0: return a - 5;
    case 1: return a + 2047;
    case 2: return a - 2048;
    case 3: return (int64_t)a < 5;
    case 4: return (int64_t)a < -1;
    case 5: return a < 5;
    case 6: return a < ~(uint64_t)0;     /* the immediate -1 is sign-extended, then compared unsigned */
    case 7: return ~a;
    case 8: return a ^ 0x555;
    case 9: return a | 0x0f0;
    case 10: return a & 0xff;
    case 11: return a & ~(uint64_t)15;
    case 12: return a << 3;
    case 13: return a << 63;
    case 14: return a >> 7;
    case 15: return a >> 63;
    case 16: return sra64(a, 7);
    case 17: return sra64(a, 63);
    case 18: return sext32(a32 - 1);
    case 19: return sext32(a32 + 100);
    case 20: return sext32(a32 << 3);
    case 21: return sext32(a32 << 31);
    case 22: return sext32(a32 >> 3);
    case 23: return sext32(a32 >> 31);
    case 24: return sext32(sra32(a32, 3));
    default: return sext32(sra32(a32, 31));
    }
}

static const uint64_t vals[] = {
    0, 1, 2, 3, 7, 31, 32, 63, 64, ~(uint64_t)0, ~(uint64_t)1, ~(uint64_t)2, ~(uint64_t)6,
    0x7fffffffull, 0x80000000ull, 0xffffffffull, 0x100000000ull, 0xffffffff80000000ull,
    0x7fffffffffffffffull, 0x8000000000000000ull, 0x123456789abcdef0ull, 0xfedcba9876543210ull,
    0x00000000deadbeefull, 5, 0xfffull
};
#define NVALS (sizeof vals / sizeof vals[0])

static void test_alu(void)
{
    for (int op = 0; op < 28; op++) {
        for (size_t i = 0; i < NVALS; i++) {
            for (size_t j = 0; j < NVALS; j++) {
                uint64_t got = call(OFF_alu_rr + 8u * (unsigned)op, vals[i], vals[j], 0);
                uint64_t want = ref_rr(op, vals[i], vals[j]);

                check(got == want, "%s %#llx, %#llx: want %#llx, got %#llx", rr_names[op],
                      (unsigned long long)vals[i], (unsigned long long)vals[j],
                      (unsigned long long)want, (unsigned long long)got);
            }
        }
    }
    for (int op = 0; op < 26; op++) {
        for (size_t i = 0; i < NVALS; i++) {
            uint64_t got = call(OFF_alu_ri + 8u * (unsigned)op, vals[i], 0, 0);
            uint64_t want = ref_ri(op, vals[i]);

            check(got == want, "immediate op %d on %#llx: want %#llx, got %#llx", op,
                  (unsigned long long)vals[i], (unsigned long long)want, (unsigned long long)got);
        }
    }
}

static void test_branches(void)
{
    for (int op = 0; op < 6; op++) {
        for (size_t i = 0; i < NVALS; i++) {
            for (size_t j = 0; j < NVALS; j++) {
                uint64_t a = vals[i], b = vals[j];
                int64_t sa = (int64_t)a, sb = (int64_t)b;
                uint64_t want = op == 0 ? a == b : op == 1 ? a != b : op == 2 ? sa < sb
                              : op == 3 ? sa >= sb : op == 4 ? a < b : a >= b;
                uint64_t got = call(OFF_branches + 32u * (unsigned)op, a, b, 0);

                check(got == want, "branch %d on %#llx, %#llx: want %llu, got %llu", op,
                      (unsigned long long)a, (unsigned long long)b, (unsigned long long)want,
                      (unsigned long long)got);
            }
        }
    }
}

static const uint8_t pattern[16] = {
    0xf0, 0xe1, 0xd2, 0xc3, 0xb4, 0xa5, 0x96, 0x87, 0x78, 0x69, 0x5a, 0x4b, 0x3c, 0x2d, 0x1e, 0x0f
};

static uint64_t le(const uint8_t *p, int n)
{
    uint64_t v = 0;

    for (int i = n - 1; i >= 0; i--) {
        v = v * 256 + p[i];
    }
    return v;
}

static uint64_t sext_n(uint64_t v, int bytes)
{
    uint64_t sign = (uint64_t)1 << (bytes * 8 - 1);

    return bytes == 8 ? v : (v ^ sign) - sign;
}

static void test_memory_ops(void)
{
    /* loads: lb lbu lh lhu lw lwu ld */
    static const int bytes[7] = {1, 1, 2, 2, 4, 4, 8};
    static const int is_signed[7] = {1, 0, 1, 0, 1, 0, 1};

    for (int k = 0; k < 7; k++) {
        for (int shift = 0; shift + bytes[k] <= 16; shift += bytes[k]) {
            uint64_t v = le(pattern + shift, bytes[k]);
            uint64_t want = is_signed[k] ? sext_n(v, bytes[k]) : v;
            uint64_t got;

            setup();
            rv_write(&s, DATA, pattern, 16);
            got = call(OFF_loadstore + 8u * (unsigned)k, DATA + (uint64_t)shift, 0, 0);
            check(got == want, "load %d at +%d: want %#llx, got %#llx", k, shift,
                  (unsigned long long)want, (unsigned long long)got);
        }
    }
    /* stores: sb sh sw sd write only their own width */
    for (int k = 0; k < 4; k++) {
        int n = 1 << k;
        uint64_t value = 0x1122334455667788ull;
        uint8_t want[16], got[16];

        setup();
        rv_write(&s, DATA, pattern, 16);
        memcpy(want, pattern, 16);
        for (int i = 0; i < n; i++) {
            want[8 + i] = (uint8_t)(value >> (8 * i));
        }
        call(OFF_loadstore + 8u * (unsigned)(7 + k), DATA + 8, value, 0);
        rv_read(&s, DATA, got, 16);
        check(memcmp(want, got, 16) == 0, "store of %d bytes wrote the wrong bytes", n);
    }
    /* displacements, including negative and the extremes */
    {
        uint8_t got[8];
        uint64_t v;

        setup();
        rv_write(&s, DATA, pattern, 16);
        v = call(OFF_loadstore + 8u * 11, DATA, 0, 0); /* lw 4(a0) */
        check(v == sext_n(le(pattern + 4, 4), 4), "lw 4(a0): %#llx", (unsigned long long)v);
        v = call(OFF_loadstore + 8u * 12, DATA + 8, 0, 0); /* lw -4(a0) */
        check(v == sext_n(le(pattern + 4, 4), 4), "lw -4(a0): %#llx", (unsigned long long)v);
        call(OFF_loadstore + 8u * 13, DATA + 16, 0x0102030405060708ull, 0); /* sd -8(a0) */
        rv_read(&s, DATA + 8, got, 8);
        check(le(got, 8) == 0x0102030405060708ull, "sd -8(a0) wrote %#llx", (unsigned long long)le(got, 8));
        call(OFF_loadstore + 8u * 14, DATA, 0x1112131415161718ull, 0); /* sd 2040(a0) */
        rv_read(&s, DATA + 2040, got, 8);
        check(le(got, 8) == 0x1112131415161718ull, "sd 2040(a0) wrote %#llx", (unsigned long long)le(got, 8));
        v = call(OFF_loadstore + 8u * 15, DATA + 2048, 0, 0); /* ld -2048(a0) */
        check(v == le(pattern, 8), "ld -2048(a0): %#llx", (unsigned long long)v);
    }
}

static void test_constants(void)
{
    static const uint64_t want[] = {
        0x123456789abcdef0ull, ~(uint64_t)0, 0x7fffffffull, 0x80000000ull, 0xffffffffull,
        0x8000000000000000ull, 0xdeadbeefull, ~(uint64_t)0x7ff, 0x800, 0x7ff, 0x12345678ull,
        0xfffff800ull, 0x7fffffffffffffffull, 0x1ffffffffull, 0xffffffff80000000ull, 0x7ffff000ull
    };

    setup();
    for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        uint64_t got = call(OFF_consts + 64u * (unsigned)i, 0, 0, 0);

        check(got == want[i], "constant %zu: want %#llx, got %#llx", i, (unsigned long long)want[i],
              (unsigned long long)got);
    }
    check(call(OFF_consts + 64u * 16, 0, 0, 0) == BASE + OFF_consts + 64u * 16 + 0x1000, "auipc a0, 1");
    check(call(OFF_consts + 64u * 17, 0, 0, 0) == BASE + OFF_consts + 64u * 17 - 0x1000, "auipc a0, 0xfffff");
}

static int cmp64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;

    return x < y ? -1 : x > y;
}

static void test_programs(void)
{
    setup();
    check(call(OFF_sum, 0, 0, 0) == 0, "sum(0)");
    check(call(OFF_sum, 100, 0, 0) == 5050, "sum(100)");
    check(call(OFF_sum, 10000, 0, 0) == 50005000, "sum(10000)");
    {
        uint64_t f = 1;

        for (uint64_t n = 0; n <= 25; n++) {
            uint64_t got = call(OFF_fact, n, 0, 0);

            if (n > 1) {
                f *= n;
            }
            check(got == f, "fact(%llu): want %llu, got %llu", (unsigned long long)n,
                  (unsigned long long)f, (unsigned long long)got);
        }
    }
    /* the recursion leaves the stack pointer where it found it */
    check(s.x[2] == BASE + MEMSZ - 64, "fact left sp at %#llx", (unsigned long long)s.x[2]);
    for (int n = 0; n <= 40; n += (n < 5 ? 1 : 7)) {
        int64_t a[64], b[64];

        srand(100 + (unsigned)n);
        for (int i = 0; i < n; i++) {
            a[i] = (int64_t)(((uint64_t)rand() << 40) ^ ((uint64_t)rand() << 20) ^ (uint64_t)rand()) - (1ll << 50);
            if (i % 5 == 0) {
                a[i] = i % 10 == 0 ? INT64_MIN : INT64_MAX;
            }
            b[i] = a[i];
        }
        rv_write(&s, DATA, a, sizeof a);
        call(OFF_bsort, DATA, (uint64_t)n, 0);
        rv_read(&s, DATA, a, sizeof a);
        qsort(b, (size_t)n, sizeof b[0], cmp64);
        check(memcmp(a, b, (size_t)n * sizeof a[0]) == 0, "bsort of %d elements", n);
    }
    {
        static const char *strs[] = {"", "a", "hello", "0123456789abcdef0123456789abcdef"};

        for (size_t i = 0; i < 4; i++) {
            rv_write(&s, DATA, strs[i], strlen(strs[i]) + 1);
            check(call(OFF_cstrlen, DATA, 0, 0) == strlen(strs[i]), "cstrlen of \"%s\"", strs[i]);
        }
    }
    {
        uint8_t src[100], dst[100];

        for (int i = 0; i < 100; i++) {
            src[i] = (uint8_t)(i * 7 + 3);
        }
        for (int n = 0; n <= 100; n += 11) {
            memset(dst, 0xee, sizeof dst);
            rv_write(&s, DATA, src, 100);
            rv_write(&s, DATA + 0x1000, dst, 100);
            call(OFF_bcopy, DATA + 0x1000, DATA, (uint64_t)n);
            rv_read(&s, DATA + 0x1000, dst, 100);
            check(memcmp(dst, src, (size_t)n) == 0, "bcopy %d bytes: content", n);
            for (int i = n; i < 100; i++) {
                if (dst[i] != 0xee) {
                    check(0, "bcopy %d bytes wrote past the end at %d", n, i);
                    break;
                }
            }
        }
    }
    check(call(OFF_gcd, 48, 18, 0) == 6, "gcd(48, 18)");
    check(call(OFF_gcd, 17, 5, 0) == 1, "gcd(17, 5)");
    check(call(OFF_gcd, 0, 9, 0) == 9, "gcd(0, 9)");
    check(call(OFF_gcd, 9, 0, 0) == 9, "gcd(9, 0)");
    check(call(OFF_gcd, 1ull << 40, 1ull << 20, 0) == 1ull << 20, "gcd of powers of two");
    check(call(OFF_collatz, 1, 0, 0) == 0, "collatz(1)");
    check(call(OFF_collatz, 27, 0, 0) == 111, "collatz(27)");
    check(call(OFF_collatz, 97, 0, 0) == 118, "collatz(97)");
    {
        static const uint32_t in[] = {0x11223344u, 0x80000001u, 0xffu, 0, 0xdeadbeefu};

        for (size_t i = 0; i < 5; i++) {
            uint32_t x = in[i];
            uint32_t r = (x >> 24) | ((x >> 8) & 0xff00u) | ((x << 8) & 0xff0000u) | (x << 24);
            uint64_t got = call(OFF_rev32, 0xabcd00000000ull | x, 0, 0);

            check(got == sext32(r), "rev32(%#x): want %#llx, got %#llx", x,
                  (unsigned long long)sext32(r), (unsigned long long)got);
        }
    }
}

/* ---- hand-encoded instructions, for faults and special cases ---- */

static uint32_t enc_r(unsigned f7, unsigned rs2, unsigned rs1, unsigned f3, unsigned rd, unsigned opc)
{
    return (f7 << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | opc;
}

static uint32_t enc_i(int imm, unsigned rs1, unsigned f3, unsigned rd, unsigned opc)
{
    return ((uint32_t)imm << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | opc;
}

static uint32_t enc_s(int imm, unsigned rs2, unsigned rs1, unsigned f3)
{
    return (((uint32_t)imm >> 5) << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) |
           (((uint32_t)imm & 31) << 7) | 0x23;
}

static uint32_t enc_j(int off, unsigned rd)
{
    uint32_t u = (uint32_t)off;

    return (((u >> 20) & 1) << 31) | (((u >> 1) & 0x3ff) << 21) | (((u >> 11) & 1) << 20) |
           (((u >> 12) & 0xff) << 12) | (rd << 7) | 0x6f;
}

static uint32_t enc_b(int off, unsigned rs2, unsigned rs1, unsigned f3)
{
    uint32_t u = (uint32_t)off;

    return (((u >> 12) & 1) << 31) | (((u >> 5) & 0x3f) << 25) | (rs2 << 20) | (rs1 << 15) |
           (f3 << 12) | (((u >> 1) & 0xf) << 8) | (((u >> 11) & 1) << 7) | 0x63;
}

#define RET enc_i(0, 1, 0, 0, 0x67)          /* jalr x0, 0(ra) */
#define NOP enc_i(0, 0, 0, 0, 0x13)

/* Put the words at the start of memory and run them as a function. */
static enum rv_stop run_words(const uint32_t *w, size_t n)
{
    setup();
    memset(memory, 0, 64);
    rv_write(&s, BASE, w, n * 4);
    s.pc = BASE;
    s.x[1] = STOP;
    s.x[2] = BASE + MEMSZ - 64;
    return rv_run(&s);
}

static void expect_fault(const uint32_t *w, size_t n, enum rv_fault f, uint64_t pc, const char *what)
{
    enum rv_stop r = run_words(w, n);

    check(r == RV_FAULT && s.fault == f && s.fault_pc == pc,
          "%s: stop %d, fault %s at %#llx (want %s at %#llx)", what, (int)r, rv_fault_name(s.fault),
          (unsigned long long)s.fault_pc, rv_fault_name(f), (unsigned long long)pc);
}

static int test_ecall(struct rvsim *sim, void *user)
{
    int *calls = user;

    (*calls)++;
    if (sim->x[17] == 93) {
        return 1;
    }
    sim->x[10] = sim->x[10] + 1000;
    return 0;
}

static void test_special(void)
{
    /* a x0 that the caller left non-zero reads as zero once the run starts */
    {
        uint32_t w[] = {enc_r(0, 0, 0, 0, 10, 0x33), RET};

        setup();
        rv_write(&s, BASE, w, 8);
        s.pc = BASE;
        s.x[1] = STOP;
        s.x[0] = 123;
        s.x[10] = 55;
        check(rv_run(&s) == RV_RETURNED && s.x[10] == 0, "x0 is cleared when a run starts");
    }
    /* x0 stays zero */
    {
        uint32_t w[] = {enc_i(5, 0, 0, 0, 0x13), enc_r(0, 0, 0, 0, 10, 0x33), RET};

        check(run_words(w, 3) == RV_RETURNED && s.x[0] == 0 && s.x[10] == 0, "writes to x0 are ignored");
    }
    /* loads into x0 are also dropped, but still fault checks apply */
    {
        uint32_t w[] = {enc_i(0, 2, 3, 0, 0x03), enc_r(0, 0, 0, 0, 10, 0x33), RET}; /* ld x0, 0(sp) */

        check(run_words(w, 3) == RV_RETURNED && s.x[10] == 0, "ld into x0");
    }
    /* jal: link and target */
    {
        uint32_t w[] = {enc_j(12, 10), 0, 0, RET};

        check(run_words(w, 4) == RV_RETURNED && s.x[10] == BASE + 4, "jal links pc+4 and jumps");
    }
    /* jal backwards */
    {
        uint32_t w[] = {enc_j(8, 0), RET, enc_j(-4, 0)};

        check(run_words(w, 3) == RV_RETURNED, "jal backwards");
    }
    /* jalr clears the low bit of the target */
    {
        uint32_t w[] = {
            0x00000297u,                                  /* auipc t0, 0 */
            enc_i(13, 5, 0, 5, 0x13),                     /* addi t0, t0, 13 */
            enc_i(0, 5, 0, 10, 0x67),                     /* jalr a0, 0(t0) */
            RET
        };

        check(run_words(w, 4) == RV_RETURNED && s.x[10] == BASE + 12, "jalr clears bit 0; link is pc+4");
    }
    /* jalr uses the old rs1 when rd == rs1 */
    {
        uint32_t w[] = {0x00000297u, enc_i(12, 5, 0, 5, 0x13), enc_i(0, 5, 0, 5, 0x67), RET};

        check(run_words(w, 4) == RV_RETURNED && s.x[5] == BASE + 12, "jalr with rd == rs1");
    }
    /* branches not taken fall through; taken skip */
    {
        uint32_t w[] = {enc_i(1, 0, 0, 5, 0x13), enc_b(8, 0, 5, 1), 0 /* illegal: skipped */, RET}; /* bne t0, x0, +8 */

        check(run_words(w, 4) == RV_RETURNED, "taken branch skips");
    }
    {
        uint32_t w[] = {enc_i(1, 0, 0, 5, 0x13), enc_b(8, 0, 5, 0) /* beq t0, x0 */, RET, 0};

        check(run_words(w, 4) == RV_RETURNED, "untaken branch falls through");
    }
    /* misaligned control flow */
    {
        uint32_t w[] = {enc_j(2, 0)};

        expect_fault(w, 1, RVF_MISALIGNED, BASE, "jal to an odd halfword");
    }
    {
        uint32_t w[] = {enc_i(2, 0, 0, 5, 0x13), enc_i(0, 5, 0, 0, 0x67)}; /* addi t0,x0,2; jalr x0,0(t0) */

        expect_fault(w, 2, RVF_MISALIGNED, BASE + 4, "jalr to a misaligned target");
    }
    {
        uint32_t w[] = {enc_i(1, 0, 0, 5, 0x13), enc_b(6, 0, 5, 1)}; /* bne t0,x0,+6 */

        expect_fault(w, 2, RVF_MISALIGNED, BASE + 4, "taken branch to a misaligned target");
    }
    {
        setup();
        s.pc = BASE + 2;
        check(rv_run(&s) == RV_FAULT && s.fault == RVF_MISALIGNED && s.fault_pc == BASE + 2, "misaligned pc");
    }
    /* misaligned data accesses */
    {
        uint32_t w[] = {enc_i(1, 2, 2, 10, 0x03)}; /* lw a0, 1(sp) */

        expect_fault(w, 1, RVF_MISALIGNED, BASE, "lw at odd address");
        check(s.fault_addr == BASE + MEMSZ - 64 + 1, "fault_addr of misaligned lw");
    }
    {
        uint32_t w[] = {enc_i(2, 2, 3, 10, 0x03)}; /* ld a0, 2(sp) */

        expect_fault(w, 1, RVF_MISALIGNED, BASE, "ld at 2 mod 8");
    }
    {
        uint32_t w[] = {enc_i(1, 2, 1, 10, 0x03)}; /* lh a0, 1(sp) */

        expect_fault(w, 1, RVF_MISALIGNED, BASE, "lh at odd address");
    }
    {
        uint32_t w[] = {enc_s(4, 5, 2, 3)}; /* sd t0, 4(sp) */

        expect_fault(w, 1, RVF_MISALIGNED, BASE, "sd at 4 mod 8");
    }
    {
        uint32_t w[] = {enc_s(1, 5, 2, 1)}; /* sh t0, 1(sp) */

        expect_fault(w, 1, RVF_MISALIGNED, BASE, "sh at odd address");
    }
    {
        uint32_t w[] = {enc_i(1, 2, 0, 10, 0x03), RET}; /* lb a0, 1(sp): byte accesses never misalign */

        check(run_words(w, 2) == RV_RETURNED, "lb at odd address is fine");
    }
    /* accesses outside memory */
    {
        uint32_t w[] = {enc_i(0, 0, 3, 10, 0x03)}; /* ld a0, 0(x0) */

        expect_fault(w, 1, RVF_LOAD, BASE, "load from address 0");
        check(s.fault_addr == 0, "fault_addr 0");
    }
    {
        uint32_t w[] = {enc_i(0, 5, 0, 10, 0x03)}; /* lb a0, 0(t0) */

        setup();
        rv_write(&s, BASE, w, 4);
        s.pc = BASE;
        s.x[5] = BASE + MEMSZ;
        check(rv_run(&s) == RV_FAULT && s.fault == RVF_LOAD && s.fault_addr == BASE + MEMSZ, "lb just past the end");
    }
    {
        uint32_t w[] = {enc_i(0, 5, 0, 10, 0x03), RET};

        setup();
        rv_write(&s, BASE, w, 8);
        s.pc = BASE;
        s.x[1] = STOP;
        s.x[5] = BASE + MEMSZ - 1;
        check(rv_run(&s) == RV_RETURNED, "lb of the last byte");
    }
    {
        uint32_t w[] = {enc_i(0, 5, 3, 10, 0x03), RET}; /* ld a0, 0(t0) */

        setup();
        rv_write(&s, BASE, w, 8);
        s.pc = BASE;
        s.x[1] = STOP;
        s.x[5] = BASE + MEMSZ - 8;
        check(rv_run(&s) == RV_RETURNED, "ld of the last doubleword");
    }
    {
        uint32_t w[] = {enc_s(0, 6, 5, 3)}; /* sd t1, 0(t0) */

        setup();
        rv_write(&s, BASE, w, 4);
        s.pc = BASE;
        s.x[5] = BASE + MEMSZ;
        check(rv_run(&s) == RV_FAULT && s.fault == RVF_STORE && s.fault_addr == BASE + MEMSZ, "sd just past the end");
    }
    {
        uint32_t w[] = {enc_s(0, 6, 5, 0)}; /* sb t1, 0(t0) with t0 = -1: the sum wraps */

        setup();
        rv_write(&s, BASE, w, 4);
        s.pc = BASE;
        s.x[5] = ~(uint64_t)0;
        check(rv_run(&s) == RV_FAULT && s.fault == RVF_STORE, "store to address -1");
    }
    {
        uint32_t w[] = {enc_i(8, 5, 3, 10, 0x03)}; /* ld a0, 8(t0) with t0 = 2^64-8: wraps to 0 */

        setup();
        rv_write(&s, BASE, w, 4);
        s.pc = BASE;
        s.x[5] = ~(uint64_t)7;
        check(rv_run(&s) == RV_FAULT && s.fault == RVF_LOAD && s.fault_addr == 0, "address arithmetic wraps");
    }
    /* instruction fetch */
    {
        setup();
        s.pc = BASE + MEMSZ;
        check(rv_run(&s) == RV_FAULT && s.fault == RVF_FETCH, "fetch past the end");
        s.pc = BASE - 4;
        check(rv_run(&s) == RV_FAULT && s.fault == RVF_FETCH, "fetch before the start");
        s.pc = BASE + MEMSZ - 4;
        s.max_steps = 0;
        memset(memory + MEMSZ - 4, 0, 4);
        check(rv_run(&s) == RV_FAULT && s.fault == RVF_ILLEGAL, "fetch of the last word is allowed (it is illegal code)");
    }
    /* illegal instructions */
    {
        uint32_t w0[] = {0};
        uint32_t w1[] = {0xffffffffu};
        uint32_t w2[] = {0x0000302fu};                          /* an atomic */
        uint32_t w3[] = {enc_i(0x300, 0, 1, 5, 0x73)};          /* csrrw */
        uint32_t w4[] = {0x00000001u};                          /* c.nop: compressed code */
        uint32_t w5[] = {enc_i(0x40 << 5 | 1, 5, 1, 5, 0x13)};  /* slli with a stray high bit */
        uint32_t w6[] = {enc_r(0x10, 6, 5, 0, 5, 0x33)};        /* add with a bad funct7 */
        uint32_t w7[] = {enc_r(0x20, 6, 5, 1, 5, 0x33)};        /* "sub" with sll's funct3 */
        uint32_t w8[] = {enc_i(0, 5, 1, 5, 0x67)};              /* jalr with funct3 1 */
        uint32_t w9[] = {enc_b(8, 6, 5, 2)};                    /* branch funct3 2 */
        uint32_t w10[] = {enc_i(0, 5, 7, 5, 0x03)};             /* load funct3 7 */
        uint32_t w11[] = {enc_s(0, 5, 5, 4)};                   /* store funct3 4 */
        uint32_t w12[] = {enc_r(1, 6, 5, 1, 5, 0x3b)};          /* mulw-space with funct3 1 */
        uint32_t w13[] = {enc_r(0x20, 6, 5, 0, 5, 0x3b) ^ (1u << 12)}; /* subw with funct3 1 */
        uint32_t w14[] = {enc_i(0x400 | 1, 5, 1, 5, 0x1b)};     /* slliw with a bad funct7 */
        uint32_t w15[] = {0x00200073u};                         /* uret-ish SYSTEM encoding */

        expect_fault(w0, 1, RVF_ILLEGAL, BASE, "all zero word");
        expect_fault(w1, 1, RVF_ILLEGAL, BASE, "all ones word");
        expect_fault(w2, 1, RVF_ILLEGAL, BASE, "atomic opcode");
        expect_fault(w3, 1, RVF_ILLEGAL, BASE, "csrrw");
        expect_fault(w4, 1, RVF_ILLEGAL, BASE, "compressed instruction");
        expect_fault(w5, 1, RVF_ILLEGAL, BASE, "slli with a stray high bit");
        expect_fault(w6, 1, RVF_ILLEGAL, BASE, "bad funct7 on add");
        expect_fault(w7, 1, RVF_ILLEGAL, BASE, "funct7 0x20 with funct3 1");
        expect_fault(w8, 1, RVF_ILLEGAL, BASE, "jalr funct3 1");
        expect_fault(w9, 1, RVF_ILLEGAL, BASE, "branch funct3 2");
        expect_fault(w10, 1, RVF_ILLEGAL, BASE, "load funct3 7");
        expect_fault(w11, 1, RVF_ILLEGAL, BASE, "store funct3 4");
        expect_fault(w12, 1, RVF_ILLEGAL, BASE, "OP-32 multiply space with funct3 1");
        expect_fault(w13, 1, RVF_ILLEGAL, BASE, "subw with funct3 1");
        expect_fault(w14, 1, RVF_ILLEGAL, BASE, "slliw with a bad funct7");
        expect_fault(w15, 1, RVF_ILLEGAL, BASE, "SYSTEM instruction that is not ecall or ebreak");
    }
    /* ebreak and ecall */
    {
        uint32_t w[] = {NOP, 0x00100073u};

        expect_fault(w, 2, RVF_EBREAK, BASE + 4, "ebreak");
    }
    {
        uint32_t w[] = {NOP, 0x00000073u};

        expect_fault(w, 2, RVF_ECALL, BASE + 4, "ecall without a handler");
    }
    {
        /* li a7, 5; ecall (handler adds 1000 to a0); li a7, 93; ecall (handler stops) */
        uint32_t w[] = {enc_i(7, 0, 0, 10, 0x13), enc_i(5, 0, 0, 17, 0x13), 0x00000073u,
                        enc_i(93, 0, 0, 17, 0x13), 0x00000073u, 0};
        int calls = 0;
        enum rv_stop r;

        setup();
        rv_write(&s, BASE, w, sizeof w);
        s.pc = BASE;
        s.ecall = test_ecall;
        s.ecall_user = &calls;
        r = rv_run(&s);
        check(r == RV_EXITED && calls == 2 && s.x[10] == 1007, "ecall handler: stop %d, %d calls, a0 %llu", (int)r,
              calls, (unsigned long long)s.x[10]);
        check(s.pc == BASE + 20, "pc is after the ecall when the handler runs");
        check(s.steps == 5, "ecall counts as a step: %llu", (unsigned long long)s.steps);
    }
    /* the step limit */
    {
        uint32_t w[] = {enc_j(0, 0)};

        setup();
        rv_write(&s, BASE, w, 4);
        s.pc = BASE;
        s.max_steps = 1000;
        check(rv_run(&s) == RV_LIMIT && s.steps == 1000, "step limit: %llu", (unsigned long long)s.steps);
        s.max_steps = 1500;
        check(rv_run(&s) == RV_LIMIT && s.steps == 1500, "step limit can be raised");
    }
    /* stop_pc: a return to the magic address ends the run, with the instruction not executed */
    {
        uint32_t w[] = {NOP, RET};

        check(run_words(w, 2) == RV_RETURNED && s.pc == STOP && s.steps == 2, "return to stop_pc");
    }
    /* fence is a no-op */
    {
        uint32_t w[] = {0x0ff0000fu, 0x0000100fu, RET};
        uint32_t bad_fence[] = {0x0000200fu};

        check(run_words(w, 3) == RV_RETURNED, "fence and fence.i");
        expect_fault(bad_fence, 1, RVF_ILLEGAL, BASE, "fence with funct3 2");
    }
    /* jalr with a negative offset: t0 = BASE + 16; jalr x0, -4(t0) lands on the RET at BASE + 12 */
    {
        uint32_t w[] = {0x00000297u, enc_i(16, 5, 0, 5, 0x13), enc_i(-4, 5, 0, 0, 0x67), RET};

        check(run_words(w, 4) == RV_RETURNED, "jalr with a negative offset");
    }
    /* rv_read and rv_write bounds */
    {
        uint8_t b[16] = {0};

        setup();
        check(rv_write(&s, BASE + MEMSZ - 16, b, 16) == 0, "write ending at the last byte");
        check(rv_write(&s, BASE + MEMSZ - 15, b, 16) == -1, "write one byte too far");
        check(rv_write(&s, BASE - 1, b, 1) == -1, "write before the start");
        check(rv_write(&s, ~(uint64_t)0, b, 2) == -1, "write at the top of the address space");
        check(rv_read(&s, BASE + MEMSZ, b, 0) == 0, "empty read at the end");
        check(rv_read(&s, BASE + MEMSZ, b, 1) == -1, "read at the end");
        check(rv_read(&s, BASE, b, MEMSZ + 1) == -1, "read longer than memory");
    }
    /* a run clears the old fault */
    {
        uint32_t w[] = {0};

        expect_fault(w, 1, RVF_ILLEGAL, BASE, "first");
        {
            uint32_t ok = RET;

            rv_write(&s, BASE, &ok, 4); /* no setup(): the old fault is still recorded */
            s.pc = BASE;
            s.x[1] = STOP;
            check(rv_run(&s) == RV_RETURNED && s.fault == RVF_NONE, "fault cleared on the next run");
        }
    }
    /* W-form shifts use only the low 5 bits of the count in registers, and
     * 32-bit results are sign-extended */
    {
        uint32_t w[] = {enc_r(0, 11, 10, 1, 10, 0x3b), RET}; /* sllw a0, a0, a1 */

        setup();
        rv_write(&s, BASE, w, 8);
        s.pc = BASE;
        s.x[1] = STOP;
        s.x[10] = 1;
        s.x[11] = 63; /* counts as 31 */
        rv_run(&s);
        check(s.x[10] == 0xffffffff80000000ull, "sllw 1 << 63 is 1 << 31, sign-extended: %#llx",
              (unsigned long long)s.x[10]);
    }
    /* register 31 and the highest registers work as sources and destinations */
    {
        uint32_t w[] = {enc_i(77, 0, 0, 31, 0x13), enc_i(1, 31, 0, 30, 0x13), enc_r(0, 30, 31, 0, 10, 0x33), RET};

        check(run_words(w, 4) == RV_RETURNED && s.x[10] == 77 + 78, "x30 and x31");
    }
}

int main(void)
{
    setup();
    test_alu();
    test_branches();
    test_memory_ops();
    test_constants();
    test_programs();
    test_special();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
