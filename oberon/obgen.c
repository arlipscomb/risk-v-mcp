/* The code generator: a checked module in, RV64IM code out. See DESIGN.md.
 *
 * What it does and does not do (steps 5 and 6):
 *   - INTEGER, BOOLEAN, CHAR, BYTE; fixed and open arrays; records; pointers, NEW and
 *     type tests; module and local variables; nested procedures; all statements.
 *   - REAL (a 64-bit double): see the section on floating point below.
 *   - Not yet: procedure variables, SET, strings other than single characters, and
 *     imports. They are reported as errors.
 *
 * The code is simple and not optimised: expression temporaries live in registers
 * (t0..t4, t6), everything else in the stack frame. Traps jump to one stub per trap
 * code, which makes the EXIT system call.
 *
 * Frame, from the frame pointer s0 (the stack pointer at entry) downwards:
 *   -8 ra   -16 caller's s0   -24 static link   -32..-72 spill slots for live
 *   temporaries across calls   below that: parameters, locals, hidden loop limits.
 * Locals are addressed from s0, so the stack pointer is free to move (pushes of
 * temporaries, argument blocks, copies of open-array parameters). */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "ob.h"

/* ---- registers ---- */

enum { ZERO = 0, RA = 1, SP = 2, S0 = 8, A0 = 10, A7 = 17, T5 = 30 };

#define NTEMP 6 /* physical temporaries */
#define LIM 5   /* expression evaluation uses 5; the sixth is for popping a spilled value */
static const int pool[NTEMP] = {5, 6, 7, 28, 29, 31};

#define SYS_EXIT_NR 2
#define SYS_NEW_NR 17 /* the kernel's SYS_NEW: a0 = bytes, returns zeroed memory or 0 */
#define HEADER 8      /* every heap object is preceded by the address of its type descriptor */
#define MAX_FRAME 32768
#define MAX_ARG_REGS 8
#define OPEN_COPY_MAX 32768 /* largest open array passed by value (bytes) */
#define SLOT_LINK (-24)
#define SLOT_SPILL(i) (-32 - 8 * (i))

/* ---- generator state ---- */

struct fixup { /* a jal at word index `at` that must reach `label` */
    size_t at;
    int label;
};

struct dfix { /* a pc-relative reference to the data block */
    size_t auipc, use;
    uint64_t data;
    int store; /* the use is an S-type instruction */
};

struct link {
    struct dfix *d;
    size_t n;
};

/* A type descriptor: words in the code, after the last procedure, 8-byte aligned. Word 0
 * is n, the number of types in the chain from the root record down to this one; then n
 * 64-bit identities, root first. The identity of a record type is the hash of its module's
 * name and a key that says where in the module it was declared, so two modules that were
 * compiled apart agree on it. A heap object's header, and the hidden tag of a VAR record
 * parameter, hold the address of the descriptor of the object's dynamic type. */
struct tdesc {
    const struct ob_type *rec;
    size_t pos; /* word index, known once the code is complete */
};

struct gimp {
    const struct ob_obj *obj; /* the procedure or variable, or NULL for $init and $types */
    char *lib, *name, *sig;
    int64_t slot;
};

struct gexp {
    char *name, *sig;
    int is_data;
    int label;       /* procedures: the label of the entry point, until the end */
    int64_t off;     /* variables: the data offset */
};

struct dref { /* auipc + addi at word index `at` that load the address of descriptor or string `desc` */
    size_t at;
    size_t desc;
    int kind; /* 0 a descriptor, 1 a string of the pool, 2 the entry of a procedure (a label) */
};

struct gstr { /* a string literal, kept in the code after the descriptors, with its NUL */
    const char *text;
    size_t len;
    size_t pos; /* word index, known once the code is complete */
};

struct gen {
    struct ob_code *out;
    struct ob_error *err;
    jmp_buf jb;

    uint32_t *code;
    size_t n, cap; /* words */
    long *labels;
    int nlabels, labcap;
    struct fixup *fix;
    size_t nfix, fixcap;
    struct dfix *dfix;
    size_t ndfix, dfixcap;
    int trap_label[16];
    struct tdesc *td;
    size_t ntd, tdcap;
    const struct ob_node *mod; /* the module being generated */
    struct gimp *imps;
    size_t nimps, impcap;
    struct gexp *exps;
    size_t nexps, expcap;
    int64_t flag_off, next_slot; /* the "initialised" flag, and the next free import slot */
    int *init_slot;              /* data offsets of the slots that hold imported $init entries */
    int ninit;
    int init_label, done_label;
    int anon;
    struct idc { const struct ob_type *t; uint64_t id; } *idc;
    size_t nidc, idccap;
    struct dref *dref;
    size_t ndref, drefcap;
    struct gstr *strs;
    size_t nstrs, strcap;
    /* runtime helpers for string comparison and COPY: ordinary procedures made up here, whose
       bodies are written as instructions at the end of the module */
    struct ob_type open_char, cmp_type, copy_type;
    struct ob_obj cmp_proc, cmp_p1, cmp_p2, copy_proc, copy_p1, copy_p2;
    int cmp_used, copy_used, helpers_ready;
    struct ob_node **tmpn;      /* nodes made while generating, freed at the end */
    size_t ntmpn, tmpncap;

    struct ob_sym *syms;
    int nsyms, symcap;

    int depth;            /* temporaries in use */
    int level;            /* nesting depth of the procedure being generated (1 = top level) */
    int64_t cursor;       /* next free frame offset (negative) */
    int64_t lowest;       /* lowest frame offset used */
    struct ob_obj *proc;  /* the procedure being generated (NULL for the module body) */
};

static void fail(struct gen *g, const struct ob_node *at, const char *fmt, ...)
    __attribute__((noreturn, format(printf, 3, 4)));

static void fail(struct gen *g, const struct ob_node *at, const char *fmt, ...)
{
    va_list ap;

    if (at != NULL) {
        g->err->line = at->line;
        g->err->col = at->col;
    }
    va_start(ap, fmt);
    vsnprintf(g->err->msg, sizeof g->err->msg, fmt, ap);
    va_end(ap);
    longjmp(g->jb, 1);
}

static void *grow(struct gen *g, void *p, size_t *cap, size_t need, size_t esz)
{
    void *q;

    if (need <= *cap) {
        return p;
    }
    *cap = *cap == 0 ? 64 : *cap * 2;
    while (*cap < need) {
        *cap *= 2;
    }
    q = realloc(p, *cap * esz);
    if (q == NULL) {
        fail(g, NULL, "out of memory");
    }
    return q;
}

/* ---- emitting instructions ---- */

static void emit(struct gen *g, uint32_t w)
{
    g->code = grow(g, g->code, &g->cap, g->n + 1, sizeof *g->code);
    g->code[g->n++] = w;
}

static uint32_t enc_r(unsigned opc, unsigned f3, unsigned f7, int rd, int rs1, int rs2)
{
    return opc | (unsigned)rd << 7 | f3 << 12 | (unsigned)rs1 << 15 | (unsigned)rs2 << 20 | f7 << 25;
}

static uint32_t enc_i(unsigned opc, unsigned f3, int rd, int rs1, int64_t imm)
{
    return opc | (unsigned)rd << 7 | f3 << 12 | (unsigned)rs1 << 15 |
           ((unsigned)imm & 0xfffu) << 20;
}

static uint32_t enc_s(unsigned f3, int rs1, int rs2, int64_t imm)
{
    return 0x23u | ((unsigned)imm & 0x1fu) << 7 | f3 << 12 | (unsigned)rs1 << 15 |
           (unsigned)rs2 << 20 | (((unsigned)imm >> 5) & 0x7fu) << 25;
}

static uint32_t enc_b(unsigned f3, int rs1, int rs2, int64_t imm)
{
    unsigned u = (unsigned)imm;

    return 0x63u | ((u >> 11) & 1u) << 7 | ((u >> 1) & 0xfu) << 8 | f3 << 12 |
           (unsigned)rs1 << 15 | (unsigned)rs2 << 20 | ((u >> 5) & 0x3fu) << 25 |
           ((u >> 12) & 1u) << 31;
}

static uint32_t enc_j(int rd, int64_t imm)
{
    unsigned u = (unsigned)imm;

    return 0x6fu | (unsigned)rd << 7 | ((u >> 12) & 0xffu) << 12 | ((u >> 11) & 1u) << 20 |
           ((u >> 1) & 0x3ffu) << 21 | ((u >> 20) & 1u) << 31;
}

enum { BEQ = 0, BNE = 1, BLT = 4, BGE = 5, BLTU = 6, BGEU = 7 };
enum { F3_ADD = 0, F3_SLL = 1, F3_SLT = 2, F3_SLTU = 3, F3_XOR = 4, F3_SR = 5, F3_OR = 6,
       F3_AND = 7 };

static void op_rr(struct gen *g, unsigned f3, unsigned f7, int rd, int rs1, int rs2)
{
    emit(g, enc_r(0x33, f3, f7, rd, rs1, rs2));
}

static void add_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_ADD, 0, rd, a, b); }
static void sub_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_ADD, 0x20, rd, a, b); }
static void mul_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_ADD, 1, rd, a, b); }
static void div_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_XOR, 1, rd, a, b); }
static void rem_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_OR, 1, rd, a, b); }
static void and_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_AND, 0, rd, a, b); }
static void or_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_OR, 0, rd, a, b); }
static void xor_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_XOR, 0, rd, a, b); }
static void slt_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_SLT, 0, rd, a, b); }
static void sltu_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_SLTU, 0, rd, a, b); }
static void sll_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_SLL, 0, rd, a, b); }
static void srl_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_SR, 0, rd, a, b); }
static void sra_(struct gen *g, int rd, int a, int b) { op_rr(g, F3_SR, 0x20, rd, a, b); }

static void addi_(struct gen *g, int rd, int rs, int64_t imm)
{
    emit(g, enc_i(0x13, F3_ADD, rd, rs, imm));
}
static void andi_(struct gen *g, int rd, int rs, int64_t imm)
{
    emit(g, enc_i(0x13, F3_AND, rd, rs, imm));
}
static void xori_(struct gen *g, int rd, int rs, int64_t imm)
{
    emit(g, enc_i(0x13, F3_XOR, rd, rs, imm));
}
static void sltiu_(struct gen *g, int rd, int rs, int64_t imm)
{
    emit(g, enc_i(0x13, F3_SLTU, rd, rs, imm));
}
static void slli_(struct gen *g, int rd, int rs, int sh)
{
    emit(g, enc_i(0x13, F3_SLL, rd, rs, sh));
}
static void srli_(struct gen *g, int rd, int rs, int sh)
{
    emit(g, enc_i(0x13, F3_SR, rd, rs, sh));
}
static void srai_(struct gen *g, int rd, int rs, int sh)
{
    emit(g, enc_i(0x13, F3_SR, rd, rs, 0x400 | sh));
}
static void mv_(struct gen *g, int rd, int rs)
{
    if (rd != rs) {
        addi_(g, rd, rs, 0);
    }
}

static int fits12(int64_t v) { return v >= -2048 && v <= 2047; }

static void emit_li(struct gen *g, int rd, int64_t v)
{
    int64_t lo, hi;

    if (fits12(v)) {
        addi_(g, rd, ZERO, v);
        return;
    }
    if (v >= INT32_MIN && v <= INT32_MAX) {
        hi = (v + 0x800) >> 12;
        lo = v - hi * 4096;
        emit(g, 0x37u | (unsigned)rd << 7 | ((unsigned)hi & 0xfffffu) << 12);
        if (lo != 0) {
            emit(g, enc_i(0x1b, 0, rd, rd, lo)); /* addiw */
        }
        return;
    }
    lo = ((v & 0xfff) ^ 0x800) - 0x800; /* the low 12 bits, signed */
    hi = (int64_t)((uint64_t)v - (uint64_t)lo) >> 12;
    emit_li(g, rd, hi);
    slli_(g, rd, rd, 12);
    if (lo != 0) {
        addi_(g, rd, rd, lo);
    }
}

/* ---- floating point ----
 *
 * A REAL is kept in the integer registers, memory and argument registers as the 64 bits of
 * the IEEE double, so that loads, stores, calls, spills and array elements need no special
 * case. Only an operation moves the bits into the FP registers f0..f2 (fmv.d.x), computes
 * there and moves the result back (fmv.x.d). Nothing stays in an FP register between
 * operations. The first FP instruction of a job traps once and the kernel switches the
 * unit on. Rounding is the dynamic mode (rm = 7), which is round to nearest unless the
 * program changed fcsr; FLOOR rounds down (rm = 2). */

enum { RM_RDN = 2, RM_DYN = 7 };
enum { FADD = 0x01, FSUB = 0x05, FMUL = 0x09, FDIV = 0x0d };

static void fmv_d_x(struct gen *g, int fd, int xs) { emit(g, enc_r(0x53, 0, 0x79, fd, xs, 0)); }
static void fmv_x_d(struct gen *g, int xd, int fs) { emit(g, enc_r(0x53, 0, 0x71, xd, fs, 0)); }
static void fop_d(struct gen *g, unsigned f7, int fd, int fa, int fb)
{
    emit(g, enc_r(0x53, RM_DYN, f7, fd, fa, fb));
}
/* feq.d (f3 2), flt.d (1), fle.d (0): an integer register gets 0 or 1 */
static void fcmp_d(struct gen *g, unsigned f3, int xd, int fa, int fb)
{
    emit(g, enc_r(0x53, f3, 0x51, xd, fa, fb));
}
static void fcvt_d_l(struct gen *g, int fd, int xs) { emit(g, enc_r(0x53, RM_DYN, 0x69, fd, xs, 2)); }
static void fcvt_l_d(struct gen *g, int xd, int fs, unsigned rm) { emit(g, enc_r(0x53, rm, 0x61, xd, fs, 2)); }
static void csr_clear_fflags(struct gen *g) { emit(g, enc_i(0x73, 5, ZERO, 0, 1)); } /* csrrwi x0, fflags, 0 */
static void csr_read_fflags(struct gen *g, int xd) { emit(g, enc_i(0x73, 2, xd, ZERO, 1)); } /* csrrs xd, fflags, x0 */

/* l = l op r on doubles held as bits in the integer registers l and r. */
static void real_op(struct gen *g, unsigned f7, int l, int r)
{
    fmv_d_x(g, 0, l);
    fmv_d_x(g, 1, r);
    fop_d(g, f7, 0, 0, 1);
    fmv_x_d(g, l, 0);
}

/* ---- labels, jumps, traps ---- */

static int new_label(struct gen *g)
{
    size_t cap = (size_t)g->labcap;

    g->labels = grow(g, g->labels, &cap, (size_t)g->nlabels + 1, sizeof *g->labels);
    g->labcap = (int)cap;
    g->labels[g->nlabels] = -1;
    return g->nlabels++;
}

static void bind(struct gen *g, int label) { g->labels[label] = (long)g->n; }

static void jump(struct gen *g, int label) /* jal x0 */
{
    g->fix = grow(g, g->fix, &g->fixcap, g->nfix + 1, sizeof *g->fix);
    g->fix[g->nfix].at = g->n;
    g->fix[g->nfix].label = label;
    g->nfix++;
    emit(g, enc_j(ZERO, 0));
}

static void call_label(struct gen *g, int label) /* jal ra */
{
    g->fix = grow(g, g->fix, &g->fixcap, g->nfix + 1, sizeof *g->fix);
    g->fix[g->nfix].at = g->n;
    g->fix[g->nfix].label = label;
    g->nfix++;
    emit(g, enc_j(RA, 0));
}

/* Jump to label if (rs1 cc rs2). Any distance: the inverse branch skips a jal. */
static void bcc(struct gen *g, unsigned cc, int rs1, int rs2, int label)
{
    emit(g, enc_b(cc ^ 1u, rs1, rs2, 8));
    jump(g, label);
}

static void trap_to(struct gen *g, int code)
{
    if (g->trap_label[code] < 0) {
        g->trap_label[code] = new_label(g);
    }
    jump(g, g->trap_label[code]);
}

/* Continue if (rs1 cc rs2), otherwise trap. */
static void check(struct gen *g, unsigned cc, int rs1, int rs2, int code)
{
    emit(g, enc_b(cc, rs1, rs2, 8));
    trap_to(g, code);
}

enum { TRAP_INDEX = 1, TRAP_NIL, TRAP_GUARD, TRAP_DIVIDE, TRAP_CASE, TRAP_ASSERT, TRAP_HEAP,
       TRAP_RANGE };

/* ---- temporaries ---- */

static int alloc_temp(struct gen *g)
{
    if (g->depth >= NTEMP) {
        fail(g, NULL, "internal error: out of temporaries");
    }
    return pool[g->depth++];
}

static int temp_index(int r) /* r must be one of the temporaries */
{
    int i = 0;

    while (pool[i] != r) {
        i++;
    }
    return i;
}

static void free_temp(struct gen *g, int r)
{
    if (g->depth == 0 || pool[g->depth - 1] != r) {
        fail(g, NULL, "internal error: temporaries freed out of order");
    }
    g->depth--;
}

/* Two registers hold values: release both, higher index first, and return the lower. */
static int release_to_lower(struct gen *g, int a, int b)
{
    if (temp_index(a) < temp_index(b)) {
        free_temp(g, b);
        return a;
    }
    free_temp(g, a);
    return b;
}

/* The result of "a op b" has been computed into lreg; make it the lower register. */
static int fin2(struct gen *g, int lreg, int rreg)
{
    if (temp_index(lreg) < temp_index(rreg)) {
        free_temp(g, rreg);
        return lreg;
    }
    mv_(g, rreg, lreg);
    free_temp(g, lreg);
    return rreg;
}

/* Push a register on the machine stack (16 bytes, to keep sp aligned) and release it. */
static void push_temp(struct gen *g, int r)
{
    addi_(g, SP, SP, -16);
    emit(g, enc_s(3, SP, r, 0)); /* sd r, 0(sp) */
    free_temp(g, r);
}

static int pop_temp(struct gen *g)
{
    int r = alloc_temp(g);

    emit(g, enc_i(0x03, 3, r, SP, 0)); /* ld r, 0(sp) */
    addi_(g, SP, SP, 16);
    return r;
}

/* After a value is held in r, will the next operand (needing `need` registers) fit? If
 * not, push r. Returns 1 if it was pushed; the caller pops after the next operand. */
static int make_room(struct gen *g, int r, int need)
{
    if (g->depth + need > LIM) {
        push_temp(g, r);
        return 1;
    }
    return 0;
}

/* ---- memory access ---- */

enum mop { M_LD, M_LBU, M_SD, M_SB };

/* Where a variable is: S0 + off (frame), a temporary register + off, or a data offset. */
enum { L_FP, L_REG, L_DATA };

struct loc {
    int kind;
    int reg;     /* L_FP: S0; L_REG: a temporary that this loc owns */
    int64_t off; /* L_DATA: offset in the data block */
};

static int is_store(enum mop m) { return m == M_SD || m == M_SB; }

static void mem_ins(struct gen *g, enum mop m, int r, int base, int64_t off)
{
    switch (m) {
    case M_LD: emit(g, enc_i(0x03, 3, r, base, off)); break;
    case M_LBU: emit(g, enc_i(0x03, 4, r, base, off)); break;
    case M_SD: emit(g, enc_s(3, base, r, off)); break;
    case M_SB: emit(g, enc_s(0, base, r, off)); break;
    }
}

static void dfix_add(struct gen *g, size_t auipc, size_t use, uint64_t data, int store)
{
    g->dfix = grow(g, g->dfix, &g->dfixcap, g->ndfix + 1, sizeof *g->dfix);
    g->dfix[g->ndfix].auipc = auipc;
    g->dfix[g->ndfix].use = use;
    g->dfix[g->ndfix].data = data;
    g->dfix[g->ndfix].store = store;
    g->ndfix++;
}

/* Load into / store from register r. Uses t5 as scratch; r is never t5 for a store. */
static void mem(struct gen *g, enum mop m, int r, const struct loc *l)
{
    if (l->kind == L_DATA) {
        int scratch = is_store(m) ? T5 : r;
        size_t a = g->n;

        emit(g, 0x17u | (unsigned)scratch << 7); /* auipc scratch, 0 */
        dfix_add(g, a, g->n, (uint64_t)l->off, is_store(m));
        mem_ins(g, m, r, scratch, 0);
        return;
    }
    if (fits12(l->off)) {
        mem_ins(g, m, r, l->reg, l->off);
        return;
    }
    {
        int scratch = (!is_store(m) && r != l->reg) ? r : T5;

        emit_li(g, scratch, l->off);
        add_(g, scratch, scratch, l->reg);
        mem_ins(g, m, r, scratch, 0);
    }
}

static void loc_free(struct gen *g, struct loc *l)
{
    if (l->kind == L_REG) {
        free_temp(g, l->reg);
    }
}

/* The address of a location in a register (a new temporary, or the loc's own). The loc
 * is consumed; free the register when done. */
static int loc_addr(struct gen *g, struct loc *l)
{
    int r;

    switch (l->kind) {
    case L_FP:
        r = alloc_temp(g);
        if (fits12(l->off)) {
            addi_(g, r, S0, l->off);
        } else {
            emit_li(g, r, l->off);
            add_(g, r, r, S0);
        }
        return r;
    case L_REG:
        r = l->reg;
        if (l->off != 0) {
            if (fits12(l->off)) {
                addi_(g, r, r, l->off);
            } else {
                emit_li(g, T5, l->off);
                add_(g, r, r, T5);
            }
        }
        return r;
    default: {
        size_t a = g->n;

        r = alloc_temp(g);
        emit(g, 0x17u | (unsigned)r << 7);
        dfix_add(g, a, g->n, (uint64_t)l->off, 0);
        addi_(g, r, r, 0);
        return r;
    }
    }
}

/* ---- types ---- */

static int is_scalar(const struct ob_type *t)
{
    return t->kind == TY_INT || t->kind == TY_BOOL || t->kind == TY_CHAR || t->kind == TY_BYTE ||
           t->kind == TY_POINTER || t->kind == TY_NIL || t->kind == TY_SET || t->kind == TY_PROC ||
           t->kind == TY_REAL;
}

/* Does a variable of this type hold something that must never be garbage (a pointer or
 * a procedure value)? Such locals are cleared when the procedure starts. */
static int has_pointer(const struct ob_type *t)
{
    switch (t->kind) {
    case TY_POINTER:
    case TY_PROC:
        return 1;
    case TY_ARRAY:
        return t->len > 0 && has_pointer(t->base);
    case TY_RECORD:
        for (; t != NULL; t = t->base) {
            for (const struct ob_obj *f = t->fields; f != NULL; f = f->next) {
                if (has_pointer(f->type)) {
                    return 1;
                }
            }
        }
        return 0;
    default:
        return 0;
    }
}

/* The record whose descriptor a type test against t compares with, or NULL. */
static const struct ob_type *test_record(const struct ob_type *t)
{
    if (t->kind == TY_POINTER) {
        t = t->base;
    }
    return t != NULL && t->kind == TY_RECORD ? t : NULL;
}

static int is_open_array(const struct ob_type *t) { return t->kind == TY_ARRAY && t->len < 0; }

/* The number of open dimensions of an open array type (ARRAY OF ARRAY OF T has two). */
static int open_dims(const struct ob_type *t)
{
    int n = 0;

    while (is_open_array(t)) {
        n++;
        t = t->base;
    }
    return n;
}

/* The type of the elements after all the open dimensions. */
static const struct ob_type *open_leaf(const struct ob_type *t)
{
    while (is_open_array(t)) {
        t = t->base;
    }
    return t;
}

static int is_aggregate(const struct ob_type *t)
{
    return t->kind == TY_ARRAY || t->kind == TY_RECORD;
}

static enum mop load_op(const struct ob_type *t) { return t->size == 1 ? M_LBU : M_LD; }
static enum mop store_op(const struct ob_type *t) { return t->size == 1 ? M_SB : M_SD; }

static const char *unsupported_name(const struct ob_type *t)
{
    switch (t->kind) {
    case TY_SET: return "SET";
    case TY_PROC: return "procedure variables";
    case TY_STRING: return "strings";
    case TY_ARRAY: return "array values";
    case TY_RECORD: return "record values";
    default: return "this type";
    }
}

static void need_scalar(struct gen *g, const struct ob_node *n, const struct ob_type *t)
{
    if (!is_scalar(t)) {
        fail(g, n, "%s are not supported by the code generator yet", unsupported_name(t));
    }
}

static int log2_exact(int64_t v) /* k if v == 2^k, else -1 */
{
    if (v > 0 && (v & (v - 1)) == 0) {
        int k = 0;

        while (((int64_t)1 << k) != v) {
            k++;
        }
        return k;
    }
    return -1;
}

/* ---- how many temporaries an expression needs ---- */

static int need(const struct ob_node *n);

static int max_int(int a, int b) { return a > b ? a : b; }

static int need_call(const struct ob_node *n)
{
    int m = 2;

    if (n->a->obj != NULL && n->a->obj->kind == O_STD) {
        const struct ob_node *a1 = n->b, *a2 = a1 != NULL ? a1->next : NULL;

        switch (n->a->obj->stdid) {
        case S_LSL:
        case S_ASR:
        case S_ROR:
            return max_int(need(a1), 1 + need(a2));
        default:
            return max_int(1, need(a1));
        }
    }
    for (const struct ob_node *a = n->b; a != NULL; a = a->next) {
        m = max_int(m, need(a));
    }
    if (n->a->obj == NULL || n->a->obj->kind != O_PROC) { /* the address to call is held meanwhile */
        m = max_int(need(n->a), 1 + m);
    }
    return m;
}

static int need(const struct ob_node *n)
{
    if (n == NULL || n->is_const) {
        return 1;
    }
    switch (n->kind) {
    case N_BINARY:
        if (n->op == T_IS) {
            return max_int(need(n->a), 2);
        }
        if (n->a->type != NULL && n->b->type != NULL && n->a->type->kind != TY_INT &&
            (n->a->type->kind == TY_STRING || n->a->type->kind == TY_ARRAY) &&
            (n->b->type->kind == TY_STRING || n->b->type->kind == TY_ARRAY)) {
            return 3; /* a call to the comparison helper; the operands are evaluated one at a time */
        }
        return max_int(need(n->a), 1 + need(n->b));
    case N_UNARY:
    case N_SELECT:
    case N_DEREF:
        return need(n->a);
    case N_GUARD: /* the pointer, its tag and a scratch register */
        return max_int(need(n->a), 3);
    case N_INDEX:
        return max_int(max_int(need(n->a), 1 + need(n->b)), 2);
    case N_CALL:
        return need_call(n);
    case N_SET: { /* the set so far, then a range needs two more */
        int m = 1;

        for (const struct ob_node *e = n->a; e != NULL; e = e->next) {
            m = max_int(m, 1 + need(e->a));
            if (e->b != NULL) {
                m = max_int(m, max_int(3, 2 + need(e->b)));
            }
        }
        return m;
    }
    default:
        return 1;
    }
}

static int has_call(const struct ob_node *n);

static int has_call_list(const struct ob_node *l)
{
    for (; l != NULL; l = l->next) {
        if (has_call(l)) {
            return 1;
        }
    }
    return 0;
}

static int has_call(const struct ob_node *n)
{
    if (n == NULL) {
        return 0;
    }
    if (n->kind == N_CALL && n->a->obj != NULL && n->a->obj->kind != O_STD) {
        return 1;
    }
    return has_call(n->a) || has_call_list(n->b);
}

/* ---- type descriptors and tests ---- */

static size_t tdesc_index(struct gen *g, const struct ob_type *rec)
{
    size_t cap;

    for (size_t i = 0; i < g->ntd; i++) {
        if (g->td[i].rec == rec) {
            return i;
        }
    }
    cap = g->tdcap;
    g->td = grow(g, g->td, &cap, g->ntd + 1, sizeof *g->td);
    g->tdcap = cap;
    g->td[g->ntd].rec = rec;
    g->td[g->ntd].pos = 0;
    return g->ntd++;
}

static uint64_t fnv1a(const char *s)
{
    uint64_t h = 14695981039346656037ull;

    for (; *s != '\0'; s++) {
        h = (h ^ (uint8_t)*s) * 1099511628211ull;
    }
    return h;
}

/* Where was the record type rec declared, as a name inside its module: "R" for TYPE R,
 * "P^" for the record in TYPE P = POINTER TO RECORD ..., "$v" for the type of a module
 * variable, "R.f" for an anonymous record in a field, "[]" for an element. key holds the
 * prefix on entry and the result on success. */
static int key_walk(const struct ob_type *t, const struct ob_type *rec, int root, char *key,
                    size_t cap)
{
    size_t n = strlen(key);

    if (!root && t->name != NULL) { /* a named type has its own declaration */
        return 0;
    }
    if (t == rec) {
        return 1;
    }
    switch (t->kind) {
    case TY_POINTER:
    case TY_ARRAY:
        if (t->base == NULL || n + 3 >= cap) {
            return 0;
        }
        strcat(key, t->kind == TY_POINTER ? "^" : "[]");
        if (key_walk(t->base, rec, 0, key, cap)) {
            return 1;
        }
        key[n] = '\0';
        return 0;
    case TY_RECORD:
        for (const struct ob_obj *f = t->fields; f != NULL; f = f->next) {
            if (n + strlen(f->name) + 2 >= cap) {
                continue;
            }
            strcat(key, ".");
            strcat(key, f->name);
            if (key_walk(f->type, rec, 0, key, cap)) {
                return 1;
            }
            key[n] = '\0';
        }
        return 0;
    default:
        return 0;
    }
}

/* The identity of a record type. */
static uint64_t record_identity(struct gen *g, const struct ob_type *rec)
{
    char text[600], key[400];
    const struct ob_node *m = rec->home;
    int found = 0;
    size_t cap;
    uint64_t id;

    for (size_t i = 0; i < g->nidc; i++) {
        if (g->idc[i].t == rec) {
            return g->idc[i].id;
        }
    }

    for (int pass = 0; pass < 2 && !found && m != NULL; pass++) {
        for (const struct ob_node *d = m->b; d != NULL && !found; d = d->next) {
            if ((pass == 0 && d->kind == N_TYPE) || (pass == 1 && d->kind == N_VAR)) {
                snprintf(key, sizeof key, "%s%s", pass == 1 ? "$" : "", d->name);
                found = key_walk(d->obj->type, rec, pass == 0, key, sizeof key);
            }
        }
    }
    if (!found) { /* a type nobody can name from outside (local to a procedure) */
        snprintf(key, sizeof key, "$anon%d", g->anon++);
    }
    snprintf(text, sizeof text, "%s.%s", m != NULL ? m->name : "?", key);
    id = fnv1a(text);
    cap = g->idccap;
    g->idc = grow(g, g->idc, &cap, g->nidc + 1, sizeof *g->idc);
    g->idccap = cap;
    g->idc[g->nidc].t = rec;
    g->idc[g->nidc].id = id;
    g->nidc++;
    return id;
}

#define MAX_CHAIN 64

/* The records from the root of rec's family down to rec itself. */
static int record_chain(struct gen *g, const struct ob_type *rec, const struct ob_type **chain)
{
    int n = 0;

    for (const struct ob_type *r = rec; r != NULL; r = r->base) {
        if (n == MAX_CHAIN) {
            fail(g, NULL, "the chain of record extensions is too long (at most %d)", MAX_CHAIN);
        }
        chain[n++] = r;
    }
    for (int i = 0; i < n / 2; i++) {
        const struct ob_type *t = chain[i];

        chain[i] = chain[n - 1 - i];
        chain[n - 1 - i] = t;
    }
    return n;
}

/* Load the address of the descriptor of record type rec into register r. */
static void emit_desc_addr(struct gen *g, int r, const struct ob_type *rec)
{
    size_t d = tdesc_index(g, rec), cap = g->drefcap;

    g->dref = grow(g, g->dref, &cap, g->ndref + 1, sizeof *g->dref);
    g->drefcap = cap;
    g->dref[g->ndref].at = g->n;
    g->dref[g->ndref].desc = d;
    g->dref[g->ndref].kind = 0;
    g->ndref++;
    emit(g, 0x17u | (unsigned)r << 7); /* auipc r, 0   (patched at the end) */
    addi_(g, r, r, 0);
}

/* Is the dynamic type whose descriptor `tag` points to rec, or an extension of it? Jumps to
 * ok if so and falls through if not. tag is not changed; x is clobbered. An extension of rec
 * has rec at the position that rec has in its own family (its depth), so the test is one
 * length check and one comparison. */
static void type_test(struct gen *g, int tag, int x, const struct ob_type *rec, int ok)
{
    const struct ob_type *chain[MAX_CHAIN];
    int n = record_chain(g, rec, chain), fail_label = new_label(g);

    mem_ins(g, M_LD, x, tag, 0); /* the length of the object's chain */
    emit_li(g, T5, n);
    bcc(g, BLT, x, T5, fail_label);
    mem_ins(g, M_LD, x, tag, 8 * n); /* its n-th identity (root = 1) */
    emit_li(g, T5, (int64_t)record_identity(g, rec));
    bcc(g, BEQ, x, T5, ok);
    bind(g, fail_label);
}

/* ---- imports ---- */

static char *dup_text(struct gen *g, const char *s)
{
    char *p = malloc(strlen(s) + 1);

    if (p == NULL) {
        fail(g, NULL, "out of memory");
    }
    return strcpy(p, s);
}

/* The slot (a data offset) in which the binder puts the address of an imported entity. */
static int64_t import_entry(struct gen *g, const struct ob_obj *obj, const char *lib,
                            const char *name, char *sig)
{
    size_t cap;
    struct gimp *m;

    for (size_t i = 0; obj != NULL && i < g->nimps; i++) {
        if (g->imps[i].obj == obj) {
            free(sig);
            return g->imps[i].slot;
        }
    }
    cap = g->impcap;
    g->imps = grow(g, g->imps, &cap, g->nimps + 1, sizeof *g->imps);
    g->impcap = cap;
    m = &g->imps[g->nimps++];
    m->obj = obj;
    m->lib = dup_text(g, lib);
    m->name = dup_text(g, name);
    m->sig = sig;
    m->slot = g->next_slot;
    g->next_slot += 8;
    return m->slot;
}

/* The slot of an imported procedure or variable. */
static int64_t import_slot(struct gen *g, const struct ob_obj *o)
{
    char *sig = ob_signature(o);

    if (sig == NULL) {
        fail(g, NULL, "out of memory");
    }
    return import_entry(g, o, o->home->name, o->name, sig);
}

static int is_imported(const struct gen *g, const struct ob_obj *o)
{
    return o->home != g->mod;
}

/* ---- variables ---- */

static struct loc frame_slot(struct gen *g, const struct ob_obj *o, int64_t off)
{
    struct loc l;

    if (o->level == g->level) {
        l.kind = L_FP;
        l.reg = S0;
        l.off = off;
        return l;
    }
    l.kind = L_REG;
    l.reg = alloc_temp(g);
    l.off = off;
    mem_ins(g, M_LD, l.reg, S0, SLOT_LINK);
    for (int k = g->level - o->level - 1; k > 0; k--) {
        mem_ins(g, M_LD, l.reg, l.reg, SLOT_LINK);
    }
    return l;
}

static struct loc loc_of(struct gen *g, struct ob_node *n);
static int gen_expr(struct gen *g, struct ob_node *n);

/* The literal behind a string constant: the literal itself or a CONST that names one. */
static const struct ob_node *string_lit(const struct ob_node *n)
{
    if (n->kind == N_STRING) {
        return n;
    }
    if (n->kind == N_IDENT && n->obj != NULL && n->obj->kind == O_CONST && n->obj->cnode != NULL &&
        n->type != NULL && n->type->kind == TY_STRING) {
        return n->obj->cnode;
    }
    return NULL;
}

static int proc_label(struct gen *g, struct ob_obj *o);

/* Load the address of procedure o into register r: its entry in this module, or what the
 * binder put in its import slot. */
static void emit_proc_addr(struct gen *g, int r, struct ob_obj *o)
{
    if (is_imported(g, o)) {
        struct loc slot = {L_DATA, 0, import_slot(g, o)};

        mem(g, M_LD, r, &slot);
    } else {
        size_t cap = g->drefcap;

        g->dref = grow(g, g->dref, &cap, g->ndref + 1, sizeof *g->dref);
        g->drefcap = cap;
        g->dref[g->ndref].at = g->n;
        g->dref[g->ndref].desc = (size_t)proc_label(g, o);
        g->dref[g->ndref].kind = 2;
        g->ndref++;
        emit(g, 0x17u | (unsigned)r << 7); /* auipc r, 0   (patched at the end) */
        addi_(g, r, r, 0);
    }
}

/* Load the address of string literal lit (in the code) into register r. */
static void emit_str_addr(struct gen *g, int r, const struct ob_node *lit)
{
    size_t k, cap = g->drefcap, scap = g->strcap;

    for (k = 0; k < g->nstrs; k++) {
        if (g->strs[k].len == lit->len && memcmp(g->strs[k].text, lit->name, lit->len) == 0) {
            break;
        }
    }
    if (k == g->nstrs) {
        g->strs = grow(g, g->strs, &scap, g->nstrs + 1, sizeof *g->strs);
        g->strcap = scap;
        g->strs[k].text = lit->name;
        g->strs[k].len = lit->len;
        g->strs[k].pos = 0;
        g->nstrs++;
    }
    g->dref = grow(g, g->dref, &cap, g->ndref + 1, sizeof *g->dref);
    g->drefcap = cap;
    g->dref[g->ndref].at = g->n;
    g->dref[g->ndref].desc = k;
    g->dref[g->ndref].kind = 1;
    g->ndref++;
    emit(g, 0x17u | (unsigned)r << 7); /* auipc r, 0   (patched at the end) */
    addi_(g, r, r, 0);
}

static struct loc loc_ident(struct gen *g, struct ob_node *n)
{
    struct ob_obj *o = n->obj;
    struct loc l;

    if (o == NULL || (o->kind != O_VAR && o->kind != O_PARAM)) {
        fail(g, n, "%s is not a variable", n->name);
    }
    if (o->level == 0 && is_imported(g, o)) { /* the slot holds the variable's address */
        struct loc slot = {L_DATA, 0, import_slot(g, o)};

        l.kind = L_REG;
        l.reg = alloc_temp(g);
        l.off = 0;
        mem(g, M_LD, l.reg, &slot);
        return l;
    }
    if (o->level == 0) {
        l.kind = L_DATA;
        l.reg = 0;
        l.off = o->addr;
        return l;
    }
    l = frame_slot(g, o, o->addr);
    if (o->ind) {
        int r = l.kind == L_REG ? l.reg : alloc_temp(g);

        mem(g, M_LD, r, &l);
        l.kind = L_REG;
        l.reg = r;
        l.off = 0;
    }
    return l;
}

/* The length slot of an open array parameter, loaded into register r. */
static void load_open_dim(struct gen *g, struct ob_node *id, int extra, int r)
{
    struct ob_obj *o;
    struct loc l;
    int depth = extra;

    while (id->kind == N_INDEX) { /* a row of an open array: the next dimension's length */
        id = id->a;
        depth++;
    }
    o = id->obj;
    if (id->kind != N_IDENT || o == NULL || o->kind != O_PARAM) {
        fail(g, id, "this open array cannot be used here");
    }
    l = frame_slot(g, o, o->addr + 8 + 8 * depth);
    mem(g, M_LD, r, &l);
    loc_free(g, &l);
}

static void load_open_len(struct gen *g, struct ob_node *id, int r)
{
    load_open_dim(g, id, 0, r);
}

static struct loc loc_index(struct gen *g, struct ob_node *n)
{
    struct ob_type *at = n->a->type;
    struct ob_node *ix = n->b;
    int64_t es = at->base->size;
    struct loc l;
    int ri, k;

    l = loc_of(g, n->a);
    if (ix->is_const && !is_open_array(at)) { /* the checker has verified the range */
        l.off += ix->cval * es;
        return l;
    }
    {
        int pushed = 0;

        if (l.kind == L_REG) {
            pushed = make_room(g, l.reg, need(ix));
        }
        ri = gen_expr(g, ix);
        if (pushed) {
            l.reg = pop_temp(g);
        }
    }
    if (is_open_array(at)) {
        load_open_len(g, n->a, T5);
        check(g, BLTU, ri, T5, TRAP_INDEX);
    } else {
        emit_li(g, T5, at->len);
        check(g, BLTU, ri, T5, TRAP_INDEX);
    }
    if (is_open_array(at->base)) { /* a row: the lengths of the dimensions below, times the element */
        int nd = open_dims(at->base);

        for (int j = 1; j <= nd; j++) {
            load_open_dim(g, n->a, j, T5);
            mul_(g, ri, ri, T5);
        }
        es = open_leaf(at)->size;
    }
    k = log2_exact(es);
    if (k > 0) {
        slli_(g, ri, ri, k);
    } else if (k < 0) {
        emit_li(g, T5, es);
        mul_(g, ri, ri, T5);
    }
    {
        int ra = loc_addr(g, &l);

        add_(g, temp_index(ra) < temp_index(ri) ? ra : ri, ra, ri); /* into the lower one */
        l.kind = L_REG;
        l.reg = release_to_lower(g, ra, ri);
        l.off = 0;
    }
    return l;
}

/* r(T) where r is a VAR record parameter: its hidden tag must be T or an extension. */
static void guard_record(struct gen *g, struct ob_node *n)
{
    int t = alloc_temp(g), x, ok = new_label(g);

    load_open_len(g, n->a, t); /* the hidden word after the address */
    x = alloc_temp(g);
    type_test(g, t, x, n->type, ok);
    trap_to(g, TRAP_GUARD);
    bind(g, ok);
    free_temp(g, x);
    free_temp(g, t);
}

static struct loc loc_of(struct gen *g, struct ob_node *n)
{
    struct loc l;

    switch (n->kind) {
    case N_STRING:
        l.kind = L_REG;
        l.reg = alloc_temp(g);
        l.off = 0;
        emit_str_addr(g, l.reg, n);
        return l;
    case N_IDENT:
        if (string_lit(n) != NULL) {
            l.kind = L_REG;
            l.reg = alloc_temp(g);
            l.off = 0;
            emit_str_addr(g, l.reg, string_lit(n));
            return l;
        }
        return loc_ident(g, n);
    case N_SELECT:
        l = loc_of(g, n->a);
        l.off += n->obj->val;
        return l;
    case N_INDEX:
        return loc_index(g, n);
    case N_DEREF: { /* the pointer value is the address of the record; NIL traps */
        int r = gen_expr(g, n->a);

        check(g, BNE, r, ZERO, TRAP_NIL);
        l.kind = L_REG;
        l.reg = r;
        l.off = 0;
        return l;
    }
    case N_GUARD: /* r(T) on a VAR record parameter: check, then it is r itself */
        guard_record(g, n);
        return loc_of(g, n->a);
    default:
        fail(g, n, "a variable is expected");
    }
    return l;
}

/* ---- expressions ---- */

static void gen_branch(struct gen *g, struct ob_node *n, int sense, int label);

static void eval_pair(struct gen *g, struct ob_node *a, struct ob_node *b, int *ra, int *rb)
{
    int pushed;

    *ra = gen_expr(g, a);
    pushed = make_room(g, *ra, need(b));
    *rb = gen_expr(g, b);
    if (pushed) {
        *ra = pop_temp(g);
    }
}

/* The value of n, converted for assignment to something of type target: an INTEGER
 * that goes into a BYTE is range checked. */
static int gen_expr_conv(struct gen *g, struct ob_node *n, const struct ob_type *target)
{
    int r = gen_expr(g, n);

    if (target->kind == TY_BYTE && n->type->kind == TY_INT && !n->is_const) {
        emit_li(g, T5, 256);
        check(g, BLTU, r, T5, TRAP_RANGE);
    }
    return r;
}

static int relation_ok(const struct ob_node *n)
{
    return is_scalar(n->a->type) && is_scalar(n->b->type);
}

/* (cc, swap): the branch that is taken when "a op b" holds. */
static void relation_branch(int op, int negate, unsigned *cc, int *swap)
{
    if (negate) {
        op = op == T_EQ ? T_HASH : op == T_HASH ? T_EQ : op == T_LT ? T_GE : op == T_GE ? T_LT
           : op == T_GT ? T_LE : T_GT;
    }
    *swap = 0;
    switch (op) {
    case T_EQ: *cc = BEQ; break;
    case T_HASH: *cc = BNE; break;
    case T_LT: *cc = BLT; break;
    case T_GE: *cc = BGE; break;
    case T_GT: *cc = BLT; *swap = 1; break;
    default: *cc = BGE; *swap = 1; break; /* T_LE */
    }
}

static int is_relation(int op)
{
    return op == T_EQ || op == T_HASH || op == T_LT || op == T_LE || op == T_GT || op == T_GE;
}

static int gen_subset_test(struct gen *g, struct ob_node *n, int *l, int *r);
static int gen_call(struct gen *g, struct ob_node *n, int want);

static int is_charseq_type(const struct ob_type *t)
{
    return t->kind == TY_STRING || (t->kind == TY_ARRAY && t->base != NULL && t->base->kind == TY_CHAR);
}

static int is_str_relation(const struct ob_node *n)
{
    return n->kind == N_BINARY && is_relation(n->op) && is_charseq_type(n->a->type) && is_charseq_type(n->b->type);
}

static struct ob_node *new_node(struct gen *g, enum ob_nkind kind, const struct ob_node *like)
{
    struct ob_node *n = calloc(1, sizeof *n);
    size_t cap = g->tmpncap;

    if (n == NULL) {
        fail(g, like, "out of memory");
    }
    g->tmpn = grow(g, g->tmpn, &cap, g->ntmpn + 1, sizeof *g->tmpn);
    g->tmpncap = cap;
    g->tmpn[g->ntmpn++] = n;
    n->kind = kind;
    if (like != NULL) {
        n->line = like->line;
        n->col = like->col;
    }
    return n;
}

/* The two made-up procedures: Cmp(a, b: ARRAY OF CHAR): INTEGER (-1, 0 or 1) and
 * Copy(x: ARRAY OF CHAR; VAR v: ARRAY OF CHAR). */
static void setup_helpers(struct gen *g)
{
    if (g->helpers_ready) {
        return;
    }
    g->helpers_ready = 1;
    g->open_char.kind = TY_ARRAY;
    g->open_char.base = &ob_ty_char;
    g->open_char.len = -1;
    g->open_char.align = 1;
    g->cmp_p1.kind = g->cmp_p2.kind = g->copy_p1.kind = g->copy_p2.kind = O_PARAM;
    g->cmp_p1.type = g->cmp_p2.type = g->copy_p1.type = g->copy_p2.type = &g->open_char;
    g->copy_p2.is_var = 1;
    g->cmp_p1.next = &g->cmp_p2;
    g->copy_p1.next = &g->copy_p2;
    g->cmp_type.kind = TY_PROC;
    g->cmp_type.base = &ob_ty_int;
    g->cmp_type.fields = &g->cmp_p1;
    g->copy_type.kind = TY_PROC;
    g->copy_type.fields = &g->copy_p1;
    g->cmp_proc.kind = O_PROC;
    g->cmp_proc.type = &g->cmp_type;
    g->cmp_proc.home = (struct ob_node *)g->mod;
    g->copy_proc.kind = O_PROC;
    g->copy_proc.type = &g->copy_type;
    g->copy_proc.home = (struct ob_node *)g->mod;
}

/* A call of helper `proc` (with result type `result`) on copies of the nodes a and b. */
static struct ob_node *helper_call(struct gen *g, struct ob_obj *proc, struct ob_type *ptype,
                                   const struct ob_node *a, const struct ob_node *b, const struct ob_node *like)
{
    struct ob_node *callee = new_node(g, N_IDENT, like), *call = new_node(g, N_CALL, like);
    struct ob_node *ca = new_node(g, a->kind, like), *cb = new_node(g, b->kind, like);

    *ca = *a;
    *cb = *b;
    ca->next = cb;
    cb->next = NULL;
    callee->obj = proc;
    callee->type = ptype;
    call->a = callee;
    call->b = ca;
    call->type = ptype->base;
    return call;
}

/* A string relation, rewritten (in a copy) as Cmp(a, b) <op> 0. */
static struct ob_node lower_string_relation(struct gen *g, const struct ob_node *n)
{
    struct ob_node low = *n;
    struct ob_node *zero = new_node(g, N_INT, n);

    setup_helpers(g);
    g->cmp_used = 1;
    zero->type = &ob_ty_int;
    zero->is_const = 1;
    low.a = helper_call(g, &g->cmp_proc, &g->cmp_type, n->a, n->b, n);
    low.b = zero;
    return low;
}

static int gen_relation_value(struct gen *g, struct ob_node *n)
{
    if (is_str_relation(n)) {
        struct ob_node low = lower_string_relation(g, n);

        return gen_relation_value(g, &low);
    }
    int l, r;

    if (!relation_ok(n)) {
        fail(g, n, "this comparison is not supported by the code generator yet");
    }
    if (n->a->type->kind == TY_SET && (n->op == T_LE || n->op == T_GE)) {
        (void)gen_subset_test(g, n, &l, &r);
        sltiu_(g, l, l, 1);
        return fin2(g, l, r);
    }
    eval_pair(g, n->a, n->b, &l, &r);
    if (n->a->type->kind == TY_REAL) { /* IEEE: every comparison with a NaN is false, except # */
        fmv_d_x(g, 0, l);
        fmv_d_x(g, 1, r);
        switch (n->op) {
        case T_EQ: fcmp_d(g, 2, l, 0, 1); break;
        case T_HASH:
            fcmp_d(g, 2, l, 0, 1);
            xori_(g, l, l, 1);
            break;
        case T_LT: fcmp_d(g, 1, l, 0, 1); break;
        case T_GT: fcmp_d(g, 1, l, 1, 0); break;
        case T_LE: fcmp_d(g, 0, l, 0, 1); break;
        default: fcmp_d(g, 0, l, 1, 0); break; /* T_GE */
        }
        return fin2(g, l, r);
    }
    switch (n->op) {
    case T_EQ:
        sub_(g, l, l, r);
        sltiu_(g, l, l, 1);
        break;
    case T_HASH:
        sub_(g, l, l, r);
        sltu_(g, l, ZERO, l);
        break;
    case T_LT:
        slt_(g, l, l, r);
        break;
    case T_GT:
        slt_(g, l, r, l);
        break;
    case T_LE:
        slt_(g, l, r, l);
        xori_(g, l, l, 1);
        break;
    default: /* T_GE */
        slt_(g, l, l, r);
        xori_(g, l, l, 1);
        break;
    }
    return fin2(g, l, r);
}

/* A set element must be 0..63: a run time check for a value that is not a constant. */
static void check_element(struct gen *g, int r)
{
    emit_li(g, T5, 64);
    check(g, BLTU, r, T5, TRAP_RANGE);
}

/* The value of a set constructor {a, b..c, ...} that is not constant. */
static int gen_set(struct gen *g, struct ob_node *n)
{
    int r = alloc_temp(g);

    emit_li(g, r, 0);
    for (struct ob_node *e = n->a; e != NULL; e = e->next) {
        int x, y, pushed;

        x = gen_expr(g, e->a);
        check_element(g, x);
        if (e->b == NULL) {
            emit_li(g, T5, 1);
            sll_(g, T5, T5, x);
            or_(g, r, r, T5);
            free_temp(g, x);
            continue;
        }
        pushed = make_room(g, x, need(e->b));
        y = gen_expr(g, e->b);
        if (pushed) {
            x = pop_temp(g);
        }
        check_element(g, y);
        {
            int skip = new_label(g);

            bcc(g, BLT, y, x, skip); /* hi < lo: nothing */
            emit_li(g, T5, -1);
            sll_(g, x, T5, x);       /* bits lo..63 */
            emit_li(g, T5, 63);
            sub_(g, y, T5, y);
            emit_li(g, T5, -1);
            srl_(g, y, T5, y);       /* bits 0..hi */
            and_(g, x, x, y);
            or_(g, r, r, x);
            bind(g, skip);
        }
        free_temp(g, release_to_lower(g, x, y));
    }
    return r;
}

/* x IN s as 0 or 1. */
static int gen_in(struct gen *g, struct ob_node *n)
{
    int l, r;

    eval_pair(g, n->a, n->b, &l, &r);
    sltiu_(g, T5, l, 64); /* an element outside 0..63 is in no set */
    srl_(g, l, r, l);
    andi_(g, l, l, 1);
    and_(g, l, l, T5);
    return fin2(g, l, r);
}

/* For a <= b (or a >= b) on sets: a register that is 0 if it holds, from a & ~b (b & ~a). */
static int gen_subset_test(struct gen *g, struct ob_node *n, int *l, int *r)
{
    eval_pair(g, n->a, n->b, l, r);
    if (n->op == T_LE) { /* l & ~r */
        xori_(g, T5, *r, -1);
        and_(g, *l, *l, T5);
    } else {             /* r & ~l */
        xori_(g, T5, *l, -1);
        and_(g, *l, *r, T5);
    }
    return *l;
}

static void gen_divmod(struct gen *g, int op, int l, int r)
{
    if (op == T_DIV) {
        rem_(g, T5, l, r);
        div_(g, l, l, r);
        srai_(g, T5, T5, 63);
        add_(g, l, l, T5);
    } else {
        rem_(g, l, l, r);
        srai_(g, T5, l, 63);
        and_(g, T5, T5, r);
        add_(g, l, l, T5);
    }
}

static int gen_binary(struct gen *g, struct ob_node *n)
{
    int op = n->op, l, r;
    struct ob_node *a = n->a, *b = n->b;

    if (op == T_AMP || op == T_OR || op == T_IS || is_relation(op)) {
        if (is_relation(op)) {
            return gen_relation_value(g, n);
        } else {
            int lf = new_label(g), le = new_label(g);

            gen_branch(g, n, 0, lf);
            r = alloc_temp(g);
            emit_li(g, r, 1);
            jump(g, le);
            bind(g, lf);
            emit_li(g, r, 0);
            bind(g, le);
            return r;
        }
    }
    if (op == T_IN) {
        return gen_in(g, n);
    }
    if (n->type->kind == TY_SET) {
        eval_pair(g, a, b, &l, &r);
        switch (op) {
        case T_PLUS:
            or_(g, l, l, r);
            break;
        case T_STAR:
            and_(g, l, l, r);
            break;
        case T_SLASH:
            xor_(g, l, l, r);
            break;
        default: /* difference: l & ~r */
            xori_(g, T5, r, -1);
            and_(g, l, l, T5);
            break;
        }
        return fin2(g, l, r);
    }
    if (n->type->kind == TY_REAL) {
        eval_pair(g, a, b, &l, &r);
        real_op(g, op == T_PLUS ? FADD : op == T_MINUS ? FSUB : op == T_STAR ? FMUL : FDIV, l, r);
        return fin2(g, l, r);
    }
    if (n->type->kind != TY_INT) {
        fail(g, n, "this operation is not supported by the code generator yet");
    }
    if (b->is_const) {
        int64_t c = b->cval;

        switch (op) {
        case T_PLUS:
        case T_MINUS: {
            int64_t d = op == T_PLUS ? c : (int64_t)(0 - (uint64_t)c);

            if (fits12(d)) {
                l = gen_expr(g, a);
                addi_(g, l, l, d);
                return l;
            }
            break;
        }
        case T_STAR: {
            int k = log2_exact(c);

            if (k >= 0) {
                l = gen_expr(g, a);
                if (k > 0) {
                    slli_(g, l, l, k);
                }
                return l;
            }
            break;
        }
        case T_DIV:
        case T_MOD: {
            int k = log2_exact(c);

            l = gen_expr(g, a);
            if (k >= 0) { /* floor division by 2^k is an arithmetic shift */
                if (op == T_DIV) {
                    if (k > 0) {
                        srai_(g, l, l, k);
                    }
                } else if (k == 0) {
                    addi_(g, l, ZERO, 0);
                } else if (k <= 11) {
                    andi_(g, l, l, ((int64_t)1 << k) - 1);
                } else {
                    slli_(g, l, l, 64 - k);
                    srli_(g, l, l, 64 - k);
                }
                return l;
            }
            r = alloc_temp(g);
            emit_li(g, r, c); /* positive: the checker rejects other constant divisors */
            gen_divmod(g, op, l, r);
            free_temp(g, r);
            return l;
        }
        }
    }
    eval_pair(g, a, b, &l, &r);
    switch (op) {
    case T_PLUS: add_(g, l, l, r); break;
    case T_MINUS: sub_(g, l, l, r); break;
    case T_STAR: mul_(g, l, l, r); break;
    default: /* DIV, MOD: the divisor must be positive */
        check(g, BLT, ZERO, r, TRAP_DIVIDE);
        gen_divmod(g, op, l, r);
        break;
    }
    return fin2(g, l, r);
}

static int gen_std_func(struct gen *g, struct ob_node *n)
{
    struct ob_node *a1 = n->b, *a2 = a1 != NULL ? a1->next : NULL;
    int r, l;

    switch (n->a->obj->stdid) {
    case S_FLT:
        r = gen_expr(g, a1);
        fcvt_d_l(g, 0, r);
        fmv_x_d(g, r, 0);
        return r;
    case S_FLOOR: /* rounds down; a value that does not fit sets the invalid flag: range trap */
        r = gen_expr(g, a1);
        csr_clear_fflags(g);
        fmv_d_x(g, 0, r);
        fcvt_l_d(g, r, 0, RM_RDN);
        csr_read_fflags(g, T5);
        andi_(g, T5, T5, 16);
        check(g, BEQ, T5, ZERO, TRAP_RANGE);
        return r;
    case S_ABS:
        r = gen_expr(g, a1);
        if (a1->type->kind == TY_REAL) { /* clear the sign bit */
            slli_(g, r, r, 1);
            srli_(g, r, r, 1);
            return r;
        }
        srai_(g, T5, r, 63);
        xor_(g, r, r, T5);
        sub_(g, r, r, T5);
        return r;
    case S_ODD:
        r = gen_expr(g, a1);
        andi_(g, r, r, 1);
        return r;
    case S_LEN:
        r = alloc_temp(g);
        load_open_dim(g, a1, a2 != NULL ? (int)a2->cval : 0, r);
        return r;
    case S_ORD:
        return gen_expr(g, a1);
    case S_CHR:
        r = gen_expr(g, a1);
        emit_li(g, T5, 256);
        check(g, BLTU, r, T5, TRAP_RANGE);
        return r;
    case S_LSL:
    case S_ASR:
    case S_ROR: {
        int id = n->a->obj->stdid;

        if (a2->is_const) {
            int c = (int)(a2->cval & 63);

            r = gen_expr(g, a1);
            if (id == S_LSL) {
                slli_(g, r, r, c);
            } else if (id == S_ASR) {
                srai_(g, r, r, c);
            } else if (c != 0) {
                slli_(g, T5, r, 64 - c);
                srli_(g, r, r, c);
                or_(g, r, r, T5);
            }
            return r;
        }
        eval_pair(g, a1, a2, &l, &r);
        if (id == S_LSL) {
            sll_(g, l, l, r);
        } else if (id == S_ASR) {
            sra_(g, l, l, r);
        } else {
            sub_(g, T5, ZERO, r);
            sll_(g, T5, l, T5);
            srl_(g, l, l, r);
            or_(g, l, l, T5);
        }
        return fin2(g, l, r);
    }
    default:
        fail(g, n, "%s is not supported by the code generator yet", n->a->obj->name);
    }
    return 0;
}

static int proc_label(struct gen *g, struct ob_obj *o)
{
    if (o->label == 0) {
        o->label = new_label(g) + 1;
    }
    return o->label - 1;
}

/* One argument as one or two values in registers (an open array is address and length). */
static int arg_values(struct gen *g, const struct ob_obj *f, struct ob_node *a, int *rv)
{
    const struct ob_type *ft = f->type;
    int *r0 = &rv[0], *r1 = &rv[1];
    struct loc l;

    if (is_open_array(ft)) {
        int nd = open_dims(ft);
        const struct ob_type *t = a->type;

        l = loc_of(g, a);
        *r0 = loc_addr(g, &l);
        for (int j = 0; j < nd; j++) {
            rv[1 + j] = alloc_temp(g);
            if (is_open_array(t)) {
                load_open_dim(g, a, j, rv[1 + j]);
            } else if (t->kind == TY_STRING) { /* the characters and the NUL */
                emit_li(g, rv[1 + j], t->len + 1);
            } else {
                emit_li(g, rv[1 + j], t->len);
            }
            if (t->kind == TY_ARRAY) {
                t = t->base;
            }
        }
        return 1 + nd;
    }
    if (f->is_var && ft->kind == TY_RECORD) { /* the address, and the dynamic type as a tag */
        const struct ob_node *src = a;

        while (src->kind == N_GUARD) { /* r(T) has the dynamic type of r */
            src = src->a;
        }
        l = loc_of(g, a);
        *r0 = loc_addr(g, &l);
        *r1 = alloc_temp(g);
        if (src->kind == N_DEREF) { /* a heap object: the tag is in its header */
            mem_ins(g, M_LD, *r1, *r0, -HEADER);
        } else if (src->kind == N_IDENT && src->obj != NULL && src->obj->kind == O_PARAM &&
                   src->obj->is_var) { /* the tag that was passed in */
            load_open_len(g, (struct ob_node *)src, *r1);
        } else { /* a record variable, field or element: its type is its declared type */
            emit_desc_addr(g, *r1, a->type);
        }
        return 2;
    }
    if (f->is_var || is_aggregate(ft)) {
        l = loc_of(g, a);
        *r0 = loc_addr(g, &l);
        return 1;
    }
    *r0 = gen_expr_conv(g, a, ft);
    return 1;
}

/* A VAR record parameter has a hidden second word, the tag of the record's dynamic type. */
static int param_regs(const struct ob_obj *f)
{
    if (is_open_array(f->type)) {
        return 1 + open_dims(f->type);
    }
    return f->is_var && f->type->kind == TY_RECORD ? 2 : 1;
}

static int gen_call(struct gen *g, struct ob_node *n, int want)
{
    struct ob_node *callee = n->a, *a = n->b;
    struct ob_obj *o = callee->obj, *f;
    const struct ob_type *pt;
    int nregs = 0, block, bsize, i = 0, r, cr = -1;

    if (o != NULL && o->kind == O_PROC) {
        pt = o->type;
    } else { /* a procedure variable (or a field, an element...): its value is the address to call */
        pt = callee->type;
        o = NULL;
        cr = gen_expr(g, callee);
        check(g, BNE, cr, ZERO, TRAP_NIL);
    }
    for (f = pt->fields; f != NULL; f = f->next) {
        nregs += param_regs(f); /* at most MAX_ARG_REGS: the procedure itself was generated first */
    }
    block = nregs > 0 && has_call_list(n->b);
    bsize = (nregs * 8 + 15) & ~15;
    if (block) {
        addi_(g, SP, SP, -bsize);
    }
    for (f = pt->fields; f != NULL; f = f->next, a = a->next) {
        int rv[MAX_ARG_REGS], cnt = arg_values(g, f, a, rv);

        for (int j = 0; j < cnt; j++) {
            if (block) {
                mem_ins(g, M_SD, rv[j], SP, 8 * (i + j));
            } else {
                mv_(g, A0 + i + j, rv[j]);
            }
        }
        for (int j = cnt - 1; j >= 0; j--) {
            free_temp(g, rv[j]);
        }
        i += cnt;
    }
    if (block) {
        for (i = 0; i < nregs; i++) {
            mem_ins(g, M_LD, A0 + i, SP, 8 * i);
        }
        addi_(g, SP, SP, bsize);
    }
    if (cr >= 0) {
        mv_(g, T5, cr);
    }
    for (i = 0; i < g->depth; i++) { /* live temporaries survive the call in the frame */
        mem_ins(g, M_SD, pool[i], S0, SLOT_SPILL(i));
    }
    if (o != NULL && o->level > 0) { /* the static link: the frame of the procedure that encloses o */
        mv_(g, T5, S0);
        for (i = g->level - o->level; i > 0; i--) {
            mem_ins(g, M_LD, T5, T5, SLOT_LINK);
        }
    }
    if (cr >= 0) {
        emit(g, enc_i(0x67, 0, RA, T5, 0)); /* jalr ra, 0(t5) */
    } else if (is_imported(g, o)) { /* through the slot the binder filled in */
        struct loc slot = {L_DATA, 0, import_slot(g, o)};

        mem(g, M_LD, T5, &slot);
        emit(g, enc_i(0x67, 0, RA, T5, 0)); /* jalr ra, 0(t5) */
    } else {
        call_label(g, proc_label(g, o));
    }
    for (i = 0; i < g->depth; i++) {
        mem_ins(g, M_LD, pool[i], S0, SLOT_SPILL(i));
    }
    if (cr >= 0) {
        free_temp(g, cr);
    }
    if (!want) {
        return -1;
    }
    r = alloc_temp(g);
    mv_(g, r, A0);
    return r;
}

/* Jump to label if "a IS T" has the value `sense`; fall through if not. A NIL pointer is
 * not of any type, so the test is false for it. */
static void gen_is(struct gen *g, struct ob_node *n, int sense, int label)
{
    struct ob_node *a = n->a;
    const struct ob_type *rec = test_record(n->b->type);
    int ptr = a->type->kind == TY_POINTER, r, x, after;

    if (ptr) {
        r = gen_expr(g, a);
    } else {
        r = alloc_temp(g);
        load_open_len(g, a, r);
    }
    if (rec == NULL) { /* the type tested for is the static type: only NIL fails */
        bcc(g, sense ? BNE : BEQ, r, ZERO, label);
        free_temp(g, r);
        return;
    }
    after = new_label(g);
    if (ptr) {
        bcc(g, BEQ, r, ZERO, sense ? after : label);
        mem_ins(g, M_LD, r, r, -HEADER);
    }
    x = alloc_temp(g);
    type_test(g, r, x, rec, sense ? label : after);
    if (!sense) {
        jump(g, label);
    }
    bind(g, after);
    free_temp(g, x);
    free_temp(g, r);
}

/* p(T) for a pointer: p itself, after checking its dynamic type. NIL passes (and traps
 * when it is dereferenced). */
static int gen_guard_value(struct gen *g, struct ob_node *n)
{
    const struct ob_type *rec = test_record(n->type);
    int r = gen_expr(g, n->a), t, x, ok;

    if (rec == NULL) {
        return r;
    }
    ok = new_label(g);
    bcc(g, BEQ, r, ZERO, ok);
    t = alloc_temp(g);
    mem_ins(g, M_LD, t, r, -HEADER);
    x = alloc_temp(g);
    type_test(g, t, x, rec, ok);
    trap_to(g, TRAP_GUARD);
    bind(g, ok);
    free_temp(g, x);
    free_temp(g, t);
    return r;
}

static int gen_expr(struct gen *g, struct ob_node *n)
{
    int r;

    if (n->kind == N_NIL) {
        r = alloc_temp(g);
        addi_(g, r, ZERO, 0);
        return r;
    }
    if (n->is_const) {
        need_scalar(g, n, n->type);
        r = alloc_temp(g);
        emit_li(g, r, n->cval);
        return r;
    }
    switch (n->kind) {
    case N_SET:
        return gen_set(g, n);
    case N_GUARD:
        if (n->type->kind != TY_POINTER) {
            fail(g, n, "record values are not supported by the code generator yet");
        }
        return gen_guard_value(g, n);
    case N_IDENT:
    case N_SELECT:
    case N_INDEX:
    case N_DEREF: {
        struct loc l;

        if ((n->kind == N_IDENT || n->kind == N_SELECT) && n->obj != NULL && n->obj->kind == O_PROC) {
            r = alloc_temp(g); /* a procedure used as a value: its address */
            emit_proc_addr(g, r, n->obj);
            return r;
        }
        need_scalar(g, n, n->type);
        l = loc_of(g, n);
        r = l.kind == L_REG ? l.reg : alloc_temp(g);
        mem(g, load_op(n->type), r, &l);
        return r;
    }
    case N_UNARY:
        need_scalar(g, n, n->type);
        r = gen_expr(g, n->a);
        if (n->op == T_MINUS && n->type->kind == TY_SET) {
            xori_(g, r, r, -1);
        } else if (n->op == T_MINUS && n->type->kind == TY_REAL) { /* flip the sign bit */
            addi_(g, T5, ZERO, 1);
            slli_(g, T5, T5, 63);
            xor_(g, r, r, T5);
        } else if (n->op == T_MINUS) {
            sub_(g, r, ZERO, r);
        } else if (n->op == T_TILDE) {
            xori_(g, r, r, 1);
        }
        return r;
    case N_BINARY:
        return gen_binary(g, n);
    case N_CALL:
        if (n->a->obj != NULL && n->a->obj->kind == O_STD) {
            return gen_std_func(g, n);
        }
        return gen_call(g, n, 1);
    default:
        fail(g, n, "this expression is not supported by the code generator yet");
    }
    return 0;
}

/* Jump to label if the boolean expression n has the value `sense`; fall through if not. */
static void gen_branch(struct gen *g, struct ob_node *n, int sense, int label)
{
    int l, r;

    if (n->is_const) {
        if ((n->cval != 0) == sense) {
            jump(g, label);
        }
        return;
    }
    if (n->kind == N_UNARY && n->op == T_TILDE) {
        gen_branch(g, n->a, !sense, label);
        return;
    }
    if (n->kind == N_BINARY && n->op == T_IS) {
        gen_is(g, n, sense, label);
        return;
    }
    if (n->kind == N_BINARY && (n->op == T_AMP || n->op == T_OR)) {
        int is_and = n->op == T_AMP;

        if (is_and != sense) { /* both operands decide the same way: AND false, OR true */
            gen_branch(g, n->a, sense, label);
            gen_branch(g, n->b, sense, label);
        } else {
            int skip = new_label(g);

            gen_branch(g, n->a, !sense, skip);
            gen_branch(g, n->b, sense, label);
            bind(g, skip);
        }
        return;
    }
    if (is_str_relation(n)) {
        struct ob_node low = lower_string_relation(g, n);

        gen_branch(g, &low, sense, label);
        return;
    }
    /* a comparison of REALs is computed as a value: negating "a < b" into "a >= b" would be
       wrong for a NaN */
    if (n->kind == N_BINARY && is_relation(n->op) && n->a->type->kind != TY_REAL) {
        unsigned cc;
        int swap;

        if (!relation_ok(n)) {
            fail(g, n, "this comparison is not supported by the code generator yet");
        }
        if (n->a->type->kind == TY_SET && (n->op == T_LE || n->op == T_GE)) {
            (void)gen_subset_test(g, n, &l, &r);
            bcc(g, sense ? BEQ : BNE, l, ZERO, label); /* it holds if the register is 0 */
            free_temp(g, release_to_lower(g, l, r));
            return;
        }
        eval_pair(g, n->a, n->b, &l, &r);
        relation_branch(n->op, !sense, &cc, &swap);
        bcc(g, cc, swap ? r : l, swap ? l : r, label);
        free_temp(g, release_to_lower(g, l, r));
        return;
    }
    r = gen_expr(g, n);
    bcc(g, sense ? BNE : BEQ, r, ZERO, label);
    free_temp(g, r);
}

/* ---- copying memory ---- */

/* Copy `size` bytes from src to dst (both registers, both clobbered). */
static void copy_const(struct gen *g, int dst, int src, int64_t size, int64_t align)
{
    int word = align >= 8 && size % 8 == 0;
    int step = word ? 8 : 1;

    if (size <= (word ? 64 : 16)) {
        for (int64_t k = 0; k < size; k += step) {
            mem_ins(g, word ? M_LD : M_LBU, T5, src, k);
            mem_ins(g, word ? M_SD : M_SB, T5, dst, k);
        }
        return;
    }
    {
        int e = alloc_temp(g);

        emit_li(g, e, size);
        add_(g, e, e, src);
        mem_ins(g, word ? M_LD : M_LBU, T5, src, 0);
        mem_ins(g, word ? M_SD : M_SB, T5, dst, 0);
        addi_(g, src, src, step);
        addi_(g, dst, dst, step);
        emit(g, enc_b(BNE, src, e, -16));
        free_temp(g, e);
    }
}

/* The same with the byte count in a register (not zero); cnt is clobbered too. */
static void copy_reg(struct gen *g, int dst, int src, int cnt, int64_t align)
{
    int word = align >= 8;
    int step = word ? 8 : 1;

    add_(g, cnt, cnt, src);
    mem_ins(g, word ? M_LD : M_LBU, T5, src, 0);
    mem_ins(g, word ? M_SD : M_SB, T5, dst, 0);
    addi_(g, src, src, step);
    addi_(g, dst, dst, step);
    emit(g, enc_b(BNE, src, cnt, -16));
}

/* ---- statements ---- */

static void statements(struct gen *g, struct ob_node *list);

static void gen_assign(struct gen *g, struct ob_node *n)
{
    struct ob_node *dst = n->a, *src = n->b;
    const struct ob_type *t = dst->type;
    struct loc l;
    int v, pushed;

    if (is_aggregate(t)) {
        int rs, rd;

        l = loc_of(g, src);
        rs = loc_addr(g, &l);
        pushed = make_room(g, rs, need(dst));
        l = loc_of(g, dst);
        if (pushed) {
            rs = pop_temp(g);
        }
        rd = loc_addr(g, &l);
        if (is_open_array(src->type)) { /* the length is checked when the program runs */
            int tl = alloc_temp(g);

            emit_li(g, tl, t->len);
            load_open_len(g, src, T5);
            check(g, BEQ, T5, tl, TRAP_INDEX);
            free_temp(g, tl);
        }
        if (src->type->kind == TY_STRING) { /* the characters and the NUL; the rest is left alone */
            copy_const(g, rd, rs, src->type->len + 1, 1);
        } else {
            copy_const(g, rd, rs, t->size, t->align);
        }
        free_temp(g, release_to_lower(g, rd, rs));
        return;
    }
    need_scalar(g, dst, t);
    v = gen_expr_conv(g, src, t);
    pushed = make_room(g, v, need(dst));
    l = loc_of(g, dst);
    if (pushed) {
        v = pop_temp(g);
    }
    mem(g, store_op(t), v, &l);
    if (l.kind == L_REG) {
        free_temp(g, release_to_lower(g, v, l.reg));
    } else {
        free_temp(g, v);
    }
}

static void gen_inc(struct gen *g, struct ob_node *n, int dec)
{
    struct ob_node *v = n->b, *by = v->next;
    struct loc l;
    int rn = -1, r, pushed = 0;

    if (by != NULL && !(by->is_const && fits12(dec ? (int64_t)(0 - (uint64_t)by->cval) : by->cval))) {
        rn = gen_expr(g, by);
        pushed = make_room(g, rn, need(v));
    }
    l = loc_of(g, v);
    if (pushed) {
        rn = pop_temp(g);
    }
    r = alloc_temp(g);
    mem(g, M_LD, r, &l);
    if (rn >= 0) {
        if (dec) {
            sub_(g, r, r, rn);
        } else {
            add_(g, r, r, rn);
        }
    } else {
        int64_t c = by == NULL ? 1 : by->cval;

        addi_(g, r, r, dec ? (int64_t)(0 - (uint64_t)c) : c);
    }
    mem(g, M_SD, r, &l);
    free_temp(g, r);
    if (rn >= 0) {
        if (l.kind == L_REG) {
            free_temp(g, release_to_lower(g, rn, l.reg));
        } else {
            free_temp(g, rn);
        }
    } else {
        loc_free(g, &l);
    }
}

/* Store the scalar in register v (a temporary) into the variable dst. */
static void store_scalar(struct gen *g, int v, struct ob_node *dst)
{
    struct loc l;
    int pushed = make_room(g, v, need(dst));

    l = loc_of(g, dst);
    if (pushed) {
        v = pop_temp(g);
    }
    mem(g, store_op(dst->type), v, &l);
    if (l.kind == L_REG) {
        free_temp(g, release_to_lower(g, v, l.reg));
    } else {
        free_temp(g, v);
    }
}

/* NEW(p): ask the kernel for the object and its header, store the type's descriptor in the
 * header (zero for what is not a record), and p := the address after the header. */
static void gen_new(struct gen *g, struct ob_node *dst)
{
    const struct ob_type *base = dst->type->base;
    const struct ob_type *rec = test_record(dst->type);
    int v;

    emit_li(g, A0, base->size + HEADER);
    emit_li(g, A7, SYS_NEW_NR);
    emit(g, 0x73u); /* ecall */
    check(g, BNE, A0, ZERO, TRAP_HEAP);
    if (rec != NULL) {
        emit_desc_addr(g, T5, rec);
        mem_ins(g, M_SD, T5, A0, 0);
    } else {
        mem_ins(g, M_SD, ZERO, A0, 0);
    }
    addi_(g, A0, A0, HEADER);
    v = alloc_temp(g);
    mv_(g, v, A0);
    store_scalar(g, v, dst);
}

/* INCL(s, x) and EXCL(s, x) */
static void gen_incl(struct gen *g, struct ob_node *n, int excl)
{
    struct ob_node *v = n->b, *x = v->next;
    struct loc l;
    int rx, r, pushed;

    rx = gen_expr(g, x);
    check_element(g, rx);
    pushed = make_room(g, rx, need(v));
    l = loc_of(g, v);
    if (pushed) {
        rx = pop_temp(g);
    }
    r = alloc_temp(g);
    mem(g, M_LD, r, &l);
    emit_li(g, T5, 1);
    sll_(g, T5, T5, rx);
    if (excl) {
        xori_(g, T5, T5, -1);
        and_(g, r, r, T5);
    } else {
        or_(g, r, r, T5);
    }
    mem(g, M_SD, r, &l);
    free_temp(g, r);
    if (l.kind == L_REG) {
        free_temp(g, release_to_lower(g, rx, l.reg));
    } else {
        free_temp(g, rx);
    }
}

/* r := min(max(r, lo), hi) */
static void clamp_reg(struct gen *g, int r, int64_t lo, int64_t hi)
{
    int l1 = new_label(g), l2 = new_label(g);

    emit_li(g, T5, hi);
    bcc(g, BGE, T5, r, l1);
    mv_(g, r, T5);
    bind(g, l1);
    emit_li(g, T5, lo);
    bcc(g, BGE, r, T5, l2);
    mv_(g, r, T5);
    bind(g, l2);
}

/* PACK(x, n): x := x * 2^n. The factor is applied in steps of at most 2^1000 (a power of
 * two with exponent in -1000..1000 is a normal double), so that any n works; n is first
 * limited to +-3000, beyond which the result is 0 or infinity anyway. A result in the
 * subnormal range may be rounded twice. */
static void gen_pack(struct gen *g, struct ob_node *n)
{
    struct ob_node *x = n->b, *nn = x->next;
    int rx, rn, rt, top, v;

    if (has_call(x) || has_call(nn)) {
        fail(g, n, "PACK with a function call in its arguments is not supported by the code generator");
    }
    eval_pair(g, x, nn, &rx, &rn);
    clamp_reg(g, rn, -3000, 3000);
    rt = alloc_temp(g);
    fmv_d_x(g, 0, rx);
    top = new_label(g);
    bind(g, top);
    mv_(g, rt, rn);
    clamp_reg(g, rt, -1000, 1000);
    sub_(g, rn, rn, rt);
    addi_(g, rt, rt, 1023);
    slli_(g, rt, rt, 52);
    fmv_d_x(g, 1, rt);
    fop_d(g, FMUL, 0, 0, 1);
    bcc(g, BNE, rn, ZERO, top);
    fmv_x_d(g, rx, 0);
    free_temp(g, rt);
    v = fin2(g, rx, rn);
    store_scalar(g, v, x);
}

/* UNPK(x, n): x := x0 with 1 <= |x0| < 2 and n such that the old x = x0 * 2^n. A subnormal
 * is scaled by 2^54 first. For 0, an infinity and a NaN, x is left alone and n := 0. */
static void gen_unpk(struct gen *g, struct ob_node *n)
{
    struct ob_node *x = n->b, *nv = x->next;
    int rb, rk, re, have_e = new_label(g), zero_n = new_label(g), done = new_label(g);

    if (has_call(x) || has_call(nv)) {
        fail(g, n, "UNPK with a function call in its arguments is not supported by the code generator");
    }
    rb = gen_expr(g, x);
    rk = alloc_temp(g);
    re = alloc_temp(g);
    srli_(g, re, rb, 52);
    andi_(g, re, re, 0x7ff);
    addi_(g, rk, ZERO, 0);
    bcc(g, BNE, re, ZERO, have_e);
    slli_(g, T5, rb, 1); /* the exponent field is 0: zero, or a subnormal to scale */
    bcc(g, BEQ, T5, ZERO, zero_n);
    fmv_d_x(g, 0, rb);
    emit_li(g, T5, 0x4350000000000000ll); /* 2^54 */
    fmv_d_x(g, 1, T5);
    fop_d(g, FMUL, 0, 0, 1);
    fmv_x_d(g, rb, 0);
    srli_(g, re, rb, 52);
    andi_(g, re, re, 0x7ff);
    addi_(g, rk, ZERO, -54);
    bind(g, have_e);
    addi_(g, T5, ZERO, 0x7ff);
    bcc(g, BEQ, re, T5, zero_n); /* infinity or NaN */
    add_(g, rk, rk, re);
    addi_(g, rk, rk, -1023);
    emit_li(g, T5, 0x7ff0000000000000ll); /* keep the sign and the fraction, exponent 0 */
    xori_(g, T5, T5, -1);
    and_(g, rb, rb, T5);
    emit_li(g, T5, 0x3ff0000000000000ll); /* the exponent of 1.0 */
    or_(g, rb, rb, T5);
    jump(g, done);
    bind(g, zero_n);
    addi_(g, rk, ZERO, 0);
    bind(g, done);
    free_temp(g, re);
    store_scalar(g, rk, nv);
    store_scalar(g, rb, x);
}

static void gen_call_stmt(struct gen *g, struct ob_node *n)
{
    struct ob_obj *o = n->a->obj;

    if (o != NULL && o->kind == O_STD) {
        struct ob_node *a1 = n->b;

        switch (o->stdid) {
        case S_INC:
        case S_DEC:
            gen_inc(g, n, o->stdid == S_DEC);
            return;
        case S_INCL:
        case S_EXCL:
            gen_incl(g, n, o->stdid == S_EXCL);
            return;
        case S_PACK:
            gen_pack(g, n);
            return;
        case S_UNPK:
            gen_unpk(g, n);
            return;
        case S_COPY:
            setup_helpers(g);
            g->copy_used = 1;
            (void)gen_call(g, helper_call(g, &g->copy_proc, &g->copy_type, a1, a1->next, n), 0);
            return;
        case S_NEW:
            gen_new(g, a1);
            return;
        case S_ASSERT: {
            int ok = new_label(g);

            gen_branch(g, a1, 1, ok);
            trap_to(g, TRAP_ASSERT);
            bind(g, ok);
            return;
        }
        default:
            fail(g, n, "%s is not supported by the code generator yet", o->name);
        }
    }
    gen_call(g, n, 0);
}

static void gen_for(struct gen *g, struct ob_node *n)
{
    struct ob_node var = {.kind = N_IDENT, .line = n->line, .col = n->col, .name = n->name,
                          .obj = n->obj, .type = &ob_ty_int, .lv = 1};
    int64_t step = n->c != NULL ? n->c->cval : 1;
    int64_t limit_slot = 0;
    int top = new_label(g), end = new_label(g);
    struct loc l;
    int r, rl;

    /* v := from */
    r = gen_expr(g, n->a);
    l = loc_of(g, &var);
    mem(g, M_SD, r, &l);
    loc_free(g, &l);
    free_temp(g, r);
    /* the limit is evaluated once */
    if (!n->b->is_const) {
        g->cursor = (g->cursor - 8) & ~(int64_t)7;
        limit_slot = g->cursor;
        if (g->cursor < g->lowest) {
            g->lowest = g->cursor;
        }
        r = gen_expr(g, n->b);
        l.kind = L_FP;
        l.reg = S0;
        l.off = limit_slot;
        mem(g, M_SD, r, &l);
        free_temp(g, r);
    }
    bind(g, top);
    l = loc_of(g, &var);
    r = l.kind == L_REG ? l.reg : alloc_temp(g);
    mem(g, M_LD, r, &l);
    rl = alloc_temp(g);
    if (n->b->is_const) {
        emit_li(g, rl, n->b->cval);
    } else {
        l.kind = L_FP;
        l.reg = S0;
        l.off = limit_slot;
        mem(g, M_LD, rl, &l);
    }
    /* leave when v > limit (step > 0) or v < limit (step < 0) */
    if (step > 0) {
        bcc(g, BLT, rl, r, end);
    } else {
        bcc(g, BLT, r, rl, end);
    }
    free_temp(g, rl);
    free_temp(g, r);
    statements(g, n->d);
    l = loc_of(g, &var);
    r = alloc_temp(g);
    mem(g, M_LD, r, &l);
    if (fits12(step)) {
        addi_(g, r, r, step);
    } else {
        emit_li(g, T5, step);
        add_(g, r, r, T5);
    }
    mem(g, M_SD, r, &l);
    free_temp(g, r);
    loc_free(g, &l);
    jump(g, top);
    bind(g, end);
}

static void gen_case(struct gen *g, struct ob_node *n)
{
    int end = new_label(g), r, count = 0, k = 0;
    int *arm_label;

    for (struct ob_node *arm = n->b; arm != NULL; arm = arm->next) {
        count++;
    }
    arm_label = malloc(sizeof(int) * (size_t)(count + 1));
    if (arm_label == NULL) {
        fail(g, n, "out of memory");
    }
    for (int i = 0; i < count; i++) {
        arm_label[i] = new_label(g);
    }
    if (n->ival == 1) { /* a type case: the first arm whose type the selector has wins */
        struct ob_node *v = n->a;

        if (v->type->kind == TY_POINTER) {
            r = gen_expr(g, v);
            check(g, BNE, r, ZERO, TRAP_CASE); /* NIL has no type: no arm matches */
            mem_ins(g, M_LD, r, r, -HEADER);
        } else {
            r = alloc_temp(g);
            load_open_len(g, v, r);
        }
        for (struct ob_node *arm = n->b; arm != NULL; arm = arm->next, k++) {
            const struct ob_type *rec = test_record(arm->type);

            if (rec == NULL) { /* the selector's own type: always (NIL was dealt with) */
                jump(g, arm_label[k]);
            } else {
                int w = alloc_temp(g), x = alloc_temp(g);

                mv_(g, w, r);
                type_test(g, w, x, rec, arm_label[k]);
                free_temp(g, x);
                free_temp(g, w);
            }
        }
        trap_to(g, TRAP_CASE);
        free_temp(g, r);
        k = 0;
        for (struct ob_node *arm = n->b; arm != NULL; arm = arm->next, k++) {
            bind(g, arm_label[k]);
            statements(g, arm->b);
            jump(g, end);
        }
        bind(g, end);
        free(arm_label);
        return;
    }
    r = gen_expr(g, n->a);
    for (struct ob_node *arm = n->b; arm != NULL; arm = arm->next, k++) {
        for (struct ob_node *l = arm->a; l != NULL; l = l->next) {
            int64_t lo = l->cval, hi = l->ival;

            if (lo == hi) {
                emit_li(g, T5, lo);
                bcc(g, BEQ, r, T5, arm_label[k]);
            } else {
                int t = alloc_temp(g);

                emit_li(g, T5, lo);
                sub_(g, t, r, T5);
                emit_li(g, T5, (int64_t)((uint64_t)hi - (uint64_t)lo));
                bcc(g, BGEU, T5, t, arm_label[k]);
                free_temp(g, t);
            }
        }
    }
    trap_to(g, TRAP_CASE);
    free_temp(g, r);
    k = 0;
    for (struct ob_node *arm = n->b; arm != NULL; arm = arm->next, k++) {
        bind(g, arm_label[k]);
        statements(g, arm->b);
        jump(g, end);
    }
    bind(g, end);
    free(arm_label);
}

static void statement(struct gen *g, struct ob_node *n)
{
    switch (n->kind) {
    case N_ASSIGN:
        gen_assign(g, n);
        break;
    case N_CALLSTMT:
        gen_call_stmt(g, n);
        break;
    case N_IF: {
        int end = new_label(g);

        for (struct ob_node *arm = n->a; arm != NULL; arm = arm->next) {
            int next = new_label(g);

            gen_branch(g, arm->a, 0, next);
            statements(g, arm->b);
            if (arm->next != NULL || n->ival) {
                jump(g, end);
            }
            bind(g, next);
        }
        statements(g, n->b);
        bind(g, end);
        break;
    }
    case N_WHILE: {
        int top = new_label(g);

        bind(g, top);
        for (struct ob_node *arm = n->a; arm != NULL; arm = arm->next) {
            int next = new_label(g);

            gen_branch(g, arm->a, 0, next);
            statements(g, arm->b);
            jump(g, top);
            bind(g, next);
        }
        break;
    }
    case N_REPEAT: {
        int top = new_label(g);

        bind(g, top);
        statements(g, n->a);
        gen_branch(g, n->b, 0, top);
        break;
    }
    case N_FOR:
        gen_for(g, n);
        break;
    case N_CASE:
        gen_case(g, n);
        break;
    default:
        fail(g, n, "this statement is not supported by the code generator yet");
    }
}

static void statements(struct gen *g, struct ob_node *list)
{
    for (; list != NULL; list = list->next) {
        statement(g, list);
        if (g->depth != 0) {
            fail(g, list, "internal error: temporaries left over after a statement");
        }
    }
}

/* ---- procedures ---- */

static int64_t frame_alloc(struct gen *g, int64_t size, int64_t align)
{
    g->cursor -= size;
    g->cursor &= ~(align - 1);
    if (g->cursor < g->lowest) {
        g->lowest = g->cursor;
    }
    return g->cursor;
}

static void add_sym(struct gen *g, const char *name, int is_proc, uint64_t off, int label)
{
    size_t cap = (size_t)g->symcap;

    g->syms = grow(g, g->syms, &cap, (size_t)g->nsyms + 1, sizeof *g->syms);
    g->symcap = (int)cap;
    g->syms[g->nsyms].name = name;
    g->syms[g->nsyms].is_proc = is_proc;
    g->syms[g->nsyms].off = is_proc ? (uint64_t)label : off; /* a label until the end */
    g->nsyms++;
}

static void patch_frame(struct gen *g, size_t at, int64_t v)
{
    int64_t hi = (v + 0x800) >> 12, lo = v - hi * 4096;

    g->code[at] = 0x37u | (unsigned)pool[0] << 7 | ((unsigned)hi & 0xfffffu) << 12;
    g->code[at + 1] = enc_i(0x13, 0, pool[0], pool[0], lo);
}

/* Clear size bytes (a multiple of 8) at S0 + off. */
static void zero_frame(struct gen *g, int64_t off, int64_t size)
{
    if (size <= 64) {
        for (int64_t k = 0; k < size; k += 8) {
            struct loc l = {L_FP, S0, off + k};

            mem(g, M_SD, ZERO, &l);
        }
    } else {
        struct loc l = {L_FP, S0, off};
        int rd = loc_addr(g, &l), e = alloc_temp(g);

        emit_li(g, e, size);
        add_(g, e, e, rd);
        mem_ins(g, M_SD, ZERO, rd, 0);
        addi_(g, rd, rd, 8);
        emit(g, enc_b(BNE, rd, e, -8));
        free_temp(g, e);
        free_temp(g, rd);
    }
}

/* Generate a procedure (the nested ones first) or, if pn is NULL, the module body. */
static void gen_body(struct gen *g, struct ob_node *pn, struct ob_node *module)
{
    struct ob_obj *o = pn != NULL ? pn->obj : NULL;
    struct ob_node *body = pn != NULL ? pn->c : NULL;
    struct ob_node *decls = pn != NULL ? body->a : NULL;
    struct ob_node *stmts = pn != NULL ? body->b : module->c;
    struct ob_obj *f;
    int64_t bufoff[MAX_ARG_REGS + 1];
    size_t frame_at;
    int i, nregs = 0, label, level = o != NULL ? o->level + 1 : 1;
    int nparam = 0;

    g->level = level;
    g->proc = o;
    g->cursor = SLOT_SPILL(NTEMP - 1);
    g->lowest = g->cursor;

    /* the frame layout (before the nested procedures, which use these offsets) */
    if (o != NULL) {
        for (f = o->type->fields; f != NULL; f = f->next) {
            nregs += param_regs(f);
        }
        if (nregs > MAX_ARG_REGS) {
            fail(g, pn, "too many parameters (at most %d words)", MAX_ARG_REGS);
        }
        for (f = o->type->fields; f != NULL; f = f->next, nparam++) {
            const struct ob_type *ft = f->type;

            bufoff[nparam] = 0;
            if (is_open_array(ft)) {
                f->ind = 1;
                f->addr = frame_alloc(g, 8 * (1 + open_dims(ft)), 8);
            } else if (f->is_var) {
                f->ind = 1;
                f->addr = frame_alloc(g, ft->kind == TY_RECORD ? 16 : 8, 8); /* a record has its tag too */
            } else if (is_aggregate(ft)) {
                f->ind = 1;
                f->addr = frame_alloc(g, 8, 8);
                bufoff[nparam] = frame_alloc(g, ft->size, ft->align);
            } else {
                f->ind = 0;
                f->addr = frame_alloc(g, 8, 8);
            }
        }
        for (struct ob_node *d = decls; d != NULL; d = d->next) {
            if (d->kind == N_VAR) {
                d->obj->addr = frame_alloc(g, d->obj->type->size, d->obj->type->align);
            }
        }
    }
    {
        int64_t cursor = g->cursor, lowest = g->lowest;

        for (struct ob_node *d = decls; d != NULL; d = d->next) {
            if (d->kind == N_PROC) {
                gen_body(g, d, NULL);
            }
        }
        g->level = level;
        g->proc = o;
        g->cursor = cursor;
        g->lowest = lowest;
    }

    /* the prologue */
    if (o != NULL) {
        label = proc_label(g, o);
    } else {
        label = new_label(g);
        g->init_label = label;
        add_sym(g, "$init", 1, 0, label);
    }
    bind(g, label);
    addi_(g, SP, SP, -16);
    mem_ins(g, M_SD, RA, SP, 8);
    mem_ins(g, M_SD, S0, SP, 0);
    addi_(g, S0, SP, 16);
    frame_at = g->n;
    emit(g, 0);
    emit(g, 0);
    sub_(g, SP, SP, pool[0]);
    if (level >= 2) {
        mem_ins(g, M_SD, T5, S0, SLOT_LINK);
    }
    if (o != NULL) {
        i = 0;
        nparam = 0;
        for (f = o->type->fields; f != NULL; f = f->next, nparam++) {
            const struct ob_type *ft = f->type;
            struct loc slot = {L_FP, S0, f->addr};

            mem(g, M_SD, A0 + i, &slot);
            if (is_open_array(ft)) {
                int nd = open_dims(ft);

                for (int j = 1; j <= nd; j++) {
                    slot.off = f->addr + 8 * j;
                    mem(g, M_SD, A0 + i + j, &slot);
                }
                if (!f->is_var) { /* a value parameter: copy the array onto the stack */
                    int cnt = alloc_temp(g), sz = alloc_temp(g), rd = alloc_temp(g), rs = alloc_temp(g);
                    const struct ob_type *leaf = open_leaf(ft);

                    mv_(g, cnt, A0 + i + 1);
                    for (int j = 2; j <= nd; j++) { /* the product of the lengths... */
                        mul_(g, cnt, cnt, A0 + i + j);
                    }
                    emit_li(g, T5, leaf->size); /* ...times the element size */
                    mul_(g, cnt, cnt, T5);
                    emit_li(g, T5, OPEN_COPY_MAX);
                    check(g, BGEU, T5, cnt, TRAP_HEAP);
                    addi_(g, sz, cnt, 15);
                    andi_(g, sz, sz, -16);
                    sub_(g, SP, SP, sz);
                    slot.off = f->addr;
                    mem(g, M_SD, SP, &slot);
                    mv_(g, rd, SP);
                    mv_(g, rs, A0 + i);
                    if (leaf->size > 0) {
                        copy_reg(g, rd, rs, cnt, leaf->align);
                    }
                    free_temp(g, rs);
                    free_temp(g, rd);
                    free_temp(g, sz);
                    free_temp(g, cnt);
                }
            } else if (f->is_var && ft->kind == TY_RECORD) { /* the hidden tag */
                slot.off = f->addr + 8;
                mem(g, M_SD, A0 + i + 1, &slot);
            } else if (!f->is_var && is_aggregate(ft)) { /* a copy of the record or array */
                struct loc buf = {L_FP, S0, bufoff[nparam]};
                int rd = loc_addr(g, &buf), rs = alloc_temp(g);

                mem(g, M_SD, rd, &slot);
                mv_(g, rs, A0 + i);
                copy_const(g, rd, rs, ft->size, ft->align);
                free_temp(g, rs);
                free_temp(g, rd);
            }
            i += param_regs(f);
        }
    }

    /* locals that hold pointers start as NIL, so that no garbage is ever followed */
    for (struct ob_node *d = decls; d != NULL; d = d->next) {
        if (d->kind == N_VAR && has_pointer(d->obj->type)) {
            zero_frame(g, d->obj->addr, d->obj->type->size);
        }
    }

    if (o == NULL) { /* the module body runs once, after the bodies of the modules it imports */
        struct loc flag = {L_DATA, 0, g->flag_off};
        int t = alloc_temp(g);

        g->done_label = new_label(g);
        mem(g, M_LD, t, &flag);
        bcc(g, BNE, t, ZERO, g->done_label);
        addi_(g, t, ZERO, 1);
        mem(g, M_SD, t, &flag);
        free_temp(g, t);
        for (int k = 0; k < g->ninit; k++) {
            struct loc slot = {L_DATA, 0, g->init_slot[k]};

            mem(g, M_LD, T5, &slot);
            emit(g, enc_i(0x67, 0, RA, T5, 0)); /* jalr ra, 0(t5) */
        }
    }

    /* the body */
    statements(g, stmts);
    if (o == NULL) {
        bind(g, g->done_label);
    }
    if (o != NULL && o->type->base != NULL) {
        int r = gen_expr_conv(g, body->c, o->type->base);

        mv_(g, A0, r);
        free_temp(g, r);
    }
    mem_ins(g, M_LD, RA, S0, -8);
    mem_ins(g, M_LD, T5, S0, -16);
    mv_(g, SP, S0);
    mv_(g, S0, T5);
    emit(g, enc_i(0x67, 0, ZERO, RA, 0)); /* ret */

    {
        int64_t frame = (-g->lowest + 15) & ~(int64_t)15;

        if (frame > MAX_FRAME) {
            fail(g, pn != NULL ? pn : module, "the local variables are too large (at most %d bytes)",
                 MAX_FRAME);
        }
        patch_frame(g, frame_at, frame - 16);
    }
}

/* ---- the module ---- */

static void add_export(struct gen *g, const char *name, char *sig, int is_data, int label,
                       int64_t off)
{
    size_t cap = g->expcap;
    struct gexp *e;

    if (sig == NULL) {
        fail(g, NULL, "out of memory");
    }
    g->exps = grow(g, g->exps, &cap, g->nexps + 1, sizeof *g->exps);
    g->expcap = cap;
    e = &g->exps[g->nexps++];
    e->name = dup_text(g, name);
    e->sig = sig;
    e->is_data = is_data;
    e->label = label;
    e->off = off;
}

static void gen_module(struct gen *g, struct ob_node *m)
{
    int64_t data = 0;

    g->mod = m;
    for (int i = 0; i < 16; i++) {
        g->trap_label[i] = -1;
    }
    for (struct ob_node *d = m->b; d != NULL; d = d->next) {
        if (d->kind == N_VAR) {
            struct ob_type *t = d->obj->type;

            data = (data + t->align - 1) & ~(t->align - 1);
            d->obj->addr = data;
            data += t->size;
            if (data > ((int64_t)1 << 30)) {
                fail(g, d, "the module variables are too large");
            }
            add_sym(g, d->name, 0, (uint64_t)d->obj->addr, 0);
        }
    }
    g->flag_off = (data + 7) & ~(int64_t)7; /* after the variables: the flag, then the import slots */
    g->next_slot = g->flag_off + 8;
    for (struct ob_node *n = m->a; n != NULL; n = n->next) { /* every imported module */
        char *types = ob_signature_types(n->obj->members);
        int64_t slot;

        if (types == NULL) {
            fail(g, n, "out of memory");
        }
        slot = import_entry(g, NULL, n->name, "$init", dup_text(g, "$init()"));
        g->init_slot = realloc(g->init_slot, sizeof(int) * (size_t)(g->ninit + 1));
        if (g->init_slot == NULL) {
            fail(g, n, "out of memory");
        }
        g->init_slot[g->ninit++] = (int)slot;
        if (types[0] != '\0') { /* what the compiler took from its constants and types */
            (void)import_entry(g, NULL, n->name, "$types", types);
        } else {
            free(types);
        }
    }
    for (struct ob_node *d = m->b; d != NULL; d = d->next) {
        if (d->kind == N_PROC) {
            proc_label(g, d->obj);
        }
    }
    for (struct ob_node *d = m->b; d != NULL; d = d->next) {
        if (d->kind == N_PROC) {
            gen_body(g, d, NULL);
            add_sym(g, d->name, 1, 0, d->obj->label - 1);
        }
    }
    gen_body(g, NULL, m);
    if (g->cmp_used) { /* Cmp(a, b): the characters up to a NUL (or the end) are compared by code */
        uint32_t w[19];
        int k = 0;

        w[k++] = enc_i(0x13, 0, 5, ZERO, 0);                  /* addi t0, zero, 0 */
        w[k++] = enc_b(BGEU, 5, A0 + 1, 16);                  /* bgeu t0, a1, +4 words */
        w[k++] = 0x33u | 6u << 7 | (unsigned)A0 << 15 | 5u << 20; /* add t1, a0, t0 */
        w[k++] = enc_i(0x03, 4, 6, 6, 0);                     /* lbu t1, 0(t1) */
        w[k++] = enc_j(ZERO, 8);                              /* jal zero, +2 */
        w[k++] = enc_i(0x13, 0, 6, ZERO, 0);                  /* addi t1, zero, 0 */
        w[k++] = enc_b(BGEU, 5, A0 + 3, 16);
        w[k++] = 0x33u | 7u << 7 | (unsigned)(A0 + 2) << 15 | 5u << 20; /* add t2, a2, t0 */
        w[k++] = enc_i(0x03, 4, 7, 7, 0);                     /* lbu t2, 0(t2) */
        w[k++] = enc_j(ZERO, 8);
        w[k++] = enc_i(0x13, 0, 7, ZERO, 0);                  /* addi t2, zero, 0 */
        w[k++] = enc_b(BNE, 6, 7, 16);                        /* bne t1, t2, +4 words (the result) */
        w[k++] = enc_b(BEQ, 6, ZERO, 12);                     /* the same and ended: the result is 0 */
        w[k++] = enc_i(0x13, 0, 5, 5, 1);                     /* addi t0, t0, 1 */
        w[k++] = enc_j(ZERO, -52);                            /* back to the top */
        w[k++] = 0x33u | (unsigned)A0 << 7 | 3u << 12 | 7u << 15 | 6u << 20; /* sltu a0, t2, t1 */
        w[k++] = 0x33u | 5u << 7 | 3u << 12 | 6u << 15 | 7u << 20;           /* sltu t0, t1, t2 */
        w[k++] = 0x33u | (unsigned)A0 << 7 | (unsigned)A0 << 15 | 5u << 20 | 0x40000000u; /* sub a0, a0, t0 */
        w[k++] = 0x00008067u;                                 /* ret */
        bind(g, proc_label(g, &g->cmp_proc));
        for (int i = 0; i < k; i++) {
            emit(g, w[i]);
        }
    }
    if (g->copy_used) { /* Copy(x, v): x's characters, cut to fit v, with a NUL */
        uint32_t w[15];
        int k = 0;

        w[k++] = enc_b(BEQ, A0 + 3, ZERO, 56);                /* v has no room at all */
        w[k++] = enc_i(0x13, 0, A0 + 3, A0 + 3, -1);          /* addi a3, a3, -1: room for the NUL */
        w[k++] = enc_i(0x13, 0, 5, ZERO, 0);                  /* addi t0, zero, 0 */
        w[k++] = enc_b(BGEU, 5, A0 + 1, 36);                  /* at the end of x */
        w[k++] = enc_b(BGEU, 5, A0 + 3, 32);                  /* v is full */
        w[k++] = 0x33u | 6u << 7 | (unsigned)A0 << 15 | 5u << 20;       /* add t1, a0, t0 */
        w[k++] = enc_i(0x03, 4, 6, 6, 0);                     /* lbu t1, 0(t1) */
        w[k++] = enc_b(BEQ, 6, ZERO, 20);                     /* a NUL in x */
        w[k++] = 0x33u | 7u << 7 | (unsigned)(A0 + 2) << 15 | 5u << 20; /* add t2, a2, t0 */
        w[k++] = enc_s(0, 7, 6, 0);                           /* sb t1, 0(t2) */
        w[k++] = enc_i(0x13, 0, 5, 5, 1);                     /* addi t0, t0, 1 */
        w[k++] = enc_j(ZERO, -32);                            /* back to the loop */
        w[k++] = 0x33u | 7u << 7 | (unsigned)(A0 + 2) << 15 | 5u << 20; /* add t2, a2, t0 */
        w[k++] = enc_s(0, 7, ZERO, 0);                        /* sb zero, 0(t2) */
        w[k++] = 0x00008067u;                                 /* ret */
        bind(g, proc_label(g, &g->copy_proc));
        for (int i = 0; i < k; i++) {
            emit(g, w[i]);
        }
    }
    for (int c = 1; c < 16; c++) { /* one stub per trap code that was used */
        if (g->trap_label[c] >= 0) {
            bind(g, g->trap_label[c]);
            emit_li(g, A0, -(100 + c));
            emit_li(g, A7, SYS_EXIT_NR);
            emit(g, 0x73u); /* ecall */
        }
    }
    if (g->ntd > 0 && (g->n & 1) != 0) {
        emit(g, 0); /* the descriptors are 8-byte aligned */
    }
    for (size_t i = 0; i < g->ntd; i++) { /* the descriptors: length, then identities, root first */
        const struct ob_type *chain[MAX_CHAIN];
        int n = record_chain(g, g->td[i].rec, chain);

        g->td[i].pos = g->n;
        emit(g, (uint32_t)n);
        emit(g, 0);
        for (int k = 0; k < n; k++) {
            uint64_t id = record_identity(g, chain[k]);

            emit(g, (uint32_t)id);
            emit(g, (uint32_t)(id >> 32));
        }
    }

    for (size_t i = 0; i < g->nstrs; i++) { /* the string literals, each padded to whole words */
        const struct gstr *st = &g->strs[i];
        size_t words = (st->len + 4) / 4; /* the characters and at least one NUL */

        g->strs[i].pos = g->n;
        for (size_t w = 0; w < words; w++) {
            uint32_t v = 0;

            for (size_t b = 0; b < 4; b++) {
                size_t k = w * 4 + b;

                if (k < st->len) {
                    v |= (uint32_t)(unsigned char)st->text[k] << (8 * b);
                }
            }
            emit(g, v);
        }
    }

    /* what other code files may use */
    for (struct ob_node *d = m->b; d != NULL; d = d->next) {
        if (d->kind == N_PROC && d->exported) {
            add_export(g, d->name, ob_signature(d->obj), 0, d->obj->label - 1, 0);
        } else if (d->kind == N_VAR && d->exported) {
            add_export(g, d->name, ob_signature(d->obj), 1, 0, d->obj->addr);
        }
    }
    add_export(g, "$init", dup_text(g, "$init()"), 0, g->init_label, 0);
    {
        char *types = ob_signature_types(m->obj->members);

        if (types == NULL) {
            fail(g, m, "out of memory");
        }
        if (types[0] != '\0') {
            add_export(g, "$types", types, 0, g->init_label, 0);
        } else {
            free(types);
        }
    }
}

static void finish(struct gen *g)
{
    struct link *lk;

    for (size_t i = 0; i < g->nfix; i++) {
        long target = g->labels[g->fix[i].label];
        long delta;
        unsigned rd;

        if (target < 0) {
            fail(g, NULL, "internal error: a label was never defined");
        }
        delta = (target - (long)g->fix[i].at) * 4;
        if (delta < -(1L << 20) || delta >= (1L << 20)) {
            fail(g, NULL, "the program is too large");
        }
        rd = (g->code[g->fix[i].at] >> 7) & 31u;
        g->code[g->fix[i].at] = enc_j((int)rd, delta);
    }
    for (size_t i = 0; i < g->ndref; i++) { /* the descriptor addresses */
        size_t at = g->dref[i].at;
        size_t target = g->dref[i].kind == 1   ? g->strs[g->dref[i].desc].pos
                        : g->dref[i].kind == 2 ? (size_t)g->labels[g->dref[i].desc]
                                               : g->td[g->dref[i].desc].pos;
        int64_t delta = ((int64_t)target - (int64_t)at) * 4;
        int64_t hi = (delta + 0x800) >> 12, lo = delta - hi * 4096;
        unsigned rd = (g->code[at] >> 7) & 31u;

        g->code[at] = 0x17u | rd << 7 | ((unsigned)hi & 0xfffffu) << 12;
        g->code[at + 1] = enc_i(0x13, 0, (int)rd, (int)rd, lo);
    }
    for (int i = 0; i < g->nsyms; i++) {
        if (g->syms[i].is_proc) {
            g->syms[i].off = (uint64_t)g->labels[g->syms[i].off] * 4;
        }
    }
    for (int i = 0; i < g->nsyms; i++) {
        if (strcmp(g->syms[i].name, "$init") == 0) {
            g->out->init_off = (size_t)g->syms[i].off;
        }
    }
    g->out->code = malloc(g->n * 4 + 1);
    lk = malloc(sizeof *lk);
    if (g->out->code == NULL || lk == NULL) {
        free(g->out->code);
        free(lk);
        g->out->code = NULL;
        fail(g, NULL, "out of memory");
    }
    for (size_t i = 0; i < g->n; i++) {
        for (int b = 0; b < 4; b++) {
            g->out->code[i * 4 + (size_t)b] = (uint8_t)(g->code[i] >> (8 * b));
        }
    }
    g->out->size = g->n * 4;
    g->out->data_size = ((uint64_t)g->next_slot + 15) & ~(uint64_t)15;
    g->out->exports = calloc(g->nexps + 1, sizeof *g->out->exports);
    g->out->imports = calloc(g->nimps + 1, sizeof *g->out->imports);
    if (g->out->exports == NULL || g->out->imports == NULL) {
        free(lk);
        fail(g, NULL, "out of memory");
    }
    for (size_t i = 0; i < g->nexps; i++) { /* the entries now belong to the result */
        struct gexp *e = &g->exps[i];

        g->out->exports[i].name = e->name;
        g->out->exports[i].sig = e->sig;
        g->out->exports[i].is_data = e->is_data;
        g->out->exports[i].off = e->is_data ? (uint64_t)e->off : (uint64_t)g->labels[e->label] * 4;
        e->name = e->sig = NULL;
    }
    g->out->nexports = (int)g->nexps;
    for (size_t i = 0; i < g->nimps; i++) {
        struct gimp *m = &g->imps[i];

        g->out->imports[i].lib = m->lib;
        g->out->imports[i].name = m->name;
        g->out->imports[i].sig = m->sig;
        g->out->imports[i].slot = (uint64_t)m->slot;
        m->lib = m->name = m->sig = NULL;
    }
    g->out->nimports = (int)g->nimps;
    lk->d = g->dfix;
    lk->n = g->ndfix;
    g->dfix = NULL; /* now owned by the link */
    g->out->priv = lk;
    g->out->syms = g->syms;
    g->out->nsyms = g->nsyms;
    g->syms = NULL;
}

int ob_gen(const struct ob_unit *u, struct ob_code *out, struct ob_error *err)
{
    struct gen g;
    volatile int rc = 0;

    memset(&g, 0, sizeof g);
    memset(out, 0, sizeof *out);
    memset(err, 0, sizeof *err);
    g.out = out;
    g.err = err;
    if (setjmp(g.jb) != 0) {
        rc = -1;
    } else {
        gen_module(&g, u->module);
        finish(&g);
    }
    free(g.code);
    free(g.labels);
    free(g.fix);
    free(g.dfix);
    free(g.td);
    free(g.dref);
    free(g.strs);
    for (size_t i = 0; i < g.ntmpn; i++) {
        free(g.tmpn[i]);
    }
    free(g.tmpn);
    free(g.idc);
    free(g.init_slot);
    for (size_t i = 0; i < g.nexps; i++) {
        free(g.exps[i].name);
        free(g.exps[i].sig);
    }
    free(g.exps);
    for (size_t i = 0; i < g.nimps; i++) {
        free(g.imps[i].lib);
        free(g.imps[i].name);
        free(g.imps[i].sig);
    }
    free(g.imps);
    free(g.syms);
    if (rc != 0) {
        ob_code_free(out);
    }
    return rc;
}

static void patch_word(uint32_t *w, int64_t lo, int store)
{
    if (store) {
        *w = (*w & ~(0x7fu << 25) & ~(0x1fu << 7)) | (((unsigned)lo >> 5) & 0x7fu) << 25 |
             ((unsigned)lo & 0x1fu) << 7;
    } else {
        *w = (*w & 0x000fffffu) | ((unsigned)lo & 0xfffu) << 20;
    }
}

static uint32_t get_word(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put_word(uint8_t *p, uint32_t w)
{
    for (int b = 0; b < 4; b++) {
        p[b] = (uint8_t)(w >> (8 * b));
    }
}

int ob_code_link(struct ob_code *c, uint64_t data_off)
{
    struct link *lk = c->priv;

    for (size_t i = 0; lk != NULL && i < lk->n; i++) {
        const struct dfix *d = &lk->d[i];
        int64_t delta = (int64_t)(data_off + d->data) - (int64_t)(d->auipc * 4);
        int64_t hi = (delta + 0x800) >> 12, lo = delta - hi * 4096;
        uint32_t w;

        if (hi < -(1 << 19) || hi >= (1 << 19)) {
            return -1;
        }
        w = get_word(c->code + d->auipc * 4);
        w = (w & 0xfffu) | ((unsigned)hi & 0xfffffu) << 12;
        put_word(c->code + d->auipc * 4, w);
        w = get_word(c->code + d->use * 4);
        patch_word(&w, lo, d->store);
        put_word(c->code + d->use * 4, w);
    }
    return 0;
}

void ob_code_free(struct ob_code *c)
{
    struct link *lk = c->priv;

    if (lk != NULL) {
        free(lk->d);
        free(lk);
    }
    for (int i = 0; i < c->nexports; i++) {
        free(c->exports[i].name);
        free(c->exports[i].sig);
    }
    for (int i = 0; i < c->nimports; i++) {
        free(c->imports[i].lib);
        free(c->imports[i].name);
        free(c->imports[i].sig);
    }
    free(c->exports);
    free(c->imports);
    free(c->code);
    free(c->syms);
    memset(c, 0, sizeof *c);
}
