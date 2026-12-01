/* The RV64IM simulator. See rvsim.h. */

#include <fenv.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "rvsim.h"

void rv_init(struct rvsim *s, uint8_t *mem, uint64_t base, uint64_t size)
{
    memset(s, 0, sizeof *s);
    s->mem = mem;
    s->base = base;
    s->size = size;
    s->stop_pc = ~(uint64_t)0;
}

static int in_range(const struct rvsim *s, uint64_t addr, uint64_t n)
{
    return addr >= s->base && addr - s->base <= s->size && n <= s->size - (addr - s->base);
}

int rv_write(struct rvsim *s, uint64_t addr, const void *data, size_t n)
{
    if (!in_range(s, addr, n)) {
        return -1;
    }
    memcpy(s->mem + (addr - s->base), data, n);
    return 0;
}

int rv_read(const struct rvsim *s, uint64_t addr, void *data, size_t n)
{
    if (!in_range(s, addr, n)) {
        return -1;
    }
    memcpy(data, s->mem + (addr - s->base), n);
    return 0;
}

const char *rv_fault_name(enum rv_fault f)
{
    switch (f) {
    case RVF_NONE: return "none";
    case RVF_FETCH: return "instruction fetch outside memory";
    case RVF_ILLEGAL: return "illegal instruction";
    case RVF_LOAD: return "load outside memory";
    case RVF_STORE: return "store outside memory";
    case RVF_MISALIGNED: return "misaligned access";
    case RVF_ECALL: return "ecall without a handler";
    case RVF_EBREAK: return "ebreak";
    }
    return "?";
}

static int64_t sext(uint64_t v, int bits)
{
    uint64_t m = (uint64_t)1 << (bits - 1);

    return (int64_t)((v ^ m) - m);
}

static uint64_t load_le(const uint8_t *p, int n)
{
    uint64_t v = 0;

    for (int i = n - 1; i >= 0; i--) {
        v = (v << 8) | p[i];
    }
    return v;
}

static void store_le(uint8_t *p, int n, uint64_t v)
{
    for (int i = 0; i < n; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

/* M extension, 64-bit. Division by zero and overflow give the results the
 * architecture defines (no traps). */
static uint64_t mul_op(unsigned f3, uint64_t a, uint64_t b)
{
    int64_t sa = (int64_t)a, sb = (int64_t)b;

    switch (f3) {
    case 0: /* MUL */
        return a * b;
    case 1: /* MULH */
        return (uint64_t)(((__int128)sa * (__int128)sb) >> 64);
    case 2: /* MULHSU */
        return (uint64_t)(((__int128)sa * (__int128)(unsigned __int128)b) >> 64);
    case 3: /* MULHU */
        return (uint64_t)(((unsigned __int128)a * (unsigned __int128)b) >> 64);
    case 4: /* DIV */
        if (b == 0) {
            return ~(uint64_t)0;
        }
        if (sa == INT64_MIN && sb == -1) {
            return a;
        }
        return (uint64_t)(sa / sb);
    case 5: /* DIVU */
        return b == 0 ? ~(uint64_t)0 : a / b;
    case 6: /* REM */
        if (b == 0) {
            return a;
        }
        if (sa == INT64_MIN && sb == -1) {
            return 0;
        }
        return (uint64_t)(sa % sb);
    default: /* REMU */
        return b == 0 ? a : a % b;
    }
}

static uint64_t mulw_op(unsigned f3, uint64_t a, uint64_t b)
{
    int32_t sa = (int32_t)a, sb = (int32_t)b;
    uint32_t ua = (uint32_t)a, ub = (uint32_t)b;
    int32_t r;

    switch (f3) {
    case 0: /* MULW */
        r = (int32_t)(ua * ub);
        break;
    case 4: /* DIVW */
        r = sb == 0 ? -1 : (sa == INT32_MIN && sb == -1) ? sa : sa / sb;
        break;
    case 5: /* DIVUW */
        r = (int32_t)(ub == 0 ? ~(uint32_t)0 : ua / ub);
        break;
    case 6: /* REMW */
        r = sb == 0 ? sa : (sa == INT32_MIN && sb == -1) ? 0 : sa % sb;
        break;
    default: /* REMUW (7) */
        r = (int32_t)(ub == 0 ? ua : ua % ub);
        break;
    }
    return (uint64_t)(int64_t)r;
}

static void fault(struct rvsim *s, enum rv_fault f, uint64_t addr)
{
    s->fault = f;
    s->fault_pc = s->pc;
    s->fault_addr = addr;
}

/* Execute one instruction. Returns 0 to go on, 1 to stop with RV_EXITED, -1 on a fault. */

/* ---- Floating point (RV64D). The host's double arithmetic does the work, with the host's
 * rounding mode set to the instruction's for the duration of the operation (volatile keeps
 * the compiler from moving or folding it) and the host's exception flags copied to fflags.
 * RISC-V differs from the host in one visible way: every NaN result is the canonical
 * NaN, 0x7ff8000000000000, whatever the operands were. */

#define CANON_NAN 0x7ff8000000000000ull

static double d_of(uint64_t b)
{
    double d;

    memcpy(&d, &b, sizeof d);
    return d;
}

static uint64_t b_of(double d)
{
    uint64_t b;

    memcpy(&b, &d, sizeof b);
    return b;
}

static int bits_nan(uint64_t b)
{
    return ((b >> 52) & 0x7ff) == 0x7ff && (b & 0xfffffffffffffull) != 0;
}

static int bits_snan(uint64_t b)
{
    return bits_nan(b) && ((b >> 51) & 1) == 0;
}

/* The rounding mode of an instruction (0 RNE, 1 RTZ, 2 RDN, 3 RUP, 4 RMM), or -1 if it is
 * reserved. 7 means: the one in frm. */
static int resolve_rm(const struct rvsim *s, unsigned rm)
{
    if (rm == 7) {
        rm = (s->fcsr >> 5) & 7;
    }
    return rm <= 4 ? (int)rm : -1;
}

static int host_mode(int rm)
{
    switch (rm) {
    case 1: return FE_TOWARDZERO;
    case 2: return FE_DOWNWARD;
    case 3: return FE_UPWARD;
    default: return FE_TONEAREST;
    }
}

static unsigned host_flags_and_clear(void)
{
    int e = fetestexcept(FE_ALL_EXCEPT);
    unsigned f = 0;

    if (e & FE_INEXACT) f |= 1;
    if (e & FE_UNDERFLOW) f |= 2;
    if (e & FE_OVERFLOW) f |= 4;
    if (e & FE_DIVBYZERO) f |= 8;
    if (e & FE_INVALID) f |= 16;
    feclearexcept(FE_ALL_EXCEPT);
    return f;
}

enum { OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_SQRT, OP_FMADD, OP_FMSUB, OP_FNMSUB, OP_FNMADD, OP_FROMI, OP_FROMU };

/* One rounding operation on up to three operands (raw bits); sets fflags. For OP_FROMI and
 * OP_FROMU the first operand is a 64-bit integer, signed or unsigned. */
static uint64_t fp_arith(struct rvsim *s, int op, int rm, uint64_t xb, uint64_t yb, uint64_t zb)
{
    volatile double x = d_of(xb), y = d_of(yb), z = d_of(zb), r = 0;

    feclearexcept(FE_ALL_EXCEPT);
    fesetround(host_mode(rm));
    switch (op) {
    case OP_ADD: r = x + y; break;
    case OP_SUB: r = x - y; break;
    case OP_MUL: r = x * y; break;
    case OP_DIV: r = x / y; break;
    case OP_SQRT: r = sqrt(x); break;
    case OP_FMADD: r = fma(x, y, z); break;
    case OP_FMSUB: r = fma(x, y, -z); break;
    case OP_FNMSUB: r = fma(-x, y, z); break;
    case OP_FNMADD: r = fma(-x, y, -z); break;
    case OP_FROMI: r = (double)(int64_t)xb; break;
    case OP_FROMU: r = (double)xb; break;
    }
    fesetround(FE_TONEAREST);
    s->fcsr |= host_flags_and_clear();
    double rv = r;

    return isnan(rv) ? CANON_NAN : b_of(rv);
}

/* fcvt.{w,wu,l,lu}.d: rm picks how the value is rounded to an integer; out of range or NaN
 * gives the nearest representable result and the invalid flag. width32: the result is a
 * 32-bit integer, sign-extended into the register. */
static uint64_t fp_to_int(struct rvsim *s, int rm, uint64_t xb, int width32, int is_unsigned)
{
    double x = d_of(xb), r;
    uint64_t big_pos = is_unsigned ? (width32 ? 0xffffffffffffffffull : 0xffffffffffffffffull)
                                   : (width32 ? 0x7fffffffull : 0x7fffffffffffffffull);

    if (isnan(x)) {
        s->fcsr |= 16;
        return big_pos;
    }
    switch (rm) {
    case 1: r = trunc(x); break;
    case 2: r = floor(x); break;
    case 3: r = ceil(x); break;
    case 4: r = round(x); break;
    default: r = nearbyint(x); break; /* the host stays in round-to-nearest-even */
    }
    if (is_unsigned) {
        double limit = width32 ? 4294967296.0 : 18446744073709551616.0;

        if (r < 0) {
            s->fcsr |= 16;
            return 0;
        }
        if (r >= limit) {
            s->fcsr |= 16;
            return big_pos;
        }
        if (r != x) {
            s->fcsr |= 1;
        }
        return width32 ? (uint64_t)(int64_t)(int32_t)(uint32_t)r : (uint64_t)r;
    } else {
        double limit = width32 ? 2147483648.0 : 9223372036854775808.0;

        if (r >= limit) {
            s->fcsr |= 16;
            return big_pos;
        }
        if (r < -limit) {
            s->fcsr |= 16;
            return width32 ? (uint64_t)(int64_t)INT32_MIN : (uint64_t)INT64_MIN;
        }
        if (r != x) {
            s->fcsr |= 1;
        }
        return (uint64_t)(int64_t)r;
    }
}

static uint64_t fp_class(uint64_t b)
{
    int neg = (int)(b >> 63);
    uint64_t exp = (b >> 52) & 0x7ff, man = b & 0xfffffffffffffull;

    if (exp == 0x7ff) {
        if (man == 0) {
            return neg ? 1u << 0 : 1u << 7;
        }
        return (man >> 51) & 1 ? 1u << 9 : 1u << 8;
    }
    if (exp == 0) {
        if (man == 0) {
            return neg ? 1u << 3 : 1u << 4;
        }
        return neg ? 1u << 2 : 1u << 5;
    }
    return neg ? 1u << 1 : 1u << 6;
}

/* An OP-FP instruction (opcode 0x53, double precision). Sets *to_int if the result goes to
 * an integer register (in *r) and not to f[rd]. Returns -1 if the instruction is not one of ours. */
static int fp_op(struct rvsim *s, uint32_t ins, uint64_t *r, int *to_int)
{
    unsigned rd = (ins >> 7) & 31, f3 = (ins >> 12) & 7, rs1 = (ins >> 15) & 31;
    unsigned rs2 = (ins >> 20) & 31, f7 = ins >> 25;
    unsigned funct5 = f7 >> 2;
    uint64_t xb = s->f[rs1], yb = s->f[rs2];
    int rm;

    *to_int = 0;
    if ((f7 & 3) != 1) {
        return -1; /* single precision and the others */
    }
    switch (funct5) {
    case 0x00: case 0x01: case 0x02: case 0x03: /* fadd fsub fmul fdiv */
        if ((rm = resolve_rm(s, f3)) < 0) return -1;
        s->f[rd] = fp_arith(s, (int)funct5, rm, xb, yb, 0);
        return 0;
    case 0x0b: /* fsqrt */
        if (rs2 != 0 || (rm = resolve_rm(s, f3)) < 0) return -1;
        s->f[rd] = fp_arith(s, OP_SQRT, rm, xb, 0, 0);
        return 0;
    case 0x04: /* fsgnj fsgnjn fsgnjx: no flags, no NaN canonicalisation */
        switch (f3) {
        case 0: s->f[rd] = (xb & ~(1ull << 63)) | (yb & (1ull << 63)); return 0;
        case 1: s->f[rd] = (xb & ~(1ull << 63)) | (~yb & (1ull << 63)); return 0;
        case 2: s->f[rd] = xb ^ (yb & (1ull << 63)); return 0;
        default: return -1;
        }
    case 0x05: { /* fmin fmax */
        int nx = bits_nan(xb), ny = bits_nan(yb);
        double x = d_of(xb), y = d_of(yb);
        uint64_t res;

        if (f3 > 1) return -1;
        if (bits_snan(xb) || bits_snan(yb)) {
            s->fcsr |= 16;
        }
        if (nx && ny) {
            res = CANON_NAN;
        } else if (nx) {
            res = yb;
        } else if (ny) {
            res = xb;
        } else if (x == y) { /* +0 and -0 are equal here, but -0 is the smaller */
            res = (f3 == 0) ? ((xb >> 63) ? xb : yb) : ((xb >> 63) ? yb : xb);
        } else if (f3 == 0) {
            res = x < y ? xb : yb;
        } else {
            res = x > y ? xb : yb;
        }
        s->f[rd] = res;
        return 0;
    }
    case 0x14: { /* feq flt fle */
        int nan = bits_nan(xb) || bits_nan(yb);
        double x = d_of(xb), y = d_of(yb);

        *to_int = 1;
        switch (f3) {
        case 2: /* feq: quiet, the invalid flag only for a signalling NaN */
            if (bits_snan(xb) || bits_snan(yb)) s->fcsr |= 16;
            *r = !nan && x == y;
            return 0;
        case 1: case 0: /* flt fle: signalling, any NaN sets the invalid flag */
            if (nan) {
                s->fcsr |= 16;
                *r = 0;
            } else {
                *r = f3 == 1 ? x < y : x <= y;
            }
            return 0;
        default: return -1;
        }
    }
    case 0x18: /* fcvt.w.d fcvt.wu.d fcvt.l.d fcvt.lu.d */
        if (rs2 > 3 || (rm = resolve_rm(s, f3)) < 0) return -1;
        *to_int = 1;
        *r = fp_to_int(s, rm, xb, rs2 < 2, (rs2 & 1) != 0);
        return 0;
    case 0x1a: { /* fcvt.d.w fcvt.d.wu fcvt.d.l fcvt.d.lu */
        uint64_t v = s->x[rs1];

        if (rs2 > 3 || (rm = resolve_rm(s, f3)) < 0) return -1;
        switch (rs2) {
        case 0: v = (uint64_t)(int64_t)(int32_t)v; break;
        case 1: v = (uint32_t)v; break;
        default: break;
        }
        s->f[rd] = fp_arith(s, (rs2 & 1) ? OP_FROMU : OP_FROMI, rm, v, 0, 0);
        return 0;
    }
    case 0x1c: /* fmv.x.d (f3 0), fclass.d (f3 1) */
        if (rs2 != 0 || f3 > 1) return -1;
        *to_int = 1;
        *r = f3 == 0 ? xb : fp_class(xb);
        return 0;
    case 0x1e: /* fmv.d.x */
        if (rs2 != 0 || f3 != 0) return -1;
        s->f[rd] = s->x[rs1];
        return 0;
    default:
        return -1;
    }
}

/* CSR instructions on fflags (1), frm (2) and fcsr (3). Returns -1 for any other. */
static int fp_csr(struct rvsim *s, uint32_t ins, uint64_t *r)
{
    unsigned f3 = (ins >> 12) & 7, rs1 = (ins >> 15) & 31, csr = ins >> 20;
    uint64_t src, old, nv;
    int writes;

    if (csr < 1 || csr > 3 || f3 == 0 || f3 == 4) {
        return -1;
    }
    src = f3 >= 5 ? rs1 : s->x[rs1];
    old = csr == 1 ? s->fcsr & 31 : csr == 2 ? (s->fcsr >> 5) & 7 : s->fcsr & 0xff;
    switch (f3 & 3) {
    case 1: nv = src; writes = 1; break;
    case 2: nv = old | src; writes = rs1 != 0; break;
    default: nv = old & ~src; writes = rs1 != 0; break;
    }
    if (writes) {
        if (csr == 1) {
            s->fcsr = (s->fcsr & ~31u) | (uint32_t)(nv & 31);
        } else if (csr == 2) {
            s->fcsr = (s->fcsr & ~(7u << 5)) | (uint32_t)((nv & 7) << 5);
        } else {
            s->fcsr = (uint32_t)(nv & 0xff);
        }
    }
    *r = old;
    return 0;
}

static int step(struct rvsim *s)
{
    uint64_t pc = s->pc;
    uint32_t ins;
    unsigned opc, rd, f3, rs1, rs2, f7;
    uint64_t a, b, next = pc + 4, r = 0;
    int write = 0;

    if (pc & 3) {
        fault(s, RVF_MISALIGNED, pc);
        return -1;
    }
    if (!in_range(s, pc, 4)) {
        fault(s, RVF_FETCH, pc);
        return -1;
    }
    ins = (uint32_t)load_le(s->mem + (pc - s->base), 4);
    opc = ins & 0x7f;
    rd = (ins >> 7) & 31;
    f3 = (ins >> 12) & 7;
    rs1 = (ins >> 15) & 31;
    rs2 = (ins >> 20) & 31;
    f7 = ins >> 25;
    a = s->x[rs1];
    b = s->x[rs2];

    switch (opc) {
    case 0x37: /* LUI */
        r = (uint64_t)sext(ins & 0xfffff000u, 32);
        write = 1;
        break;
    case 0x17: /* AUIPC */
        r = pc + (uint64_t)sext(ins & 0xfffff000u, 32);
        write = 1;
        break;
    case 0x6f: { /* JAL */
        uint32_t imm = ((ins >> 31) << 20) | (((ins >> 12) & 0xff) << 12) |
                       (((ins >> 20) & 1) << 11) | (((ins >> 21) & 0x3ff) << 1);

        r = pc + 4;
        write = 1;
        next = pc + (uint64_t)sext(imm, 21);
        break;
    }
    case 0x67: /* JALR */
        if (f3 != 0) {
            goto illegal;
        }
        r = pc + 4;
        write = 1;
        next = (a + (uint64_t)sext(ins >> 20, 12)) & ~(uint64_t)1;
        break;
    case 0x63: { /* branches */
        uint32_t imm = ((ins >> 31) << 12) | (((ins >> 7) & 1) << 11) |
                       (((ins >> 25) & 0x3f) << 5) | (((ins >> 8) & 0xf) << 1);
        int taken;

        switch (f3) {
        case 0: taken = a == b; break;
        case 1: taken = a != b; break;
        case 4: taken = (int64_t)a < (int64_t)b; break;
        case 5: taken = (int64_t)a >= (int64_t)b; break;
        case 6: taken = a < b; break;
        case 7: taken = a >= b; break;
        default: goto illegal;
        }
        if (taken) {
            next = pc + (uint64_t)sext(imm, 13);
        }
        break;
    }
    case 0x03: { /* loads */
        uint64_t addr = a + (uint64_t)sext(ins >> 20, 12);
        int n;

        switch (f3) {
        case 0: case 4: n = 1; break;
        case 1: case 5: n = 2; break;
        case 2: case 6: n = 4; break;
        case 3: n = 8; break;
        default: goto illegal;
        }
        if (addr & (uint64_t)(n - 1)) {
            fault(s, RVF_MISALIGNED, addr);
            return -1;
        }
        if (!in_range(s, addr, (uint64_t)n)) {
            fault(s, RVF_LOAD, addr);
            return -1;
        }
        r = load_le(s->mem + (addr - s->base), n);
        if (f3 < 3) { /* lb lh lw sign-extend; lbu lhu lwu and ld do not */
            r = (uint64_t)sext(r, 8 * n);
        }
        write = 1;
        break;
    }
    case 0x23: { /* stores */
        uint64_t addr = a + (uint64_t)sext(((ins >> 25) << 5) | ((ins >> 7) & 31), 12);
        int n;

        switch (f3) {
        case 0: n = 1; break;
        case 1: n = 2; break;
        case 2: n = 4; break;
        case 3: n = 8; break;
        default: goto illegal;
        }
        if (addr & (uint64_t)(n - 1)) {
            fault(s, RVF_MISALIGNED, addr);
            return -1;
        }
        if (!in_range(s, addr, (uint64_t)n)) {
            fault(s, RVF_STORE, addr);
            return -1;
        }
        store_le(s->mem + (addr - s->base), n, b);
        break;
    }
    case 0x13: { /* OP-IMM */
        uint64_t imm = (uint64_t)sext(ins >> 20, 12);
        unsigned sh = (ins >> 20) & 63;

        write = 1;
        switch (f3) {
        case 0: r = a + imm; break;
        case 2: r = (int64_t)a < (int64_t)imm; break;
        case 3: r = a < imm; break;
        case 4: r = a ^ imm; break;
        case 6: r = a | imm; break;
        case 7: r = a & imm; break;
        case 1:
            if ((ins >> 26) != 0) {
                goto illegal;
            }
            r = a << sh;
            break;
        default: /* 5 */
            if ((ins >> 26) == 0) {
                r = a >> sh;
            } else if ((ins >> 26) == 0x10) {
                r = (uint64_t)((int64_t)a >> sh);
            } else {
                goto illegal;
            }
            break;
        }
        break;
    }
    case 0x1b: { /* OP-IMM-32 */
        unsigned sh = (ins >> 20) & 31;
        int32_t v;

        write = 1;
        switch (f3) {
        case 0:
            v = (int32_t)((uint32_t)a + (uint32_t)sext(ins >> 20, 12));
            break;
        case 1:
            if (f7 != 0) {
                goto illegal;
            }
            v = (int32_t)((uint32_t)a << sh);
            break;
        case 5:
            if (f7 == 0) {
                v = (int32_t)((uint32_t)a >> sh);
            } else if (f7 == 0x20) {
                v = (int32_t)a >> sh;
            } else {
                goto illegal;
            }
            break;
        default:
            goto illegal;
        }
        r = (uint64_t)(int64_t)v;
        break;
    }
    case 0x33: /* OP */
        write = 1;
        if (f7 == 1) {
            r = mul_op(f3, a, b);
            break;
        }
        if (f7 != 0 && f7 != 0x20) {
            goto illegal;
        }
        if (f7 == 0x20 && f3 != 0 && f3 != 5) {
            goto illegal;
        }
        switch (f3) {
        case 0: r = f7 ? a - b : a + b; break;
        case 1: r = a << (b & 63); break;
        case 2: r = (int64_t)a < (int64_t)b; break;
        case 3: r = a < b; break;
        case 4: r = a ^ b; break;
        case 5: r = f7 ? (uint64_t)((int64_t)a >> (b & 63)) : a >> (b & 63); break;
        case 6: r = a | b; break;
        default: r = a & b; break;
        }
        break;
    case 0x3b: { /* OP-32 */
        int32_t v;

        write = 1;
        if (f7 == 1) {
            if (f3 != 0 && f3 < 4) {
                goto illegal;
            }
            r = mulw_op(f3, a, b);
            break;
        }
        if (f7 != 0 && f7 != 0x20) {
            goto illegal;
        }
        switch (f3) {
        case 0:
            v = (int32_t)(f7 ? (uint32_t)a - (uint32_t)b : (uint32_t)a + (uint32_t)b);
            break;
        case 1:
            if (f7) {
                goto illegal;
            }
            v = (int32_t)((uint32_t)a << (b & 31));
            break;
        case 5:
            v = f7 ? (int32_t)a >> (b & 31) : (int32_t)((uint32_t)a >> (b & 31));
            break;
        default:
            goto illegal;
        }
        r = (uint64_t)(int64_t)v;
        break;
    }
    case 0x07: { /* FLD */
        uint64_t addr = a + (uint64_t)sext(ins >> 20, 12);

        if (f3 != 3) {
            goto illegal;
        }
        if (addr & 7) {
            fault(s, RVF_MISALIGNED, addr);
            return -1;
        }
        if (!in_range(s, addr, 8)) {
            fault(s, RVF_LOAD, addr);
            return -1;
        }
        s->f[rd] = load_le(s->mem + (addr - s->base), 8);
        break;
    }
    case 0x27: { /* FSD */
        uint64_t addr = a + (uint64_t)sext(((ins >> 25) << 5) | ((ins >> 7) & 31), 12);

        if (f3 != 3) {
            goto illegal;
        }
        if (addr & 7) {
            fault(s, RVF_MISALIGNED, addr);
            return -1;
        }
        if (!in_range(s, addr, 8)) {
            fault(s, RVF_STORE, addr);
            return -1;
        }
        store_le(s->mem + (addr - s->base), 8, s->f[rs2]);
        break;
    }
    case 0x43: case 0x47: case 0x4b: case 0x4f: { /* FMADD FMSUB FNMSUB FNMADD (double) */
        int rm = resolve_rm(s, f3);

        if (((ins >> 25) & 3) != 1 || rm < 0) {
            goto illegal;
        }
        s->f[rd] = fp_arith(s, OP_FMADD + (int)((opc - 0x43) >> 2), rm, s->f[rs1], s->f[rs2],
                            s->f[ins >> 27]);
        break;
    }
    case 0x53: { /* OP-FP */
        int to_int;

        if (fp_op(s, ins, &r, &to_int) < 0) {
            goto illegal;
        }
        write = to_int;
        break;
    }
    case 0x0f: /* FENCE: nothing to order here */
        if (f3 != 0 && f3 != 1) {
            goto illegal;
        }
        break;
    case 0x73: /* SYSTEM */
        if (ins == 0x00000073u) { /* ECALL */
            if (s->ecall == NULL) {
                fault(s, RVF_ECALL, 0);
                return -1;
            }
            s->pc = next;
            s->steps++;
            return s->ecall(s, s->ecall_user) ? 1 : 0;
        }
        if (ins == 0x00100073u) {
            fault(s, RVF_EBREAK, 0);
            return -1;
        }
        if (fp_csr(s, ins, &r) == 0) {
            write = 1;
            break;
        }
        goto illegal;
    default:
        goto illegal;
    }
    if (write && rd != 0) {
        s->x[rd] = r;
    }
    if (next & 3) {
        s->pc = pc;
        fault(s, RVF_MISALIGNED, next);
        return -1;
    }
    s->pc = next;
    s->steps++;
    return 0;

illegal:
    fault(s, RVF_ILLEGAL, 0);
    return -1;
}

enum rv_stop rv_run(struct rvsim *s)
{
    s->fault = RVF_NONE;
    s->x[0] = 0;
    for (;;) {
        int r;

        if (s->pc == s->stop_pc) {
            return RV_RETURNED;
        }
        if (s->max_steps != 0 && s->steps >= s->max_steps) {
            return RV_LIMIT;
        }
        r = step(s);
        if (r < 0) {
            return RV_FAULT;
        }
        if (r > 0) {
            return RV_EXITED;
        }
    }
}
