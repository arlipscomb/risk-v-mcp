/* The Kernel library: the system calls as Oberon procedures (see DESIGN.md).
 *
 * The interface is the Oberon text KERNEL_INTERFACE below, the one place that says what
 * Kernel offers. The code is a few instructions per procedure, written here as machine
 * words (no assembler is needed to build it) from four templates. The signatures that the
 * RVCF file exports are not typed in: they are computed from the interface text by the
 * compiler's own ob_signature, so an importer compiled against Kernel.sym always
 * computes the same hash as the library file carries.
 *
 * Oberon arguments arrive as the lp64 convention says: an integer in a register, an open
 * array as address and length, a VAR record as address and tag. Those happen to be what the
 * system calls want, except that
 *   - a NUL-terminated name is passed to the kernel as (address, length): STRLEN finds the
 *     length (at most the array's length);
 *   - Read and Write move n bytes from buf[off]. Oberon has no sub-arrays, so the offset is
 *     an argument. RANGE checks it: a negative offset or count, or an offset past the end,
 *     is E_INVAL; a count that runs past the end is cut to fit. So Kernel cannot be used to
 *     step outside an array;
 *   - Wait returns the exit code through a VAR parameter: WAIT stores it. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ob.h"

static const char KERNEL_INTERFACE[] =
    "MODULE Kernel;\n"
    "CONST\n"
    "  OpenRead* = 1; OpenWrite* = 2; OpenCreate* = 4;\n"
    "  SeekSet* = 0; SeekCur* = 1; SeekEnd* = 2;\n"
    "  KindData* = 0; KindText* = 1; KindCode* = 2;\n"
    "  FlagStamped* = 1; FlagCompiler* = 2;\n"
    "  ENoSys* = -1; EFault* = -2; EInval* = -3; ENoEnt* = -4; EExist* = -5; ENoSpc* = -6;\n"
    "  EIO* = -7; EBadH* = -8; ENoHandle* = -9; EPerm* = -10; EChild* = -11; ENoMem* = -12;\n"
    "  ENoExec* = -13; ETimeout* = -14; EDeadlock* = -15;\n"
    "  EventCreate* = 1; EventCounting* = 2; EventForever* = -1;\n"
    "TYPE\n"
    "  Info* = RECORD\n"
    "    size*: INTEGER;\n"       /* bytes */
    "    kindFlags*: INTEGER;\n"  /* kind in the low 32 bits, flags in the high 32 */
    "    recBlocks*: INTEGER;\n"  /* record size in the low 32 bits, disk blocks in the high 32 */
    "    name*: ARRAY 48 OF CHAR\n"
    "  END;\n"
    "PROCEDURE PutChar*(c: INTEGER): INTEGER;\n"
    "PROCEDURE Exit*(code: INTEGER);\n"
    "PROCEDURE Yield*(): INTEGER;\n"
    "PROCEDURE Write*(h: INTEGER; VAR buf: ARRAY OF CHAR; off: INTEGER; n: INTEGER): INTEGER;\n"
    "PROCEDURE Read*(h: INTEGER; VAR buf: ARRAY OF CHAR; off: INTEGER; n: INTEGER): INTEGER;\n"
    "PROCEDURE Open*(name: ARRAY OF CHAR; flags: INTEGER): INTEGER;\n"
    "PROCEDURE Close*(h: INTEGER): INTEGER;\n"
    "PROCEDURE Seek*(h: INTEGER; offset: INTEGER; whence: INTEGER): INTEGER;\n"
    "PROCEDURE Stat*(name: ARRAY OF CHAR; VAR info: Info): INTEGER;\n"
    "PROCEDURE List*(index: INTEGER; VAR info: Info): INTEGER;\n"
    "PROCEDURE Create*(name: ARRAY OF CHAR; kind: INTEGER; recSize: INTEGER): INTEGER;\n"
    "PROCEDURE Remove*(name: ARRAY OF CHAR): INTEGER;\n"
    "PROCEDURE Stamp*(name: ARRAY OF CHAR): INTEGER;\n"
    "PROCEDURE GetId*(): INTEGER;\n"
    "PROCEDURE Spawn*(name: ARRAY OF CHAR; arg: INTEGER; VAR msg: ARRAY OF CHAR): INTEGER;\n"
    "PROCEDURE Wait*(id: INTEGER; VAR code: INTEGER): INTEGER;\n"
    "PROCEDURE EventOpen*(name: ARRAY OF CHAR; flags: INTEGER): INTEGER;\n"
    "PROCEDURE EventClose*(h: INTEGER): INTEGER;\n"
    "PROCEDURE EventCause*(h: INTEGER): INTEGER;\n"
    "PROCEDURE EventWait*(h: INTEGER; ms: INTEGER): INTEGER;\n"
    "PROCEDURE EventReset*(h: INTEGER): INTEGER;\n"
    "PROCEDURE EventProbe*(h: INTEGER): INTEGER;\n"
    "PROCEDURE CpuId*(): INTEGER;\n"
    "PROCEDURE Ticks*(): INTEGER;\n"
    "END Kernel.\n";

enum tmpl { DIRECT, STRLEN, RANGE, WAIT };

static const struct kimpl {
    const char *name;
    int sys;
    enum tmpl t;
} IMPLS[] = {
    {"PutChar", 1, DIRECT}, {"Exit", 2, DIRECT},    {"Yield", 3, DIRECT},  {"Write", 4, RANGE},
    {"Read", 5, RANGE},     {"Open", 6, STRLEN},    {"Close", 7, DIRECT},  {"Seek", 8, DIRECT},
    {"Stat", 9, STRLEN},    {"List", 10, DIRECT},   {"Create", 11, STRLEN}, {"Remove", 12, STRLEN},
    {"Stamp", 13, STRLEN},  {"GetId", 14, DIRECT},  {"Spawn", 15, STRLEN},  {"Wait", 16, WAIT},
    {"EventOpen", 18, STRLEN}, {"EventClose", 19, DIRECT}, {"EventCause", 20, DIRECT},
    {"EventWait", 21, DIRECT}, {"EventReset", 22, DIRECT}, {"EventProbe", 23, DIRECT},
    {"CpuId", 24, DIRECT}, {"Ticks", 25, DIRECT},
};

/* registers */
enum { X0 = 0, T0 = 5, T1 = 6, A0 = 10, A1 = 11, A2 = 12, A3 = 13, A4 = 14, A7 = 17 };

static uint32_t i_type(unsigned op, unsigned f3, int rd, int rs1, int imm)
{
    return op | (unsigned)rd << 7 | f3 << 12 | (unsigned)rs1 << 15 | ((unsigned)imm & 0xfffu) << 20;
}

static uint32_t addi(int rd, int rs, int imm) { return i_type(0x13, 0, rd, rs, imm); }
static uint32_t add(int rd, int a, int b) { return 0x33u | (unsigned)rd << 7 | (unsigned)a << 15 | (unsigned)b << 20; }
static uint32_t sub(int rd, int a, int b) { return add(rd, a, b) | 0x40000000u; }
static uint32_t lbu(int rd, int rs, int imm) { return i_type(0x03, 4, rd, rs, imm); }
static uint32_t sd(int base, int val, int imm)
{
    return 0x23u | ((unsigned)imm & 31u) << 7 | 3u << 12 | (unsigned)base << 15 | (unsigned)val << 20 |
           (((unsigned)imm >> 5) & 0x7fu) << 25;
}

/* branch by `words` instructions (from the branch itself) */
static uint32_t branch(unsigned f3, int a, int b, int words)
{
    unsigned off = (unsigned)(words * 4);

    return 0x63u | ((off >> 11) & 1u) << 7 | ((off >> 1) & 15u) << 8 | f3 << 12 | (unsigned)a << 15 |
           (unsigned)b << 20 | ((off >> 5) & 63u) << 25 | ((off >> 12) & 1u) << 31;
}

static uint32_t jump(int words) /* jal x0 */
{
    unsigned off = (unsigned)(words * 4);

    return 0x6fu | ((off >> 12) & 255u) << 12 | ((off >> 11) & 1u) << 20 | ((off >> 1) & 1023u) << 21 |
           ((off >> 20) & 1u) << 31;
}

#define F_BEQ 0
#define F_BNE 1
#define F_BLT 4
#define F_BLTU 6
#define F_BGEU 7
#define ECALL 0x73u
#define RET 0x00008067u

static size_t emit_proc(uint32_t *w, const struct kimpl *k)
{
    size_t n = 0;

    switch (k->t) {
    case DIRECT:
        w[n++] = addi(A7, X0, k->sys);
        w[n++] = ECALL;
        w[n++] = RET;
        break;
    case STRLEN: /* a1 := the number of characters before the first NUL, at most the length */
        w[n++] = addi(T0, X0, 0);
        w[n++] = branch(F_BGEU, T0, A1, 6);
        w[n++] = add(T1, A0, T0);
        w[n++] = lbu(T1, T1, 0);
        w[n++] = branch(F_BEQ, T1, X0, 3);
        w[n++] = addi(T0, T0, 1);
        w[n++] = jump(-5);
        w[n++] = addi(A1, T0, 0);
        w[n++] = addi(A7, X0, k->sys);
        w[n++] = ECALL;
        w[n++] = RET;
        break;
    case RANGE: /* a3 = offset, a4 = count: 0 <= offset <= length (a2), count cut to what is left */
        w[n++] = branch(F_BLT, A3, X0, 11);
        w[n++] = branch(F_BLT, A4, X0, 10);
        w[n++] = branch(F_BLTU, A2, A3, 9);
        w[n++] = sub(T0, A2, A3);
        w[n++] = branch(F_BGEU, T0, A4, 2);
        w[n++] = addi(A4, T0, 0);
        w[n++] = add(A1, A1, A3);
        w[n++] = addi(A2, A4, 0);
        w[n++] = addi(A7, X0, k->sys);
        w[n++] = ECALL;
        w[n++] = RET;
        w[n++] = addi(A0, X0, -3); /* E_INVAL */
        w[n++] = RET;
        break;
    case WAIT: /* the exit code comes back in a1: store it through the VAR parameter */
        w[n++] = addi(T0, A1, 0);
        w[n++] = addi(A7, X0, k->sys);
        w[n++] = ECALL;
        w[n++] = branch(F_BNE, A0, X0, 2);
        w[n++] = sd(T0, A1, 0);
        w[n++] = RET;
        break;
    }
    return n;
}

static char *dup(const char *s)
{
    char *p = malloc(strlen(s) + 1);

    if (p != NULL) {
        strcpy(p, s);
    }
    return p;
}

static void say(char *why, size_t cap, const char *msg, const char *detail)
{
    if (why != NULL && cap > 0) {
        snprintf(why, cap, "%s%s", msg, detail != NULL ? detail : "");
    }
}

int ob_kernel(struct ob_code *out, char **symtext, char *why, size_t whycap)
{
    struct ob_unit u;
    struct ob_error err;
    uint32_t *words = NULL;
    size_t nw = 0, cap;
    int ok = -1, used[sizeof IMPLS / sizeof IMPLS[0]] = {0};
    char msg[200];

    memset(out, 0, sizeof *out);
    *symtext = NULL;
    if (ob_parse_symbols(KERNEL_INTERFACE, &u, &err) != 0 || ob_check(&u, NULL, NULL, &err) != 0) {
        snprintf(msg, sizeof msg, "internal error in the Kernel interface %d:%d: ", err.line, err.col);
        say(why, whycap, msg, err.msg);
        return -1;
    }
    cap = 8 + 16 * 16;
    words = malloc(cap * sizeof *words);
    out->exports = calloc(sizeof IMPLS / sizeof IMPLS[0] + 3, sizeof *out->exports);
    if (words == NULL || out->exports == NULL) {
        say(why, whycap, "out of memory", NULL);
        goto done;
    }
    words[nw++] = RET; /* $init and $types: nothing to do */
    for (const struct ob_node *d = u.module->b; d != NULL; d = d->next) {
        size_t k;

        if (d->kind != N_PROC || !d->exported) {
            continue;
        }
        for (k = 0; k < sizeof IMPLS / sizeof IMPLS[0] && strcmp(IMPLS[k].name, d->name) != 0; k++) {
        }
        if (k == sizeof IMPLS / sizeof IMPLS[0]) {
            say(why, whycap, "internal error: no code for Kernel.", d->name);
            goto done;
        }
        used[k] = 1;
        out->exports[out->nexports].name = dup(d->name);
        out->exports[out->nexports].sig = ob_signature(d->obj);
        out->exports[out->nexports].off = (uint64_t)nw * 4;
        if (out->exports[out->nexports].name == NULL || out->exports[out->nexports].sig == NULL) {
            out->nexports++;
            say(why, whycap, "out of memory", NULL);
            goto done;
        }
        out->nexports++;
        nw += emit_proc(words + nw, &IMPLS[k]);
    }
    for (size_t k = 0; k < sizeof IMPLS / sizeof IMPLS[0]; k++) {
        if (!used[k]) {
            say(why, whycap, "internal error: code for a procedure the interface lacks: ", IMPLS[k].name);
            goto done;
        }
    }
    out->exports[out->nexports].name = dup("$init");
    out->exports[out->nexports].sig = dup("$init()");
    out->exports[out->nexports].off = 0;
    out->nexports++;
    out->exports[out->nexports].name = dup("$types");
    out->exports[out->nexports].sig = ob_signature_types(u.module->obj->members);
    out->exports[out->nexports].off = 0;
    out->nexports++;
    for (int i = 0; i < out->nexports; i++) {
        if (out->exports[i].name == NULL || out->exports[i].sig == NULL) {
            say(why, whycap, "out of memory", NULL);
            goto done;
        }
    }
    out->code = malloc(nw * 4 + 1);
    if (out->code == NULL) {
        say(why, whycap, "out of memory", NULL);
        goto done;
    }
    for (size_t i = 0; i < nw; i++) {
        for (int b = 0; b < 4; b++) {
            out->code[i * 4 + (size_t)b] = (uint8_t)(words[i] >> (8 * b));
        }
    }
    out->size = nw * 4;
    out->init_off = 0;
    out->data_size = 0;
    *symtext = ob_symbol_text(&u); /* the interface in the form every importer reads */
    if (*symtext == NULL) {
        say(why, whycap, "out of memory", NULL);
        goto done;
    }
    ok = 0;
done:
    free(words);
    ob_unit_free(&u);
    if (ok != 0) {
        ob_code_free(out);
        free(*symtext);
        *symtext = NULL;
    }
    return ok;
}
