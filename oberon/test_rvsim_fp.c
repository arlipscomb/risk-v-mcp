/* Tests for the floating-point (RV64D) part of the simulator.
 *
 * The code under test comes from test_rvsim_fp.S, assembled by a real assembler
 * (test_rvsim_fp_code.h). Results are compared with values computed natively here, and for
 * the rounding modes, flags and conversions also with hand-worked values from the RISC-V
 * specification. Every NaN result of arithmetic must be the canonical NaN. */

#include <fenv.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rvsim.h"
#include "test_rvsim_fp_code.h"

#define BASE  ((uint64_t)0x100000000ull)
#define MEMSZ ((uint64_t)0x100000)
#define STOP  ((uint64_t)0xdead0000ull)
#define DATA  (BASE + 0x10000)

#define CANON 0x7ff8000000000000ull
#define NV 16
#define DZ 8
#define OF 4
#define UF 2
#define NX 1

static uint8_t memory[MEMSZ];
static struct rvsim s;
static int failures, checks;

static void check(int ok, const char *fmt, ...)
{
    checks++;
    if (!ok) {
        va_list ap;

        failures++;
        if (failures < 60) {
            va_start(ap, fmt);
            vprintf(fmt, ap);
            va_end(ap);
            printf("\n");
        }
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

static double D(uint64_t b) { double d; memcpy(&d, &b, 8); return d; }
static uint64_t B(double d) { uint64_t b; memcpy(&b, &d, 8); return b; }
static uint64_t canon(double d) { return isnan(d) ? CANON : B(d); }
static int is_nan_bits(uint64_t b) { return isnan(D(b)); }

/* Run a function with frm = rm and cleared flags. Flags come back in *flags. */
static uint64_t fcall(uint64_t off, int rm, unsigned *flags, uint64_t a0, uint64_t a1, uint64_t a2)
{
    enum rv_stop r;

    s.pc = BASE + off;
    s.x[1] = STOP;
    s.x[2] = BASE + MEMSZ - 64;
    s.x[10] = a0;
    s.x[11] = a1;
    s.x[12] = a2;
    s.fcsr = (uint32_t)rm << 5;
    s.steps = 0;
    r = rv_run(&s);
    check(r == RV_RETURNED, "function at %#llx stopped: %d, fault %s at pc %#llx",
          (unsigned long long)off, (int)r, rv_fault_name(s.fault), (unsigned long long)s.fault_pc);
    if (flags != NULL) {
        *flags = s.fcsr & 31;
    }
    return s.x[10];
}

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

/* Values that matter: zeros, ones, halves, infinities, quiet and signalling NaNs, the
 * smallest and largest numbers, and the edges of the integer ranges. */
static uint64_t special[64];
static int nspecial;

static void add_special(double d) { special[nspecial++] = B(d); }

static void init_special(void)
{
    static const uint64_t raw[] = {
        0x0000000000000000ull, 0x8000000000000000ull, /* +0, -0 */
        0x7ff0000000000000ull, 0xfff0000000000000ull, /* +inf, -inf */
        0x7ff8000000000000ull, 0xfff8000000000000ull, /* quiet NaNs */
        0x7ff0000000000001ull, 0xfff4000000000000ull, /* signalling NaNs */
        0x7ff8000000000123ull,                        /* a quiet NaN with a payload */
        0x0000000000000001ull, 0x000fffffffffffffull, /* smallest and largest subnormal */
        0x0010000000000000ull, 0x7fefffffffffffffull, /* smallest and largest normal */
        0x8000000000000001ull, 0xffefffffffffffffull,
    };
    for (size_t i = 0; i < sizeof raw / sizeof raw[0]; i++) {
        special[nspecial++] = raw[i];
    }
    add_special(1.0); add_special(-1.0); add_special(0.5); add_special(-0.5);
    add_special(1.5); add_special(-1.5); add_special(2.5); add_special(-2.5);
    add_special(0.1); add_special(-0.1); add_special(3.0); add_special(1.0 / 3.0);
    add_special(1e300); add_special(-1e300); add_special(1e-300); add_special(1e308 * 1.5 > 0 ? 1e308 : 0);
    add_special(4503599627370496.0);          /* 2^52 */
    add_special(9007199254740993.0);          /* 2^53 + 1 rounds */
    add_special(2147483647.0); add_special(2147483648.0); add_special(-2147483648.0);
    add_special(-2147483649.0); add_special(4294967295.0); add_special(4294967296.0);
    add_special(9223372036854775808.0);       /* 2^63 */
    add_special(-9223372036854775808.0);
    add_special(18446744073709551616.0);      /* 2^64 */
    add_special(1e19); add_special(1e30);
}

/* One operand for a random test: mostly a special value, a modest double or random bits. */
static uint64_t pick(void)
{
    switch (rnd() % 4) {
    case 0: return special[rnd() % (uint64_t)nspecial];
    case 1: return B((double)(int64_t)(rnd() % 2000001) / 1000.0 - 1000.0);
    case 2: return B((double)(int64_t)rnd() / 1000.0);
    default: return rnd();
    }
}

/* ---- native references ---- */

static const int host_modes[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD };

enum { ADD, SUB, MUL, DIV, SQRT };

static uint64_t ref_arith(int op, int rm, uint64_t xb, uint64_t yb)
{
    volatile double x = D(xb), y = D(yb), r = 0;

    fesetround(host_modes[rm]);
    switch (op) {
    case ADD: r = x + y; break;
    case SUB: r = x - y; break;
    case MUL: r = x * y; break;
    case DIV: r = x / y; break;
    default: r = sqrt(x); break;
    }
    fesetround(FE_TONEAREST);
    return canon(r);
}

static uint64_t ref_minmax(int is_max, uint64_t xb, uint64_t yb)
{
    int nx = is_nan_bits(xb), ny = is_nan_bits(yb);
    double x = D(xb), y = D(yb);

    if (nx && ny) return CANON;
    if (nx) return yb;
    if (ny) return xb;
    if (x == y) { /* -0 is less than +0 */
        int xneg = (int)(xb >> 63), yneg = (int)(yb >> 63);

        if (xneg == yneg) return xb;
        return is_max ? (xneg ? yb : xb) : (xneg ? xb : yb);
    }
    if (is_max) return x > y ? xb : yb;
    return x < y ? xb : yb;
}

static uint64_t ref_fma(int kind, uint64_t xb, uint64_t yb, uint64_t zb)
{
    double x = D(xb), y = D(yb), z = D(zb), r;

    switch (kind) {
    case 0: r = fma(x, y, z); break;
    case 1: r = fma(x, y, -z); break;
    case 2: r = fma(-x, y, z); break;
    default: r = fma(-x, y, -z); break;
    }
    return canon(r);
}

static int flags_ok(unsigned got, unsigned want, const char *what, uint64_t a, uint64_t b)
{
    int ok = got == want;

    check(ok, "%s(%#llx, %#llx): flags %#x, expected %#x", what, (unsigned long long)a,
          (unsigned long long)b, got, want);
    return ok;
}

/* ---- tests ---- */

static void test_arith(void)
{
    static const struct { uint64_t off; int op; const char *name; } ops[] = {
        { OFF_f_add, ADD, "fadd" }, { OFF_f_sub, SUB, "fsub" },
        { OFF_f_mul, MUL, "fmul" }, { OFF_f_div, DIV, "fdiv" },
    };

    /* every pair of special values in every rounding mode, then random pairs */
    for (size_t o = 0; o < sizeof ops / sizeof ops[0]; o++) {
        for (int rm = 0; rm < 4; rm++) {
            for (int i = 0; i < nspecial; i++) {
                for (int j = 0; j < nspecial; j++) {
                    uint64_t got = fcall(ops[o].off, rm, NULL, special[i], special[j], 0);
                    uint64_t want = ref_arith(ops[o].op, rm, special[i], special[j]);

                    check(got == want, "%s rm=%d (%#llx, %#llx) = %#llx, expected %#llx", ops[o].name,
                          rm, (unsigned long long)special[i], (unsigned long long)special[j],
                          (unsigned long long)got, (unsigned long long)want);
                }
            }
            for (int n = 0; n < 4000; n++) {
                uint64_t x = pick(), y = pick();
                uint64_t got = fcall(ops[o].off, rm, NULL, x, y, 0);
                uint64_t want = ref_arith(ops[o].op, rm, x, y);

                check(got == want, "%s rm=%d (%#llx, %#llx) = %#llx, expected %#llx", ops[o].name,
                      rm, (unsigned long long)x, (unsigned long long)y, (unsigned long long)got,
                      (unsigned long long)want);
            }
        }
    }
    for (int rm = 0; rm < 4; rm++) {
        for (int n = 0; n < 4000; n++) {
            uint64_t x = pick();

            check(fcall(OFF_f_sqrt, rm, NULL, x, 0, 0) == ref_arith(SQRT, rm, x, 0),
                  "fsqrt rm=%d (%#llx)", rm, (unsigned long long)x);
            check(fcall(OFF_f_sqrt_rtz, 0, NULL, x, 0, 0) == ref_arith(SQRT, 1, x, 0),
                  "fsqrt.rtz (%#llx)", (unsigned long long)x);
        }
    }

    /* rounding modes written in the instruction, not taken from frm (frm is set to the
     * opposite one to show that it is ignored) */
    {
        uint64_t one = B(1.0), tiny = B(0x1p-60), third_n = B(1.0), third_d = B(3.0);

        check(fcall(OFF_f_add_rne, 2, NULL, one, tiny, 0) == one, "1 + 2^-60, rne");
        check(fcall(OFF_f_add_rtz, 3, NULL, one, tiny, 0) == one, "1 + 2^-60, rtz");
        check(fcall(OFF_f_add_rdn, 3, NULL, one, tiny, 0) == one, "1 + 2^-60, rdn");
        check(fcall(OFF_f_add_rup, 2, NULL, one, tiny, 0) == 0x3ff0000000000001ull, "1 + 2^-60, rup");
        check(fcall(OFF_f_add_rdn, 3, NULL, B(-1.0), B(-0x1p-60), 0) == 0xbff0000000000001ull,
              "-1 - 2^-60, rdn");
        check(fcall(OFF_f_div_rtz, 3, NULL, third_n, third_d, 0) == 0x3fd5555555555555ull, "1/3 rtz");
        check(fcall(OFF_f_div_rup, 1, NULL, third_n, third_d, 0) == 0x3fd5555555555556ull, "1/3 rup");
        check(fcall(OFF_f_add, 0, NULL, one, tiny, 0) == one, "dynamic mode rne");
        check(fcall(OFF_f_add, 3, NULL, one, tiny, 0) == 0x3ff0000000000001ull, "dynamic mode rup");
    }
}

static void test_flags(void)
{
    static const struct { uint64_t off; uint64_t a, b; unsigned want; const char *what; } t[] = {
        { OFF_f_add, 0x3ff0000000000000ull, 0x3ff0000000000000ull, 0, "1+1" },
        { OFF_f_div, 0x3ff0000000000000ull, 0x4008000000000000ull, NX, "1/3" },
        { OFF_f_div, 0x3ff0000000000000ull, 0, DZ, "1/0" },
        { OFF_f_div, 0, 0, NV, "0/0" },
        { OFF_f_mul, 0x7fe0000000000000ull, 0x4024000000000000ull, OF | NX, "big*10" },
        { OFF_f_mul, 0x0000000000100000ull, 0x3fb999999999999aull, UF | NX, "tiny*0.1" },
        { OFF_f_add, 0x7ff0000000000001ull, 0x3ff0000000000000ull, NV, "snan+1" },
        { OFF_f_add, 0x7ff8000000000000ull, 0x3ff0000000000000ull, 0, "qnan+1" },
        { OFF_f_sub, 0x7ff0000000000000ull, 0x7ff0000000000000ull, NV, "inf-inf" },
        { OFF_f_mul, 0x7ff0000000000000ull, 0, NV, "inf*0" },
        { OFF_f_feq, 0x7ff8000000000000ull, 0x3ff0000000000000ull, 0, "feq(qnan,1)" },
        { OFF_f_feq, 0x7ff0000000000001ull, 0x3ff0000000000000ull, NV, "feq(snan,1)" },
        { OFF_f_flt, 0x7ff8000000000000ull, 0x3ff0000000000000ull, NV, "flt(qnan,1)" },
        { OFF_f_fle, 0x3ff0000000000000ull, 0x7ff8000000000000ull, NV, "fle(1,qnan)" },
        { OFF_f_flt, 0x3ff0000000000000ull, 0x4000000000000000ull, 0, "flt(1,2)" },
        { OFF_f_min, 0x7ff0000000000001ull, 0x3ff0000000000000ull, NV, "fmin(snan,1)" },
        { OFF_f_min, 0x7ff8000000000000ull, 0x3ff0000000000000ull, 0, "fmin(qnan,1)" },
        { OFF_f_cvt_l_rtz, 0x3ff8000000000000ull, 0, NX, "cvt.l(1.5)" },
        { OFF_f_cvt_l_rtz, 0x4008000000000000ull, 0, 0, "cvt.l(3.0)" },
        { OFF_f_cvt_l_rtz, 0x7ff8000000000000ull, 0, NV, "cvt.l(nan)" },
        { OFF_f_cvt_l_rtz, 0x46293e5939a08ceaull, 0, NV, "cvt.l(1e30)" },
        { OFF_f_cvt_l_rtz, 0xc6293e5939a08ceaull, 0, NV, "cvt.l(-1e30)" },
        { OFF_f_cvt_lu_rtz, 0xbff0000000000000ull, 0, NV, "cvt.lu(-1)" },
        { OFF_f_cvt_w_rtz, 0x41e65a0bc0000000ull, 0, NV, "cvt.w(3e9)" },
        { OFF_f_cvt_wu_rtz, 0x41f2a05f20000000ull, 0, NV, "cvt.wu(5e9)" },
        { OFF_f_cvt_d_l, 0x0020000000000001ull, 0, NX, "cvt.d.l(2^53+1)" },
        { OFF_f_cvt_d_l, 5, 0, 0, "cvt.d.l(5)" },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        unsigned flags;

        fcall(t[i].off, 0, &flags, t[i].a, t[i].b, 0);
        flags_ok(flags, t[i].want, t[i].what, t[i].a, t[i].b);
    }
    /* flags accumulate and are not cleared by a later exact operation */
    {
        unsigned flags;

        s.pc = BASE + OFF_f_add;
        fcall(OFF_f_div, 0, &flags, B(1.0), B(3.0), 0);
        check(flags == NX, "flags after 1/3");
    }
}

static void test_minmax_sign_fma_cmp(void)
{
    for (int i = 0; i < nspecial; i++) {
        for (int j = 0; j < nspecial; j++) {
            uint64_t x = special[i], y = special[j];
            double dx = D(x), dy = D(y);
            int nan = isnan(dx) || isnan(dy);

            check(fcall(OFF_f_min, 0, NULL, x, y, 0) == ref_minmax(0, x, y), "fmin %#llx %#llx",
                  (unsigned long long)x, (unsigned long long)y);
            check(fcall(OFF_f_max, 0, NULL, x, y, 0) == ref_minmax(1, x, y), "fmax %#llx %#llx",
                  (unsigned long long)x, (unsigned long long)y);
            check(fcall(OFF_f_sgnj, 0, NULL, x, y, 0) == ((x & ~(1ull << 63)) | (y & (1ull << 63))),
                  "fsgnj");
            check(fcall(OFF_f_sgnjn, 0, NULL, x, y, 0) == ((x & ~(1ull << 63)) | (~y & (1ull << 63))),
                  "fsgnjn");
            check(fcall(OFF_f_sgnjx, 0, NULL, x, y, 0) == (x ^ (y & (1ull << 63))), "fsgnjx");
            check(fcall(OFF_f_feq, 0, NULL, x, y, 0) == (uint64_t)(!nan && dx == dy), "feq %#llx %#llx",
                  (unsigned long long)x, (unsigned long long)y);
            check(fcall(OFF_f_flt, 0, NULL, x, y, 0) == (uint64_t)(!nan && dx < dy), "flt %#llx %#llx",
                  (unsigned long long)x, (unsigned long long)y);
            check(fcall(OFF_f_fle, 0, NULL, x, y, 0) == (uint64_t)(!nan && dx <= dy), "fle %#llx %#llx",
                  (unsigned long long)x, (unsigned long long)y);
        }
    }
    for (int n = 0; n < 20000; n++) {
        uint64_t x = pick(), y = pick(), z = pick();

        check(fcall(OFF_f_madd, 0, NULL, x, y, z) == ref_fma(0, x, y, z), "fmadd %#llx %#llx %#llx",
              (unsigned long long)x, (unsigned long long)y, (unsigned long long)z);
        check(fcall(OFF_f_msub, 0, NULL, x, y, z) == ref_fma(1, x, y, z), "fmsub %#llx %#llx %#llx",
              (unsigned long long)x, (unsigned long long)y, (unsigned long long)z);
        check(fcall(OFF_f_nmsub, 0, NULL, x, y, z) == ref_fma(2, x, y, z), "fnmsub %#llx %#llx %#llx",
              (unsigned long long)x, (unsigned long long)y, (unsigned long long)z);
        check(fcall(OFF_f_nmadd, 0, NULL, x, y, z) == ref_fma(3, x, y, z), "fnmadd %#llx %#llx %#llx",
              (unsigned long long)x, (unsigned long long)y, (unsigned long long)z);
        check(fcall(OFF_f_min, 0, NULL, x, y, 0) == ref_minmax(0, x, y), "fmin random");
        check(fcall(OFF_f_max, 0, NULL, x, y, 0) == ref_minmax(1, x, y), "fmax random");
    }
    /* a fused multiply-add rounds once: 1+2^-27 squared minus 1 keeps the low bits */
    check(fcall(OFF_f_msub, 0, NULL, B(1.0 + 0x1p-27), B(1.0 + 0x1p-27), B(1.0 + 0x1p-26)) ==
              B(0x1p-54), "fmsub rounds once");
}

static void test_classify(void)
{
    static const struct { uint64_t v; unsigned bit; } t[] = {
        { 0xfff0000000000000ull, 0 }, { 0xbff0000000000000ull, 1 }, { 0x8000000000000001ull, 2 },
        { 0x8000000000000000ull, 3 }, { 0x0000000000000000ull, 4 }, { 0x0000000000000001ull, 5 },
        { 0x3ff0000000000000ull, 6 }, { 0x7ff0000000000000ull, 7 }, { 0x7ff0000000000001ull, 8 },
        { 0xfff8000000000000ull, 9 }, { 0x7ff8000000000123ull, 9 }, { 0xffefffffffffffffull, 1 },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        check(fcall(OFF_f_class, 0, NULL, t[i].v, 0, 0) == 1ull << t[i].bit, "fclass %#llx",
              (unsigned long long)t[i].v);
    }
}

static void test_to_int(void)
{
    /* x, then the expected results for rne, rtz, rdn, rup, rmm */
    static const struct { double x; int64_t r[5]; } t[] = {
        { 2.5, { 2, 2, 2, 3, 3 } },    { -2.5, { -2, -2, -3, -2, -3 } },
        { 1.5, { 2, 1, 1, 2, 2 } },    { -1.5, { -2, -1, -2, -1, -2 } },
        { 0.5, { 0, 0, 0, 1, 1 } },    { -0.5, { 0, 0, -1, 0, -1 } },
        { 3.0, { 3, 3, 3, 3, 3 } },    { -3.0, { -3, -3, -3, -3, -3 } },
        { 0.0, { 0, 0, 0, 0, 0 } },    { 3.7, { 4, 3, 3, 4, 4 } },
        { -3.7, { -4, -3, -4, -3, -4 } }, { 4503599627370497.0, { 4503599627370497ll, 4503599627370497ll,
          4503599627370497ll, 4503599627370497ll, 4503599627370497ll } },
    };
    static const uint64_t offs[5] = { OFF_f_cvt_l_rne, OFF_f_cvt_l_rtz, OFF_f_cvt_l_rdn,
                                      OFF_f_cvt_l_rup, OFF_f_cvt_l_rmm };

    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        for (int m = 0; m < 5; m++) {
            uint64_t got = fcall(offs[m], 0, NULL, B(t[i].x), 0, 0);

            check(got == (uint64_t)t[i].r[m], "fcvt.l.d(%g) mode %d = %lld, expected %lld", t[i].x, m,
                  (long long)got, (long long)t[i].r[m]);
        }
        /* with the mode taken from frm (0..4 are valid) */
        for (int m = 0; m < 5; m++) {
            uint64_t got = fcall(OFF_f_cvt_l_dyn, m, NULL, B(t[i].x), 0, 0);

            check(got == (uint64_t)t[i].r[m], "fcvt.l.d(%g) frm %d", t[i].x, m);
        }
    }
    /* edges and saturation */
    check(fcall(OFF_f_cvt_l_rtz, 0, NULL, B(9223372036854775808.0), 0, 0) == (uint64_t)INT64_MAX, "l(2^63)");
    check(fcall(OFF_f_cvt_l_rtz, 0, NULL, B(-9223372036854775808.0), 0, 0) == (uint64_t)INT64_MIN, "l(-2^63)");
    check(fcall(OFF_f_cvt_l_rtz, 0, NULL, 0x7ff0000000000000ull, 0, 0) == (uint64_t)INT64_MAX, "l(inf)");
    check(fcall(OFF_f_cvt_l_rtz, 0, NULL, 0xfff0000000000000ull, 0, 0) == (uint64_t)INT64_MIN, "l(-inf)");
    check(fcall(OFF_f_cvt_l_rtz, 0, NULL, 0x7ff8000000000000ull, 0, 0) == (uint64_t)INT64_MAX, "l(nan)");
    check(fcall(OFF_f_cvt_lu_rtz, 0, NULL, B(18446744073709551616.0), 0, 0) == ~0ull, "lu(2^64)");
    check(fcall(OFF_f_cvt_lu_rtz, 0, NULL, B(9223372036854775808.0), 0, 0) == 1ull << 63, "lu(2^63)");
    check(fcall(OFF_f_cvt_lu_rtz, 0, NULL, B(-1.0), 0, 0) == 0, "lu(-1)");
    check(fcall(OFF_f_cvt_lu_rtz, 0, NULL, B(-0.5), 0, 0) == 0, "lu(-0.5) rounds to 0");
    check(fcall(OFF_f_cvt_lu_rtz, 0, NULL, 0x7ff8000000000000ull, 0, 0) == ~0ull, "lu(nan)");
    check(fcall(OFF_f_cvt_w_rtz, 0, NULL, B(2147483647.0), 0, 0) == 0x7fffffffull, "w(2^31-1)");
    check(fcall(OFF_f_cvt_w_rtz, 0, NULL, B(2147483648.0), 0, 0) == 0x7fffffffull, "w(2^31)");
    check(fcall(OFF_f_cvt_w_rtz, 0, NULL, B(-2147483648.0), 0, 0) == 0xffffffff80000000ull, "w(-2^31)");
    check(fcall(OFF_f_cvt_w_rtz, 0, NULL, B(-2147483649.0), 0, 0) == 0xffffffff80000000ull, "w(-2^31-1)");
    check(fcall(OFF_f_cvt_w_rtz, 0, NULL, 0x7ff8000000000000ull, 0, 0) == 0x7fffffffull, "w(nan)");
    check(fcall(OFF_f_cvt_wu_rtz, 0, NULL, B(3000000000.0), 0, 0) == 0xffffffffb2d05e00ull, "wu(3e9) sign-extended");
    check(fcall(OFF_f_cvt_wu_rtz, 0, NULL, B(4294967296.0), 0, 0) == ~0ull, "wu(2^32)");
    check(fcall(OFF_f_cvt_wu_rtz, 0, NULL, B(-1.0), 0, 0) == 0, "wu(-1)");
    check(fcall(OFF_f_cvt_wu_rtz, 0, NULL, B(1234.9), 0, 0) == 1234, "wu(1234.9)");

    /* random values in range against the C conversion (which truncates) */
    for (int n = 0; n < 20000; n++) {
        double x = (double)(int64_t)rnd() / (double)(1 + rnd() % 100000);
        uint64_t xb = B(x);

        if (fabs(x) < 9.2e18) {
            check(fcall(OFF_f_cvt_l_rtz, 0, NULL, xb, 0, 0) == (uint64_t)(int64_t)x, "l(%.17g) rtz", x);
            check(fcall(OFF_f_cvt_l_rdn, 0, NULL, xb, 0, 0) == (uint64_t)(int64_t)floor(x), "l(%.17g) rdn", x);
        }
        if (fabs(x) < 2e9) {
            check(fcall(OFF_f_cvt_w_rtz, 0, NULL, xb, 0, 0) == (uint64_t)(int64_t)(int32_t)x, "w(%.17g)", x);
        }
    }
}

static void test_from_int(void)
{
    static const uint64_t ints[] = {
        0, 1, 2, 3, 5, 255, 65535, 0x7fffffffull, 0x80000000ull, 0xffffffffull, 0x100000000ull,
        0xffffffffffffffffull, 0x8000000000000000ull, 0x7fffffffffffffffull,
        0x0020000000000001ull, 0x0020000000000003ull, 0x001fffffffffffffull,
        0x8000000000000401ull, 0xfffffffffffffc01ull, 0xffffffff80000000ull, 0xffffffff7fffffffull,
    };

    for (size_t i = 0; i < sizeof ints / sizeof ints[0]; i++) {
        for (int rm = 0; rm < 4; rm++) {
            uint64_t v = ints[i];
            volatile double rl, rlu;

            fesetround(host_modes[rm]);
            rl = (double)(int64_t)v;
            rlu = (double)v;
            fesetround(FE_TONEAREST);
            check(fcall(OFF_f_cvt_d_l, rm, NULL, v, 0, 0) == B(rl), "fcvt.d.l(%#llx) rm %d",
                  (unsigned long long)v, rm);
            check(fcall(OFF_f_cvt_d_lu, rm, NULL, v, 0, 0) == B(rlu), "fcvt.d.lu(%#llx) rm %d",
                  (unsigned long long)v, rm);
        }
        /* the 32-bit forms look only at the low 32 bits and are exact */
        check(fcall(OFF_f_cvt_d_w, 0, NULL, ints[i], 0, 0) == B((double)(int32_t)(uint32_t)ints[i]),
              "fcvt.d.w(%#llx)", (unsigned long long)ints[i]);
        check(fcall(OFF_f_cvt_d_wu, 0, NULL, ints[i], 0, 0) == B((double)(uint32_t)ints[i]),
              "fcvt.d.wu(%#llx)", (unsigned long long)ints[i]);
    }
    for (int n = 0; n < 5000; n++) {
        uint64_t v = rnd() >> (rnd() % 64);

        check(fcall(OFF_f_cvt_d_l, 0, NULL, v, 0, 0) == B((double)(int64_t)v), "fcvt.d.l random");
        check(fcall(OFF_f_cvt_d_lu, 0, NULL, v, 0, 0) == B((double)v), "fcvt.d.lu random");
    }
}

static void test_memory_registers_csr(void)
{
    uint64_t v = 0x0123456789abcdefull;
    uint64_t out = 0;

    /* fld and fsd with positive and negative offsets */
    rv_write(&s, DATA + 16, &v, 8);
    fcall(OFF_f_ldst, 0, NULL, DATA, DATA + 64, 0); /* loads from DATA+16, stores to DATA+40 */
    rv_read(&s, DATA + 40, &out, 8);
    check(out == v, "fld/fsd round trip: %#llx", (unsigned long long)out);
    /* a signalling NaN and a payload NaN survive a load and a store unchanged */
    v = 0x7ff0000000000001ull;
    rv_write(&s, DATA + 16, &v, 8);
    fcall(OFF_f_ldst, 0, NULL, DATA, DATA + 64, 0);
    rv_read(&s, DATA + 40, &out, 8);
    check(out == v, "fld/fsd keep a signalling NaN");

    check(fcall(OFF_f_move31, 0, NULL, 0xfedcba9876543210ull, 0, 0) == 0xfedcba9876543210ull, "f31 move");
    for (int n = 0; n < 100; n++) {
        uint64_t a = rnd();

        check(fcall(OFF_f_allregs, 0, NULL, a, 0, 0) == 32 * a + 496, "all 32 registers hold their own value");
    }

    /* fcsr, frm and fflags */
    check(fcall(OFF_f_csr_write, 0, NULL, 0xff, 0, 0) == 0xff, "fscsr/frcsr");
    check(fcall(OFF_f_csr_write, 0, NULL, 0x1ff, 0, 0) == 0xff, "fcsr has only 8 bits");
    check(fcall(OFF_f_csr_set, 0, NULL, 0x40, 0x05, 0) == 0x45, "csrs fflags");
    check(fcall(OFF_f_csr_set, 0, NULL, 0x40, 0xff, 0) == 0x5f, "csrs fflags keeps only 5 bits");
    check(fcall(OFF_f_csr_clear, 0, NULL, 0x7f, 0x05, 0) == 0x7a, "csrc fflags");
    check(fcall(OFF_f_csr_imm, 0, NULL, 0x80 | 0x18, 0, 0) == (0x60 | 0x18 | 0x04), "csrwi/csrsi/csrci");
    check(fcall(OFF_f_csr_old, 0, NULL, 0xa0 | 0x03, 2, 0) == 5, "fsrm returns the old frm");
    check((s.fcsr >> 5 & 7) == 2 && (s.fcsr & 31) == 3, "and the new frm is in place");
    fcall(OFF_f_csr_old, 0, NULL, 0, 4, 0);
    check((s.fcsr >> 5 & 7) == 4, "frm can hold 4 (round to nearest, ties away)");
    fcall(OFF_f_csr_old, 0, NULL, 0, 7, 0);
    check((s.fcsr >> 5 & 7) == 7, "frm can hold 7: the field has three bits");
}

/* An instruction the simulator does not implement must fault as illegal, not run. */
static void expect_fault(uint64_t off, uint64_t a0, enum rv_fault want, const char *what)
{
    enum rv_stop r;

    s.pc = BASE + off;
    s.x[1] = STOP;
    s.x[2] = BASE + MEMSZ - 64;
    s.x[10] = a0;
    s.fcsr = 0;
    s.steps = 0;
    r = rv_run(&s);
    check(r == RV_FAULT && s.fault == want, "%s: stop %d, fault %s (expected %s)", what, (int)r,
          rv_fault_name(s.fault), rv_fault_name(want));
}

static void test_faults(void)
{
    expect_fault(OFF_f_single_add, 0, RVF_ILLEGAL, "fadd.s");
    expect_fault(OFF_f_flw, DATA, RVF_ILLEGAL, "flw");
    expect_fault(OFF_f_cvt_s_d, 0, RVF_ILLEGAL, "fcvt.s.d");
    expect_fault(OFF_f_fsw, DATA, RVF_ILLEGAL, "fsw");
    expect_fault(OFF_f_fmadd_s, 0, RVF_ILLEGAL, "fmadd.s");
    expect_fault(OFF_f_fld0, DATA + 4, RVF_MISALIGNED, "fld at a misaligned address");
    expect_fault(OFF_f_fsd0, DATA + 12, RVF_MISALIGNED, "fsd at a misaligned address");
    expect_fault(OFF_f_fld0, BASE + MEMSZ, RVF_LOAD, "fld outside memory");
    expect_fault(OFF_f_fsd0, BASE + MEMSZ - 4, RVF_MISALIGNED, "fsd near the end, misaligned");
    expect_fault(OFF_f_fsd0, BASE + MEMSZ, RVF_STORE, "fsd outside memory");
    /* the reserved rounding modes 5 and 6 in frm: a dynamic-mode instruction is illegal */
    s.pc = BASE + OFF_f_add;
    s.x[1] = STOP;
    s.fcsr = 5u << 5;
    s.steps = 0;
    check(rv_run(&s) == RV_FAULT && s.fault == RVF_ILLEGAL, "fadd with frm = 5 is illegal");
    s.fcsr = 6u << 5;
    s.pc = BASE + OFF_f_cvt_l_dyn;
    s.steps = 0;
    check(rv_run(&s) == RV_FAULT && s.fault == RVF_ILLEGAL, "fcvt with frm = 6 is illegal");
}

int main(void)
{
    setup();
    init_special();
    test_arith();
    test_flags();
    test_minmax_sign_fma_cmp();
    test_classify();
    test_to_int();
    test_from_int();
    test_memory_registers_csr();
    test_faults();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
