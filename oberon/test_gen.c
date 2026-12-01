/* Code generator tests: compile Oberon text, run the code in the RV64 simulator and
 * compare with what the language says (computed here by a separate C implementation
 * where the program is random, or known by hand where it is directed). */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "ob.h"
#include "rvsim.h"

#define BASE   ((uint64_t)0x100000000ull)
#define MEMSZ  ((uint64_t)0x200000)
#define STOP   ((uint64_t)0xdead0000ull)

static uint8_t memory[MEMSZ];
static struct rvsim sim;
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

/* ---- running programs ---- */

struct prog {
    struct ob_unit unit;
    struct ob_code code;
    uint64_t data_base; /* address of the data block */
    int ok;
};

static char out_buf[4096];
static size_t out_len;
static int64_t exit_code;
static uint64_t heap_next, heap_end; /* the simulated kernel's heap: a bump allocator */

static int on_ecall(struct rvsim *s, void *user)
{
    (void)user;
    switch (s->x[17]) {
    case 1:
        if (out_len < sizeof out_buf - 1) {
            out_buf[out_len++] = (char)s->x[10];
        }
        return 0;
    case 2:
        exit_code = (int64_t)s->x[10];
        return 1;
    case 17: { /* SYS_NEW: zeroed memory, 16-byte aligned, or 0 */
        uint64_t size = (s->x[10] + 15) & ~(uint64_t)15;

        if (s->x[10] == 0 || size > heap_end - heap_next) {
            s->x[10] = 0;
        } else {
            s->x[10] = heap_next;
            heap_next += size;
        }
        return 0;
    }
    default:
        return 1;
    }
}

/* Compile src. On failure prints why (unless quiet) and returns 0. */
static int build(struct prog *p, const char *src, int quiet)
{
    struct ob_error err;

    memset(p, 0, sizeof *p);
    if (ob_parse(src, &p->unit, &err) != 0) {
        if (!quiet) {
            printf("parse error %d:%d %s\n", err.line, err.col, err.msg);
        }
        return 0;
    }
    if (ob_check(&p->unit, NULL, NULL, &err) != 0) {
        if (!quiet) {
            printf("check error %d:%d %s\n", err.line, err.col, err.msg);
        }
        ob_unit_free(&p->unit);
        return 0;
    }
    if (ob_gen(&p->unit, &p->code, &err) != 0) {
        if (!quiet) {
            printf("gen error %d:%d %s\n", err.line, err.col, err.msg);
        }
        ob_unit_free(&p->unit);
        return 0;
    }
    {
        uint64_t data_off = (p->code.size + 4095) & ~(uint64_t)4095;

        if (ob_code_link(&p->code, data_off) != 0 || data_off + p->code.data_size > MEMSZ / 2) {
            printf("link failed\n");
            ob_code_free(&p->code);
            ob_unit_free(&p->unit);
            return 0;
        }
        memset(memory, 0, MEMSZ);
        rv_init(&sim, memory, BASE, MEMSZ);
        sim.stop_pc = STOP;
        sim.max_steps = 20000000;
        sim.ecall = on_ecall;
        rv_write(&sim, BASE, p->code.code, p->code.size);
        p->data_base = BASE + data_off;
        heap_next = BASE + MEMSZ / 2;
        heap_end = BASE + MEMSZ - 512 * 1024; /* the stack is above */
    }
    p->ok = 1;
    return 1;
}

static void unbuild(struct prog *p)
{
    if (p->ok) {
        ob_code_free(&p->code);
        ob_unit_free(&p->unit);
        p->ok = 0;
    }
}

enum { R_RETURNED, R_EXITED, R_FAULT, R_LIMIT };

struct res {
    int kind;
    int64_t v;
    uint64_t steps;
};

static const struct ob_sym *find_sym(const struct prog *p, const char *name)
{
    for (int i = 0; i < p->code.nsyms; i++) {
        if (strcmp(p->code.syms[i].name, name) == 0) {
            return &p->code.syms[i];
        }
    }
    return NULL;
}

static struct res run_at(uint64_t off, int n, const int64_t *args)
{
    struct res r = {R_FAULT, 0, 0};
    enum rv_stop st;

    memset(sim.x, 0, sizeof sim.x);
    sim.pc = BASE + off;
    sim.x[1] = STOP;
    sim.x[2] = BASE + MEMSZ - 64;
    for (int i = 0; i < n; i++) {
        sim.x[10 + i] = (uint64_t)args[i];
    }
    sim.steps = 0;
    sim.fault = RVF_NONE;
    st = rv_run(&sim);
    r.steps = sim.steps;
    switch (st) {
    case RV_RETURNED:
        r.kind = R_RETURNED;
        r.v = (int64_t)sim.x[10];
        break;
    case RV_EXITED:
        r.kind = R_EXITED;
        r.v = exit_code;
        break;
    case RV_LIMIT:
        r.kind = R_LIMIT;
        break;
    default:
        r.kind = R_FAULT;
        printf("  fault: %s at pc %#llx addr %#llx\n", rv_fault_name(sim.fault),
               (unsigned long long)(sim.fault_pc - BASE), (unsigned long long)sim.fault_addr);
        break;
    }
    return r;
}

static struct res call(struct prog *p, const char *proc, int n, const int64_t *args)
{
    const struct ob_sym *s = find_sym(p, proc);

    if (s == NULL || !s->is_proc) {
        printf("no procedure %s\n", proc);
        failures++;
        return (struct res){R_FAULT, 0, 0};
    }
    return run_at(s->off, n, args);
}

static struct res init(struct prog *p) { return run_at(p->code.init_off, 0, NULL); }

static int64_t global(const struct prog *p, const char *name)
{
    const struct ob_sym *s = find_sym(p, name);
    int64_t v = 0;

    if (s == NULL || s->is_proc) {
        printf("no variable %s\n", name);
        failures++;
        return 0;
    }
    rv_read(&sim, p->data_base + s->off, &v, 8);
    return v;
}

static int64_t global_word(const struct prog *p, const char *name, int index)
{
    const struct ob_sym *s = find_sym(p, name);
    int64_t v = 0;

    rv_read(&sim, p->data_base + s->off + 8 * (uint64_t)index, &v, 8);
    return v;
}

/* Build `src`, run `proc` with the given arguments (after the module body) and expect
 * the value `want`. */
static void expect(const char *what, const char *src, const char *proc, int64_t want, int n, ...)
{
    struct prog p;
    int64_t args[8];
    va_list ap;
    struct res r;

    va_start(ap, n);
    for (int i = 0; i < n; i++) {
        args[i] = va_arg(ap, int64_t);
    }
    va_end(ap);
    if (!build(&p, src, 0)) {
        check(0, "%s: did not compile", what);
        return;
    }
    r = init(&p);
    check(r.kind == R_RETURNED, "%s: module body ended with kind %d", what, r.kind);
    r = call(&p, proc, n, args);
    check(r.kind == R_RETURNED && r.v == want, "%s: kind %d, got %lld, want %lld", what, r.kind,
          (long long)r.v, (long long)want);
    unbuild(&p);
}

/* The program must end with the trap whose exit code is -(100 + code). */
static void expect_trap(const char *what, const char *src, const char *proc, int code, int n, ...)
{
    struct prog p;
    int64_t args[8];
    va_list ap;
    struct res r;

    va_start(ap, n);
    for (int i = 0; i < n; i++) {
        args[i] = va_arg(ap, int64_t);
    }
    va_end(ap);
    if (!build(&p, src, 0)) {
        check(0, "%s: did not compile", what);
        return;
    }
    r = init(&p);
    if (r.kind == R_RETURNED) {
        r = call(&p, proc, n, args);
    }
    check(r.kind == R_EXITED && r.v == -(100 + code), "%s: kind %d value %lld, want trap %d", what,
          r.kind, (long long)r.v, code);
    unbuild(&p);
}

/* The source must be rejected by the generator with a message containing `msg`. */
static void expect_gen_error(const char *what, const char *src, const char *msg)
{
    struct ob_unit u;
    struct ob_code c;
    struct ob_error err;

    if (ob_parse(src, &u, &err) != 0) {
        check(0, "%s: parse error %d:%d %s", what, err.line, err.col, err.msg);
        return;
    }
    if (ob_check(&u, NULL, NULL, &err) != 0) {
        check(strstr(err.msg, msg) != NULL, "%s: front end error %d:%d %s", what, err.line, err.col,
              err.msg);
        ob_unit_free(&u);
        return;
    }
    if (ob_gen(&u, &c, &err) == 0) {
        check(0, "%s: generated code, expected an error", what);
        ob_code_free(&c);
    } else {
        check(strstr(err.msg, msg) != NULL, "%s: message \"%s\", want \"%s\"", what, err.msg, msg);
    }
    ob_unit_free(&u);
}

#define M(decl, body) "MODULE M; " decl " BEGIN " body " END M."
#define MX(decl) "MODULE M; " decl " END M."

/* ---- constants ---- */

static void test_constants(void)
{
    static const int64_t v[] = {
        0, 1, -1, 2047, 2048, -2048, -2049, 4095, 4096, 4097, 0x7ff, 0x800, 0xfff, 0x1000,
        0x7fffffff, 0x80000000LL, -0x80000000LL, -0x80000001LL, 0xffffffffLL, 0x100000000LL,
        0x123456789abcdefLL, -0x123456789abcdefLL, 0x7fffffffffffffffLL, INT64_MIN, INT64_MIN + 1,
        0x7ffffffffffff800LL, 0x7ffffffffffff7ffLL, 0x0000800000000000LL, 0x00000fff00000fffLL,
        0x00000000fffff800LL, 0x00000000fffff7ffLL, -0x7ffff800LL, 0x7ffff800LL, 0x7ffff7ffLL,
        0x7fffffffLL - 0x7ff, 1000000007LL, -1000000007LL, 0x5555555555555555LL,
        (int64_t)0xaaaaaaaaaaaaaaaaULL,
    };
    char src[300];

    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        /* the value goes through a variable so that it is loaded, not folded away */
        if (v[i] == INT64_MIN) {
            snprintf(src, sizeof src,
                     M("VAR x: INTEGER; PROCEDURE F(): INTEGER; BEGIN x := 8000000000000000H;"
                       " RETURN x END F;", ""));
        } else {
            snprintf(src, sizeof src,
                     M("VAR x: INTEGER; PROCEDURE F(): INTEGER; BEGIN x := (%s%lld); RETURN x END F;",
                       ""),
                     v[i] < 0 ? "-" : "", (long long)(v[i] < 0 ? -v[i] : v[i]));
        }
        expect("constant", src, "F", v[i], 0);
    }
}


/* ---- random integer expressions against a C reference ---- */

static uint64_t rng = 88172645463325252ull;

static uint64_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static int rndn(int n) { return (int)(rnd() % (uint64_t)n); }

enum { E_CONST, E_VAR, E_NEG, E_ADD, E_SUB, E_MUL, E_DIVC, E_MODC, E_DIVV, E_MODV, E_ABS,
       E_LSL, E_ASR, E_ROR, E_LSLV, E_ASRV, E_RORV, E_ADD3, E_NEGF, E_NKINDS };

struct ex {
    int kind;
    int64_t c;
    int var;
    struct ex *a, *b, *d;
};

static struct ex exs[8192];
static int nex;

static struct ex *mk(int kind, struct ex *a, struct ex *b, struct ex *d)
{
    struct ex *e = &exs[nex++];

    e->kind = kind;
    e->a = a;
    e->b = b;
    e->d = d;
    return e;
}

static const int64_t interesting[] = {
    0, 1, -1, 2, -2, 3, 7, -7, 8, 100, -100, 255, 256, 2047, 2048, 4096, 65535, 0x7fffffff,
    0x80000000LL, 0x7fffffffffffffffLL, INT64_MIN, INT64_MIN + 1, 0x123456789abcdefLL,
    -0x123456789abcdefLL, 63, 64, 65, -64,
};
#define NINTERESTING ((int)(sizeof interesting / sizeof interesting[0]))

static int64_t rand_value(void)
{
    if (rndn(3) == 0) {
        return (int64_t)rnd();
    }
    if (rndn(2) == 0) {
        return interesting[rndn(NINTERESTING)];
    }
    return (int64_t)(rnd() % 2001) - 1000;
}

static struct ex *gen_ex(int depth)
{
    int leaf = depth <= 0 || rndn(10) < 2;
    int k;
    struct ex *e, *a, *b;

    if (leaf) {
        if (rndn(3) == 0) {
            e = mk(E_CONST, NULL, NULL, NULL);
            e->c = rand_value();
        } else {
            e = mk(E_VAR, NULL, NULL, NULL);
            e->var = rndn(3);
        }
        return e;
    }
    k = E_NEG + rndn(E_NKINDS - E_NEG);
    a = gen_ex(depth - 1 - (rndn(3) == 0 ? 1 : 0));
    b = gen_ex(depth - 1);
    e = mk(k, a, b, NULL);
    switch (k) {
    case E_DIVC:
    case E_MODC: {
        static const int64_t divs[] = {1, 2, 3, 4, 7, 8, 10, 16, 100, 1024, 4096, 2048, 2047,
                                       1048576, 1099511627776LL, 4611686018427387904LL,
                                       1000000007, 0x7fffffffffffffffLL};

        e->c = divs[rndn((int)(sizeof divs / sizeof divs[0]))];
        break;
    }
    case E_LSL:
    case E_ASR:
    case E_ROR: {
        static const int64_t sh[] = {0, 1, 2, 5, 11, 12, 31, 32, 33, 63, 64, 65, 100, -1};

        e->c = sh[rndn((int)(sizeof sh / sizeof sh[0]))];
        break;
    }
    case E_ADD3:
        e->d = gen_ex(depth - 1);
        break;
    default:
        break;
    }
    return e;
}

static char *sbuf;
static size_t slen, scap;

static void app(const char *fmt, ...)
{
    va_list ap, ap2;
    int n;

    va_start(ap, fmt);
    va_copy(ap2, ap);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (slen + (size_t)n + 1 > scap) {
        scap = (slen + (size_t)n + 1) * 2;
        sbuf = realloc(sbuf, scap);
    }
    vsnprintf(sbuf + slen, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    slen += (size_t)n;
}

static void print_ex(const struct ex *e)
{
    static const char *op2[] = {[E_ADD] = "+", [E_SUB] = "-", [E_MUL] = "*"};
    static const char *shn[] = {[E_LSL] = "LSL", [E_ASR] = "ASR", [E_ROR] = "ROR",
                                [E_LSLV] = "LSL", [E_ASRV] = "ASR", [E_RORV] = "ROR"};

    switch (e->kind) {
    case E_CONST:
        if (e->c == INT64_MIN) {
            app("(-9223372036854775807 - 1)");
        } else if (e->c < 0) {
            app("(-%lld)", (long long)-e->c);
        } else {
            app("%lld", (long long)e->c);
        }
        break;
    case E_VAR:
        app("%c", "xyz"[e->var]);
        break;
    case E_NEG:
        app("(-");
        print_ex(e->a);
        app(")");
        break;
    case E_ABS:
        app("ABS(");
        print_ex(e->a);
        app(")");
        break;
    case E_ADD:
    case E_SUB:
    case E_MUL:
        app("(");
        print_ex(e->a);
        app(" %s ", op2[e->kind]);
        print_ex(e->b);
        app(")");
        break;
    case E_DIVC:
    case E_MODC:
        app("(");
        print_ex(e->a);
        app(" %s %lld)", e->kind == E_DIVC ? "DIV" : "MOD", (long long)e->c);
        break;
    case E_DIVV:
    case E_MODV:
        app("(");
        print_ex(e->a);
        app(" %s ((", e->kind == E_DIVV ? "DIV" : "MOD");
        print_ex(e->b);
        app(" MOD 1000) + 1))");
        break;
    case E_LSL:
    case E_ASR:
    case E_ROR:
        app("%s(", shn[e->kind]);
        print_ex(e->a);
        if (e->c < 0) {
            app(", (-%lld))", (long long)-e->c);
        } else {
            app(", %lld)", (long long)e->c);
        }
        break;
    case E_LSLV:
    case E_ASRV:
    case E_RORV:
        app("%s(", shn[e->kind]);
        print_ex(e->a);
        app(", ");
        print_ex(e->b);
        app(")");
        break;
    case E_ADD3:
        app("Add3(");
        print_ex(e->a);
        app(", ");
        print_ex(e->b);
        app(", ");
        print_ex(e->d);
        app(")");
        break;
    case E_NEGF:
        app("Neg(");
        print_ex(e->a);
        app(")");
        break;
    }
}

static int64_t floor_div(int64_t x, int64_t y)
{
    int64_t q = x / y, r = x % y;

    return r < 0 ? q - 1 : q;
}

static int64_t floor_mod(int64_t x, int64_t y)
{
    int64_t r = x % y;

    return r < 0 ? r + y : r;
}

static int64_t eval_ex(const struct ex *e, const int64_t v[3])
{
    uint64_t a, b;
    int64_t x, y;

    switch (e->kind) {
    case E_CONST: return e->c;
    case E_VAR: return v[e->var];
    case E_NEG: return (int64_t)(0 - (uint64_t)eval_ex(e->a, v));
    case E_ABS:
        x = eval_ex(e->a, v);
        return x < 0 ? (int64_t)(0 - (uint64_t)x) : x;
    case E_ADD:
    case E_SUB:
    case E_MUL:
        a = (uint64_t)eval_ex(e->a, v);
        b = (uint64_t)eval_ex(e->b, v);
        return (int64_t)(e->kind == E_ADD ? a + b : e->kind == E_SUB ? a - b : a * b);
    case E_DIVC: return floor_div(eval_ex(e->a, v), e->c);
    case E_MODC: return floor_mod(eval_ex(e->a, v), e->c);
    case E_DIVV:
    case E_MODV:
        x = eval_ex(e->a, v);
        y = floor_mod(eval_ex(e->b, v), 1000) + 1;
        return e->kind == E_DIVV ? floor_div(x, y) : floor_mod(x, y);
    case E_LSL:
    case E_ASR:
    case E_ROR:
    case E_LSLV:
    case E_ASRV:
    case E_RORV: {
        int64_t n = (e->kind == E_LSL || e->kind == E_ASR || e->kind == E_ROR)
                        ? e->c : eval_ex(e->b, v);
        unsigned k = (unsigned)(n & 63);
        uint64_t u = (uint64_t)eval_ex(e->a, v);

        if (e->kind == E_LSL || e->kind == E_LSLV) {
            return (int64_t)(u << k);
        }
        if (e->kind == E_ASR || e->kind == E_ASRV) {
            return (int64_t)u >> k;
        }
        return (int64_t)(k == 0 ? u : (u >> k) | (u << (64 - k)));
    }
    case E_ADD3: {
        uint64_t p = (uint64_t)eval_ex(e->a, v), q = (uint64_t)eval_ex(e->b, v),
                 r = (uint64_t)eval_ex(e->d, v);

        return (int64_t)(p + q * 3 + r);
    }
    case E_NEGF: return (int64_t)(0 - (uint64_t)eval_ex(e->a, v));
    }
    return 0;
}

static void test_expression_fuzz(int count)
{
    static const char *header =
        "MODULE M;\n"
        "PROCEDURE Add3(a, b, c: INTEGER): INTEGER; RETURN a + b * 3 + c END Add3;\n"
        "PROCEDURE Neg(a: INTEGER): INTEGER; RETURN -a END Neg;\n"
        "PROCEDURE F(x, y, z: INTEGER): INTEGER; RETURN ";

    for (int i = 0; i < count; i++) {
        struct ex *e;
        struct prog p;
        int bad = 0;

        nex = 0;
        e = gen_ex(2 + rndn(8));
        slen = 0;
        app("%s", header);
        print_ex(e);
        app(" END F;\nEND M.");
        if (!build(&p, sbuf, 0)) {
            check(0, "fuzz %d did not compile:\n%s", i, sbuf);
            continue;
        }
        for (int t = 0; t < 8 && !bad; t++) {
            int64_t v[3], want;
            struct res r;

            for (int k = 0; k < 3; k++) {
                v[k] = rand_value();
            }
            want = eval_ex(e, v);
            r = call(&p, "F", 3, v);
            if (r.kind != R_RETURNED || r.v != want) {
                check(0, "fuzz %d: x=%lld y=%lld z=%lld kind %d got %lld want %lld\n%s", i,
                      (long long)v[0], (long long)v[1], (long long)v[2], r.kind,
                      (long long)r.v, (long long)want, sbuf);
                bad = 1;
            }
        }
        if (!bad) {
            check(1, "");
        }
        unbuild(&p);
    }
}

/* ---- statements ---- */

static void test_control(void)
{
    const char *sign =
        MX("VAR t: INTEGER; PROCEDURE Sign(x: INTEGER): INTEGER; VAR r: INTEGER;"
           " BEGIN IF x < 0 THEN r := -1 ELSIF x = 0 THEN r := 0 ELSE r := 1 END; RETURN r END Sign;");
    const char *loops =
        MX("VAR t: INTEGER;"
           " PROCEDURE Gcd(a, b: INTEGER): INTEGER;"
           " BEGIN WHILE b # 0 DO t := a MOD b; a := b; b := t END; RETURN a END Gcd;"
           " PROCEDURE Steps(n: INTEGER): INTEGER; VAR c: INTEGER;"
           " BEGIN c := 0; WHILE n # 1 DO IF ODD(n) THEN n := 3 * n + 1 ELSE n := n DIV 2 END;"
           " INC(c) END; RETURN c END Steps;"
           " PROCEDURE Sub(a, b: INTEGER): INTEGER;"
           " BEGIN WHILE a > b DO a := a - b ELSIF b > a DO b := b - a END; RETURN a END Sub;"
           " PROCEDURE Rep(n: INTEGER): INTEGER; VAR s, i: INTEGER;"
           " BEGIN s := 0; i := 1; REPEAT s := s + i; INC(i) UNTIL i > n; RETURN s END Rep;"
           " PROCEDURE ForUp(n: INTEGER): INTEGER; VAR s, i: INTEGER;"
           " BEGIN s := 0; FOR i := 1 TO n DO s := s + i END; RETURN s END ForUp;"
           " PROCEDURE By1(a, b: INTEGER): INTEGER; VAR s, i: INTEGER;"
           " BEGIN s := 0; FOR i := a TO b DO s := s * 10 + i END; RETURN s END By1;"
           " PROCEDURE By2(a, b: INTEGER): INTEGER; VAR s, i: INTEGER;"
           " BEGIN s := 0; FOR i := a TO b BY 2 DO s := s * 10 + i END; RETURN s END By2;"
           " PROCEDURE ByM1(a, b: INTEGER): INTEGER; VAR s, i: INTEGER;"
           " BEGIN s := 0; FOR i := a TO b BY -1 DO s := s * 10 + i END; RETURN s END ByM1;"
           " PROCEDURE Down(): INTEGER; VAR s, i: INTEGER;"
           " BEGIN s := 0; FOR i := 10 TO 1 BY -3 DO s := s + i END; RETURN s END Down;"
           " PROCEDURE Up4(): INTEGER; VAR s, i: INTEGER;"
           " BEGIN s := 0; FOR i := 0 TO 9 BY 4 DO s := s + i END; RETURN s END Up4;"
           " PROCEDURE Limit(): INTEGER; VAR i, n, c: INTEGER;"
           " BEGIN n := 5; c := 0; FOR i := 1 TO n DO n := 100; INC(c) END; RETURN c END Limit;"
           " PROCEDURE After(): INTEGER; VAR i: INTEGER;"
           " BEGIN FOR i := 1 TO 3 DO END; RETURN i END After;"
           " PROCEDURE AfterDown(): INTEGER; VAR i: INTEGER;"
           " BEGIN FOR i := 3 TO 1 BY -1 DO END; RETURN i END AfterDown;"
           " PROCEDURE Big(): INTEGER; VAR i, c: INTEGER;"
           " BEGIN c := 0; FOR i := 0 TO 10000 BY 3000 DO INC(c) END; RETURN c END Big;"
           " PROCEDURE BigDown(): INTEGER; VAR i, c: INTEGER;"
           " BEGIN c := 0; FOR i := 10000 TO 0 BY -3000 DO INC(c) END; RETURN c END BigDown;"
           " PROCEDURE Nest(): INTEGER; VAR i, j, c: INTEGER;"
           " BEGIN c := 0; FOR i := 1 TO 4 DO FOR j := i TO 4 DO INC(c) END END; RETURN c END Nest;"
           " PROCEDURE Glob(): INTEGER;"
           " BEGIN t := 0; FOR t := 1 TO 6 DO END; RETURN t END Glob;");
    const char *cases =
        MX("CONST Neg5 = -5; Neg1 = -1; PROCEDURE C(x: INTEGER): INTEGER; VAR r: INTEGER;"
           " BEGIN CASE x OF 1: r := 10 | 2, 3: r := 20 | 4..6: r := 30 | Neg5..Neg1: r := 40 |"
           " 100: r := 50 END; RETURN r END C;"
           " PROCEDURE Ch(c: CHAR): INTEGER; VAR r: INTEGER;"
           " BEGIN CASE c OF \"a\"..\"z\": r := 1 | \"0\"..\"9\": r := 2 | \"_\": r := 3 END;"
           " RETURN r END Ch;"
           " PROCEDURE Wide(x: INTEGER): INTEGER; VAR r: INTEGER;"
           " BEGIN CASE x OF 0..4095: r := 1 | 5000..9223372036854775807: r := 2 END;"
           " RETURN r END Wide;");

    expect("Sign -", sign, "Sign", -1, 1, (int64_t)-5);
    expect("Sign 0", sign, "Sign", 0, 1, (int64_t)0);
    expect("Sign +", sign, "Sign", 1, 1, (int64_t)9);
    expect("gcd", loops, "Gcd", 6, 2, (int64_t)48, (int64_t)18);
    expect("gcd 1", loops, "Gcd", 1, 2, (int64_t)17, (int64_t)5);
    expect("collatz 6", loops, "Steps", 8, 1, (int64_t)6);
    expect("collatz 27", loops, "Steps", 111, 1, (int64_t)27);
    expect("while elsif", loops, "Sub", 6, 2, (int64_t)12, (int64_t)18);
    expect("while elsif 2", loops, "Sub", 7, 2, (int64_t)35, (int64_t)14);
    expect("repeat", loops, "Rep", 55, 1, (int64_t)10);
    expect("repeat once", loops, "Rep", 1, 1, (int64_t)0);
    expect("for", loops, "ForUp", 55, 1, (int64_t)10);
    expect("for none", loops, "ForUp", 0, 1, (int64_t)0);
    expect("for by 1", loops, "By1", 123, 2, (int64_t)1, (int64_t)3);
    expect("for by 2", loops, "By2", 135, 2, (int64_t)1, (int64_t)5);
    expect("for by 2 even end", loops, "By2", 135, 2, (int64_t)1, (int64_t)6);
    expect("for by -1", loops, "ByM1", 321, 2, (int64_t)3, (int64_t)1);
    expect("for down", loops, "Down", 22, 0);
    expect("for up 4", loops, "Up4", 12, 0);
    expect("for limit once", loops, "Limit", 5, 0);
    expect("for after", loops, "After", 4, 0);
    expect("for after down", loops, "AfterDown", 0, 0);
    expect("for big step", loops, "Big", 4, 0);
    expect("for big step down", loops, "BigDown", 4, 0);
    expect("for nested", loops, "Nest", 10, 0);
    expect("for global", loops, "Glob", 7, 0);
    {
        const char *ctl =
            MX("PROCEDURE Outer(): INTEGER; VAR i, s: INTEGER;"
               "   PROCEDURE Run(); BEGIN FOR i := 1 TO 4 DO s := s + i END END Run;"
               " BEGIN s := 0; Run(); RETURN s * 10 + i END Outer;"
               " PROCEDURE Ctl(VAR k: INTEGER): INTEGER; VAR s: INTEGER;"
               " BEGIN s := 0; FOR k := 1 TO 3 DO s := s + k END; RETURN s END Ctl;"
               " PROCEDURE Caller(): INTEGER; VAR q, r: INTEGER; BEGIN r := Ctl(q); RETURN r * 10 + q END Caller;"
               " PROCEDURE Sel(): INTEGER; VAR x, r: INTEGER;"
               "   PROCEDURE In(): INTEGER; VAR r: INTEGER;"
               "   BEGIN CASE x OF 1: r := 10 | 2: r := 20 END; RETURN r END In;"
               " BEGIN x := 2; r := In(); RETURN r END Sel;");

        expect("for with an outer variable", ctl, "Outer", 105, 0);
        expect("for with a VAR parameter", ctl, "Caller", 64, 0);
        expect("case on an outer variable", ctl, "Sel", 20, 0);
    }
    expect("case 1", cases, "C", 10, 1, (int64_t)1);
    expect("case 2", cases, "C", 20, 1, (int64_t)2);
    expect("case 3", cases, "C", 20, 1, (int64_t)3);
    expect("case 4", cases, "C", 30, 1, (int64_t)4);
    expect("case 6", cases, "C", 30, 1, (int64_t)6);
    expect("case -3", cases, "C", 40, 1, (int64_t)-3);
    expect("case -5", cases, "C", 40, 1, (int64_t)-5);
    expect("case -1", cases, "C", 40, 1, (int64_t)-1);
    expect("case 100", cases, "C", 50, 1, (int64_t)100);
    expect_trap("case 7", cases, "C", 5, 1, (int64_t)7);
    expect_trap("case 0", cases, "C", 5, 1, (int64_t)0);
    expect_trap("case -6", cases, "C", 5, 1, (int64_t)-6);
    expect("case char a", cases, "Ch", 1, 1, (int64_t)'a');
    expect("case char z", cases, "Ch", 1, 1, (int64_t)'z');
    expect("case char 5", cases, "Ch", 2, 1, (int64_t)'5');
    expect("case char _", cases, "Ch", 3, 1, (int64_t)'_');
    expect_trap("case char A", cases, "Ch", 5, 1, (int64_t)'A');
    expect("case wide lo", cases, "Wide", 1, 1, (int64_t)4095);
    expect("case wide hi", cases, "Wide", 2, 1, (int64_t)INT64_MAX);
    expect("case wide mid", cases, "Wide", 2, 1, (int64_t)5000);
    expect_trap("case wide gap", cases, "Wide", 5, 1, (int64_t)4096);
    expect_trap("case wide neg", cases, "Wide", 5, 1, (int64_t)-1);
}

static void test_procedures(void)
{
    const char *rec =
        MX("PROCEDURE Fact(n: INTEGER): INTEGER; VAR r: INTEGER;"
           " BEGIN IF n <= 1 THEN r := 1 ELSE r := n * Fact(n - 1) END; RETURN r END Fact;"
           " PROCEDURE Fib(n: INTEGER): INTEGER; VAR r: INTEGER;"
           " BEGIN IF n < 2 THEN r := n ELSE r := Fib(n - 1) + Fib(n - 2) END; RETURN r END Fib;");
    const char *args =
        MX("PROCEDURE Id(x: INTEGER): INTEGER; RETURN x END Id;"
           " PROCEDURE Eight(a, b, c, d, e, f, g, h: INTEGER): INTEGER;"
           " RETURN a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h END Eight;"
           " PROCEDURE Direct(): INTEGER; RETURN Eight(1, 2, 3, 4, 5, 6, 7, 8) END Direct;"
           " PROCEDURE Block(): INTEGER;"
           " RETURN Eight(Id(1), Id(2), 3, Id(4), 5, 6, 7, Id(8)) END Block;"
           " PROCEDURE Nested(): INTEGER;"
           " RETURN Eight(Eight(1, 1, 1, 1, 1, 1, 1, 1), 2, 3, 4, 5, 6, 7, 8) END Nested;"
           " PROCEDURE Live(a, b, c, d: INTEGER): INTEGER;"
           " RETURN a + Id(b) * (c + Id(d)) END Live;"
           " PROCEDURE Deep(x: INTEGER): INTEGER;"
           " RETURN 1 + (2 + (3 + (4 + (5 + (6 + (7 + (8 + (9 + (10 + Id(x)))))))))) END Deep;"
           " PROCEDURE DeepL(x: INTEGER): INTEGER;"
           " RETURN ((((((((((Id(x) + 1) * 2) + 3) * 4) + 5) * 6) + 7) * 8) + 9) * 10) END DeepL;"
           " PROCEDURE Mixed(x: INTEGER): INTEGER;"
           " RETURN Id(x) - (Id(2) * (Id(3) - (Id(4) * (Id(5) - (Id(6) * (Id(7) - Id(8))))))) END Mixed;");
    const char *nest =
        MX("PROCEDURE Outer(n: INTEGER): INTEGER; VAR a: INTEGER;"
           "   PROCEDURE Mid(m: INTEGER): INTEGER; VAR b: INTEGER;"
           "     PROCEDURE Inner(k: INTEGER): INTEGER;"
           "     BEGIN a := a + k; b := b + 1; RETURN a * 100 + b END Inner;"
           "   BEGIN b := m; RETURN Inner(5) + Inner(6) END Mid;"
           " BEGIN a := n; RETURN Mid(7) END Outer;"
           " PROCEDURE Sum(n: INTEGER): INTEGER; VAR total: INTEGER;"
           "   PROCEDURE Add(k: INTEGER);"
           "   BEGIN IF k > 0 THEN total := total + k; Add(k - 1) END END Add;"
           " BEGIN total := 0; Add(n); RETURN total END Sum;"
           " PROCEDURE P(n: INTEGER): INTEGER; VAR x: INTEGER;"
           "   PROCEDURE A(): INTEGER; BEGIN RETURN x + 1 END A;"
           "   PROCEDURE B(): INTEGER; BEGIN RETURN A() * 2 END B;"
           " BEGIN x := n; RETURN B() END P;"
           " PROCEDURE R(n: INTEGER): INTEGER; VAR r: INTEGER;"
           "   PROCEDURE Down(): INTEGER; BEGIN RETURN R(n - 1) + 1 END Down;"
           " BEGIN IF n = 0 THEN r := 0 ELSE r := Down() END; RETURN r END R;"
           " PROCEDURE Deep3(n: INTEGER): INTEGER; VAR a: INTEGER;"
           "   PROCEDURE L2(): INTEGER;"
           "     PROCEDURE L3(): INTEGER;"
           "       PROCEDURE L4(): INTEGER; BEGIN a := a * 2; RETURN a + n END L4;"
           "     BEGIN RETURN L4() + L4() END L3;"
           "   BEGIN RETURN L3() END L2;"
           " BEGIN a := 1; RETURN L2() END Deep3;");
    const char *var =
        MX("TYPE Rec = RECORD x, y: INTEGER END; VAR g: ARRAY 4 OF INTEGER; gi: INTEGER;"
           " gr: Rec;"
           " PROCEDURE Swap(VAR a, b: INTEGER); VAR t: INTEGER; BEGIN t := a; a := b; b := t END Swap;"
           " PROCEDURE Locals(): INTEGER; VAR x, y: INTEGER;"
           " BEGIN x := 3; y := 8; Swap(x, y); RETURN x * 10 + y END Locals;"
           " PROCEDURE Elems(): INTEGER; BEGIN g[1] := 4; g[2] := 9; Swap(g[1], g[2]);"
           " RETURN g[1] * 10 + g[2] END Elems;"
           " PROCEDURE Fields(): INTEGER; BEGIN gr.x := 1; gr.y := 2; Swap(gr.x, gr.y);"
           " RETURN gr.x * 10 + gr.y END Fields;"
           " PROCEDURE Glob(): INTEGER; BEGIN gi := 5; g[0] := 6; Swap(gi, g[0]);"
           " RETURN gi * 10 + g[0] END Glob;"
           " PROCEDURE Pass(VAR a: INTEGER); BEGIN Swap(a, gi) END Pass;"
           " PROCEDURE Through(): INTEGER; VAR l: INTEGER; BEGIN l := 1; gi := 2; Pass(l);"
           " RETURN l * 10 + gi END Through;"
           " PROCEDURE Bump(x: INTEGER): INTEGER; BEGIN x := x + 1; RETURN x END Bump;"
           " PROCEDURE ByValue(): INTEGER; VAR v: INTEGER; BEGIN v := 5;"
           " RETURN Bump(v) * 10 + v END ByValue;"
           " PROCEDURE Outer(): INTEGER; VAR o: INTEGER;"
           "   PROCEDURE Inner(VAR a: INTEGER); BEGIN a := a + 100; o := o + 1 END Inner;"
           " BEGIN o := 1; Inner(o); RETURN o END Outer;");

    expect("fact 10", rec, "Fact", 3628800, 1, (int64_t)10);
    expect("fact 20", rec, "Fact", 2432902008176640000LL, 1, (int64_t)20);
    expect("fact 1", rec, "Fact", 1, 1, (int64_t)1);
    expect("fib 20", rec, "Fib", 6765, 1, (int64_t)20);
    expect("eight direct", args, "Direct", 204, 0);
    expect("eight block", args, "Block", 204, 0);
    expect("eight nested", args, "Nested", 36 + 4 + 9 + 16 + 25 + 36 + 49 + 64, 0);
    expect("live temps", args, "Live", 15, 4, (int64_t)1, (int64_t)2, (int64_t)3, (int64_t)4);
    expect("deep right", args, "Deep", 55 + 100, 1, (int64_t)100);
    expect("deep left", args, "DeepL", ((((((((((7 + 1) * 2) + 3) * 4) + 5) * 6) + 7) * 8) + 9) * 10), 1,
           (int64_t)7);
    expect("mixed deep", args, "Mixed", 100 - (2 * (3 - (4 * (5 - (6 * (7 - 8)))))), 1,
           (int64_t)100);
    expect("static link 3 levels", nest, "Outer", 1817, 1, (int64_t)1);
    expect("recursive nested", nest, "Sum", 55, 1, (int64_t)10);
    expect("sibling nested", nest, "P", 10, 1, (int64_t)4);
    expect("nested calls parent", nest, "R", 5, 1, (int64_t)5);
    /* a = 1; L4 twice: a=2 -> 2+n; a=4 -> 4+n */
    expect("four levels", nest, "Deep3", 2 + 3 + 4 + 3, 1, (int64_t)3);
    expect("var locals", var, "Locals", 83, 0);
    expect("var elements", var, "Elems", 94, 0);
    expect("var fields", var, "Fields", 21, 0);
    expect("var global", var, "Glob", 65, 0);
    expect("var through", var, "Through", 21, 0);
    expect("by value", var, "ByValue", 65, 0);
    expect("var outer", var, "Outer", 102, 0);
}

static void test_arrays(void)
{
    const char *arr =
        MX("TYPE A = ARRAY 4 OF INTEGER;"
           " VAR g: ARRAY 4 OF INTEGER; m: ARRAY 3, 4 OF INTEGER; sieve: ARRAY 100 OF BOOLEAN; h: A;"
           " PROCEDURE Two(): INTEGER; VAR i, j: INTEGER;"
           " BEGIN FOR i := 0 TO 2 DO FOR j := 0 TO 3 DO m[i, j] := i * 10 + j END END;"
           " RETURN m[2][3] * 100 + m[1, 2] END Two;"
           " PROCEDURE Primes(): INTEGER; VAR i, j, c: INTEGER;"
           " BEGIN FOR i := 0 TO 99 DO sieve[i] := TRUE END; sieve[0] := FALSE; sieve[1] := FALSE;"
           " FOR i := 2 TO 99 DO IF sieve[i] THEN j := i * 2;"
           " WHILE j < 100 DO sieve[j] := FALSE; INC(j, i) END END END;"
           " c := 0; FOR i := 0 TO 99 DO IF sieve[i] THEN INC(c) END END; RETURN c END Primes;"
           " PROCEDURE Sort(): INTEGER; VAR i, j, t: INTEGER;"
           " BEGIN g[0] := 4; g[1] := 1; g[2] := 3; g[3] := 2;"
           " FOR i := 0 TO 2 DO FOR j := 0 TO 2 - i DO"
           " IF g[j] > g[j + 1] THEN t := g[j]; g[j] := g[j + 1]; g[j + 1] := t END END END;"
           " RETURN g[0] * 1000 + g[1] * 100 + g[2] * 10 + g[3] END Sort;"
           " PROCEDURE At(i: INTEGER): INTEGER; BEGIN RETURN g[i] END At;"
           " PROCEDURE Put(i, v: INTEGER); BEGIN g[i] := v END Put;"
           " PROCEDURE Mod(a: A): INTEGER; BEGIN a[0] := 99; RETURN a[0] + a[3] END Mod;"
           " PROCEDURE ValueCopy(): INTEGER; BEGIN h[0] := 1; h[3] := 7;"
           " RETURN Mod(h) * 1000 + h[0] END ValueCopy;"
           " PROCEDURE Zap(a: ARRAY OF INTEGER): INTEGER; BEGIN a[0] := 5;"
           " RETURN LEN(a) * 100 + a[0] END Zap;"
           " PROCEDURE ZapCaller(): INTEGER; BEGIN h[0] := 1; RETURN Zap(h) * 10 + h[0] END ZapCaller;"
           " PROCEDURE Fill(VAR a: ARRAY OF INTEGER; v: INTEGER); VAR i: INTEGER;"
           " BEGIN FOR i := 0 TO LEN(a) - 1 DO a[i] := v + i END END Fill;"
           " PROCEDURE Sum(a: ARRAY OF INTEGER): INTEGER; VAR i, s: INTEGER;"
           " BEGIN s := 0; FOR i := 0 TO LEN(a) - 1 DO s := s + a[i] END; RETURN s END Sum;"
           " PROCEDURE Sum2(a: ARRAY OF INTEGER): INTEGER; RETURN Sum(a) * 2 END Sum2;"
           " PROCEDURE FillSum(): INTEGER; BEGIN Fill(h, 10); RETURN Sum(h) * 100 + Sum2(h) END FillSum;"
           " PROCEDURE OAt(a: ARRAY OF INTEGER; i: INTEGER): INTEGER; RETURN a[i] END OAt;"
           " PROCEDURE OAtG(i: INTEGER): INTEGER; BEGIN Fill(h, 1); RETURN OAt(h, i) END OAtG;"
           " PROCEDURE Assign(): INTEGER; VAR a, b: A; BEGIN b[0] := 1; b[1] := 2; b[2] := 3; b[3] := 4;"
           " a := b; b[0] := 50; RETURN a[0] * 1000 + a[3] * 100 + b[0] END Assign;"
           " PROCEDURE CopyIn(a: ARRAY OF INTEGER): INTEGER; VAR loc: A;"
           " BEGIN loc := a; RETURN loc[0] + loc[3] END CopyIn;"
           " PROCEDURE CopyInG(n: INTEGER): INTEGER; VAR s: ARRAY 5 OF INTEGER; r: INTEGER;"
           " BEGIN Fill(h, 3); Fill(s, 7); IF n = 4 THEN r := CopyIn(h) ELSE r := CopyIn(s) END;"
           " RETURN r END CopyInG;");
    const char *bytes =
        MX("TYPE B40 = ARRAY 40 OF BYTE;"
           " VAR b: ARRAY 5 OF BYTE; c: ARRAY 13 OF CHAR; d: ARRAY 40 OF BYTE; e, f: B40;"
           " PROCEDURE ZB(a: ARRAY OF BYTE): INTEGER; BEGIN a[1] := 200; RETURN a[0] + a[1] END ZB;"
           " PROCEDURE Caller(): INTEGER; BEGIN b[0] := 3; b[1] := 0; RETURN ZB(b) * 1000 + b[1] END Caller;"
           " PROCEDURE Chars(): INTEGER; VAR i: INTEGER;"
           " BEGIN FOR i := 0 TO 12 DO c[i] := CHR(65 + i) END; RETURN ORD(c[12]) * 1000 + ORD(c[0]) END Chars;"
           " PROCEDURE Copy40(): INTEGER; VAR i, s: INTEGER;"
           " BEGIN FOR i := 0 TO 39 DO e[i] := i END; f := e; e[5] := 100; s := 0;"
           " FOR i := 0 TO 39 DO s := s + f[i] END; RETURN s * 1000 + e[5] END Copy40;"
           " PROCEDURE Sum40(a: ARRAY OF BYTE): INTEGER; VAR i, s: INTEGER;"
           " BEGIN s := 0; FOR i := 0 TO LEN(a) - 1 DO s := s + a[i] END; RETURN s END Sum40;"
           " PROCEDURE All(): INTEGER; VAR i: INTEGER; BEGIN FOR i := 0 TO 39 DO d[i] := i + 1 END;"
           " RETURN Sum40(d) END All;");
    const char *big =
        MX("VAR gb: ARRAY 20000 OF INTEGER; tail: INTEGER;"
           " PROCEDURE Glob(): INTEGER; VAR i: INTEGER;"
           " BEGIN FOR i := 0 TO 19999 DO gb[i] := i END; tail := 7;"
           " RETURN gb[19999] + gb[10000] + tail END Glob;"
           " PROCEDURE Loc(): INTEGER; VAR big: ARRAY 600 OF INTEGER; i, s: INTEGER;"
           " BEGIN FOR i := 0 TO 599 DO big[i] := i END; s := 0;"
           " FOR i := 0 TO 599 DO s := s + big[i] END; RETURN s END Loc;"
           " PROCEDURE Max(): INTEGER; VAR big: ARRAY 4000 OF INTEGER; i: INTEGER;"
           " BEGIN FOR i := 0 TO 3999 DO big[i] := 2 * i END; RETURN big[3999] + big[0] END Max;"
           " PROCEDURE Deeper(n: INTEGER): INTEGER; VAR pad: ARRAY 300 OF INTEGER; r: INTEGER;"
           " BEGIN pad[299] := n; IF n = 0 THEN r := 0 ELSE r := Deeper(n - 1) + pad[299] END;"
           " RETURN r END Deeper;");

    expect("2d", arr, "Two", 2300 + 12, 0);
    expect("sieve", arr, "Primes", 25, 0);
    expect("bubble sort", arr, "Sort", 1234, 0);
    expect("value array copy", arr, "ValueCopy", 106001, 0);
    expect("open value copy", arr, "ZapCaller", 4051, 0);
    expect("open var + sum", arr, "FillSum", 46 * 100 + 92, 0);
    expect("array assign", arr, "Assign", 1000 + 400 + 50, 0);
    expect("open to fixed", arr, "CopyInG", 3 + 6, 1, (int64_t)4);
    expect_trap("open to fixed, wrong length", arr, "CopyInG", 1, 1, (int64_t)5);
    expect("open index", arr, "OAtG", 4, 1, (int64_t)3);
    expect_trap("open index high", arr, "OAtG", 1, 1, (int64_t)4);
    expect_trap("open index negative", arr, "OAtG", 1, 1, (int64_t)-1);
    expect_trap("open index huge", arr, "OAtG", 1, 1, (int64_t)INT64_MIN);
    expect_trap("index high", arr, "At", 1, 1, (int64_t)4);
    expect_trap("index negative", arr, "At", 1, 1, (int64_t)-1);
    expect_trap("store index high", arr, "Put", 1, 2, (int64_t)4, (int64_t)1);
    expect("index last", arr, "At", 0, 1, (int64_t)3);
    expect("byte array value copy", bytes, "Caller", 203 * 1000 + 0, 0);
    expect("char array", bytes, "Chars", 77 * 1000 + 65, 0);
    expect("copy 40 bytes", bytes, "Copy40", 780 * 1000 + 100, 0);
    expect("open byte array", bytes, "All", 820, 0);
    expect("big global", big, "Glob", 19999 + 10000 + 7, 0);
    expect("big local", big, "Loc", 599 * 600 / 2, 0);
    expect("largest frame", big, "Max", 7998, 0);
    expect("recursion with frames", big, "Deeper", 28, 1, (int64_t)7);
}

static void test_records(void)
{
    const char *rec =
        MX("TYPE P = RECORD x, y: INTEGER; c: CHAR; b: BYTE END;"
           " Q = RECORD a: P; k: ARRAY 3 OF INTEGER; z: BOOLEAN END;"
           " Base = RECORD bx: INTEGER END;"
           " Ext = RECORD (Base) ey: INTEGER END;"
           " Ext2 = RECORD (Ext) ez: BYTE END;"
           " Big = RECORD v: ARRAY 100 OF INTEGER END;"
           " VAR r1, r2: P; arr: ARRAY 3 OF P; q: Q; base: Base; ext: Ext; ext2: Ext2;"
           "   b1, b2: Big;"
           " PROCEDURE Fields(): INTEGER;"
           " BEGIN r1.x := 5; r1.y := 6; r1.c := \"a\"; r1.b := 200; arr[2].y := 7; arr[1].x := 8;"
           " RETURN r1.x + r1.y * 10 + ORD(r1.c) * 100 + r1.b * 10000 + arr[2].y * 1000000"
           " + arr[1].x * 10000000 END Fields;"
           " PROCEDURE Assign(): INTEGER;"
           " BEGIN r1.x := 1; r1.y := 2; r1.c := \"z\"; r1.b := 3; r2 := r1; r1.x := 99;"
           " RETURN r2.x + r2.y * 10 + ORD(r2.c) * 100 + r2.b * 100000 END Assign;"
           " PROCEDURE SetX(VAR r: P; v: INTEGER); BEGIN r.x := v END SetX;"
           " PROCEDURE VarParam(): INTEGER; BEGIN SetX(r1, 41); SetX(arr[2], 42); SetX(q.a, 43);"
           " RETURN r1.x * 10000 + arr[2].x * 100 + q.a.x END VarParam;"
           " PROCEDURE Mod(r: P): INTEGER; BEGIN r.x := 100; RETURN r.x + r.y END Mod;"
           " PROCEDURE ValueParam(): INTEGER; BEGIN r1.x := 1; r1.y := 2;"
           " RETURN Mod(r1) * 100 + r1.x END ValueParam;"
           " PROCEDURE Nested(): INTEGER; VAR i, r: INTEGER;"
           " BEGIN q.a.x := 1; q.a.y := 2; q.z := TRUE; FOR i := 0 TO 2 DO q.k[i] := 10 * (i + 1) END;"
           " IF q.z THEN r := q.a.y * 1000 + q.k[2] * 10 + q.k[0] + q.a.x ELSE r := 0 END; RETURN r END Nested;"
           " PROCEDURE Extend(): INTEGER;"
           " BEGIN ext.bx := 3; ext.ey := 4; base := ext; ext2.bx := 5; ext2.ey := 6; ext2.ez := 7;"
           " ext := ext2; RETURN base.bx * 1000 + ext.ey * 100 + ext.bx END Extend;"
           " PROCEDURE GetX(VAR r: Base): INTEGER; RETURN r.bx END GetX;"
           " PROCEDURE ExtParam(): INTEGER; BEGIN ext.bx := 21; ext2.bx := 22;"
           " RETURN GetX(ext) * 100 + GetX(ext2) END ExtParam;"
           " PROCEDURE BigCopy(): INTEGER; VAR i: INTEGER;"
           " BEGIN FOR i := 0 TO 99 DO b1.v[i] := i END; b2 := b1; b1.v[7] := 0;"
           " RETURN b2.v[99] + b2.v[7] END BigCopy;"
           " PROCEDURE SumBig(b: Big): INTEGER; VAR i, s: INTEGER;"
           " BEGIN s := 0; b.v[0] := 1000; FOR i := 0 TO 99 DO s := s + b.v[i] END; RETURN s END SumBig;"
           " PROCEDURE BigParam(): INTEGER; VAR i: INTEGER;"
           " BEGIN FOR i := 0 TO 99 DO b1.v[i] := 1 END; RETURN SumBig(b1) * 10 + b1.v[0] END BigParam;");

    expect("fields", rec, "Fields", 5 + 60 + 9700 + 2000000 + 7000000 + 80000000LL, 0);
    expect("record assign", rec, "Assign", 1 + 20 + 12200 + 300000, 0);
    expect("record var param", rec, "VarParam", 410000 + 4200 + 43, 0);
    expect("record value param", rec, "ValueParam", 10201, 0);
    expect("nested record", rec, "Nested", 2000 + 300 + 10 + 1, 0);
    expect("record extension", rec, "Extend", 3000 + 600 + 5, 0);
    expect("extension as VAR param", rec, "ExtParam", 2122, 0);
    expect("large record copy", rec, "BigCopy", 99 + 7, 0);
    expect("large record value param", rec, "BigParam", (1000 + 99) * 10 + 1, 0);
}

static void test_bytes_and_traps(void)
{
    const char *by =
        MX("VAR b: BYTE; arr: ARRAY 4 OF BYTE; ch: CHAR; flag: BOOLEAN;"
           " PROCEDURE Set(v: INTEGER): INTEGER; BEGIN b := v; RETURN b END Set;"
           " PROCEDURE P(x: BYTE): INTEGER; RETURN x + 1 END P;"
           " PROCEDURE B(v: INTEGER): BYTE; RETURN v END B;"
           " PROCEDURE CallB(v: INTEGER): INTEGER; RETURN B(v) + 0 END CallB;"
           " PROCEDURE Elem(v: INTEGER): INTEGER; BEGIN arr[2] := v; RETURN arr[2] END Elem;"
           " PROCEDURE Chr(i: INTEGER): INTEGER; BEGIN ch := CHR(i); RETURN ORD(ch) END Chr;"
           " PROCEDURE Cmp(a, b: CHAR): INTEGER; VAR r: INTEGER; BEGIN r := 0;"
           " IF a < b THEN INC(r, 1) END; IF a = b THEN INC(r, 10) END; IF a >= \"a\" THEN INC(r, 100) END;"
           " RETURN r END Cmp;"
           " PROCEDURE Bool(x: INTEGER): INTEGER; VAR r: INTEGER; BEGIN flag := x > 5; r := 0;"
           " IF flag THEN r := 1 END; RETURN r END Bool;");
    const char *trap =
        MX("PROCEDURE Div(x, y: INTEGER): INTEGER; RETURN x DIV y END Div;"
           " PROCEDURE Mod(x, y: INTEGER): INTEGER; RETURN x MOD y END Mod;"
           " PROCEDURE Asrt(x: INTEGER): INTEGER; BEGIN ASSERT(x > 0); RETURN x END Asrt;"
           " PROCEDURE Asrt2(x: INTEGER): INTEGER; BEGIN ASSERT(x > 0, 42); RETURN x END Asrt2;"
           " PROCEDURE Asrt3(a, b: BOOLEAN): INTEGER; BEGIN ASSERT(a OR ~b); RETURN 1 END Asrt3;"
           " PROCEDURE Fall(): INTEGER; BEGIN ASSERT(FALSE); RETURN 0 END Fall;"
           " PROCEDURE Ok(): INTEGER; BEGIN ASSERT(TRUE); RETURN 5 END Ok;");

    expect("byte store", by, "Set", 255, 1, (int64_t)255);
    expect("byte store 0", by, "Set", 0, 1, (int64_t)0);
    expect_trap("byte too big", by, "Set", 8, 1, (int64_t)256);
    expect_trap("byte negative", by, "Set", 8, 1, (int64_t)-1);
    expect_trap("byte huge", by, "Set", 8, 1, (int64_t)INT64_MAX);
    expect("byte param", by, "P", 256, 1, (int64_t)255);
    expect("byte function", by, "CallB", 7, 1, (int64_t)7);
    expect_trap("byte function range", by, "CallB", 8, 1, (int64_t)300);
    expect("byte element", by, "Elem", 200, 1, (int64_t)200);
    expect_trap("byte element range", by, "Elem", 8, 1, (int64_t)-5);
    expect("chr", by, "Chr", 65, 1, (int64_t)65);
    expect("chr 255", by, "Chr", 255, 1, (int64_t)255);
    expect_trap("chr 256", by, "Chr", 8, 1, (int64_t)256);
    expect_trap("chr -1", by, "Chr", 8, 1, (int64_t)-1);
    expect("char compare lt", by, "Cmp", 1, 2, (int64_t)'a' - 1, (int64_t)'a');
    expect("char compare eq", by, "Cmp", 110, 2, (int64_t)'a', (int64_t)'a');
    expect("char compare gt", by, "Cmp", 100, 2, (int64_t)'z', (int64_t)'a');
    expect("char compare above 127", by, "Cmp", 100, 2, (int64_t)200, (int64_t)100);
    expect("char compare below above 127", by, "Cmp", 101, 2, (int64_t)100, (int64_t)200);
    expect("boolean store", by, "Bool", 1, 1, (int64_t)6);
    expect("boolean store false", by, "Bool", 0, 1, (int64_t)5);
    expect("div ok", trap, "Div", -4, 2, (int64_t)-7, (int64_t)2);
    expect("mod ok", trap, "Mod", 1, 2, (int64_t)-7, (int64_t)2);
    expect_trap("div by zero", trap, "Div", 4, 2, (int64_t)1, (int64_t)0);
    expect_trap("div by negative", trap, "Div", 4, 2, (int64_t)1, (int64_t)-3);
    expect_trap("div by min", trap, "Div", 4, 2, (int64_t)1, (int64_t)INT64_MIN);
    expect_trap("mod by zero", trap, "Mod", 4, 2, (int64_t)1, (int64_t)0);
    expect_trap("mod by negative", trap, "Mod", 4, 2, (int64_t)5, (int64_t)-1);
    expect("assert ok", trap, "Asrt", 3, 1, (int64_t)3);
    expect_trap("assert fails", trap, "Asrt", 6, 1, (int64_t)0);
    expect_trap("assert with code", trap, "Asrt2", 6, 1, (int64_t)-1);
    expect("assert compound", trap, "Asrt3", 1, 2, (int64_t)0, (int64_t)0);
    expect_trap("assert compound fails", trap, "Asrt3", 6, 2, (int64_t)0, (int64_t)1);
    expect_trap("assert false", trap, "Fall", 6, 0);
    expect("assert true", trap, "Ok", 5, 0);
}

static void test_inc_and_globals(void)
{
    const char *inc =
        MX("VAR g, cnt: INTEGER; a: ARRAY 4 OF INTEGER;"
           " PROCEDURE Next(): INTEGER; BEGIN INC(cnt); RETURN cnt - 1 END Next;"
           " PROCEDURE Incs(): INTEGER; VAR x: INTEGER; BEGIN x := 10; INC(x); INC(x, 5); DEC(x);"
           " DEC(x, 2); INC(x, -4); DEC(x, -1); RETURN x END Incs;"
           " PROCEDURE Big(): INTEGER; VAR x: INTEGER; BEGIN x := 0; INC(x, 3000); DEC(x, 100000);"
           " INC(x, 2047); INC(x, 2048); DEC(x, 2048); DEC(x, 2049); RETURN x END Big;"
           " PROCEDURE Var(n: INTEGER): INTEGER; VAR x: INTEGER; BEGIN x := 100; INC(x, n);"
           " DEC(x, n * 2); RETURN x END Var;"
           " PROCEDURE Once(): INTEGER; BEGIN cnt := 0; a[0] := 10; a[1] := 20; a[2] := 30; a[3] := 40;"
           " INC(a[Next()], 5); INC(a[Next()], 5); DEC(a[Next() + 1], 3);"
           " RETURN a[0] + a[1] * 100 + a[2] * 10000 + a[3] * 1000000 + cnt * 100000000 END Once;"
           " PROCEDURE Outer(): INTEGER; VAR o: INTEGER;"
           "   PROCEDURE In(); BEGIN INC(o, 3); INC(g, 4) END In;"
           " BEGIN o := 1; g := 1; In(); In(); RETURN o * 100 + g END Outer;");
    const char *body =
        "MODULE M; VAR x, y: INTEGER; z: ARRAY 3 OF INTEGER;"
        " PROCEDURE Twice(v: INTEGER): INTEGER; RETURN v * 2 END Twice;"
        " BEGIN x := 42; y := Twice(x) + 1; z[1] := y; IF x > 40 THEN z[2] := 7 END END M.";
    struct prog p;

    expect("inc forms", inc, "Incs", 10 + 1 + 5 - 1 - 2 - 4 + 1, 0);
    expect("inc big", inc, "Big", 3000 - 100000 + 2047 + 2048 - 2048 - 2049, 0);
    expect("inc variable", inc, "Var", 100 - 7, 1, (int64_t)7);
    expect("inc evaluates its designator once", inc, "Once",
           15 + 25 * 100 + 30 * 10000 + 37 * 1000000 + 3LL * 100000000, 0);
    expect("inc through static link", inc, "Outer", 709, 0);
    if (build(&p, body, 0)) {
        struct res r = init(&p);

        check(r.kind == R_RETURNED, "module body returned %d", r.kind);
        check(global(&p, "x") == 42, "x = %lld", (long long)global(&p, "x"));
        check(global(&p, "y") == 85, "y = %lld", (long long)global(&p, "y"));
        check(global_word(&p, "z", 1) == 85 && global_word(&p, "z", 2) == 7 &&
              global_word(&p, "z", 0) == 0, "z");
        unbuild(&p);
    } else {
        check(0, "body program did not compile");
    }
}

/* Register pressure: expressions that need more than the five temporaries, in every
 * place where a value is held while another is computed. */
static void test_pressure(void)
{
    const char *src =
        MX("VAR a: ARRAY 100 OF INTEGER; r: ARRAY 4 OF INTEGER; i: ARRAY 3 OF INTEGER;"
           " PROCEDURE Id(x: INTEGER): INTEGER; RETURN x END Id;"
           " PROCEDURE Chain(x: INTEGER): INTEGER; VAR k: INTEGER;"
           " BEGIN FOR k := 0 TO 99 DO a[k] := (k * 7) MOD 100 END;"
           " RETURN a[a[a[a[a[a[a[a[x]]]]]]]] END Chain;"
           " PROCEDURE StoreIdx(x: INTEGER): INTEGER;"
           " BEGIN a[1 + (2 + (3 + (4 + (5 + (6 + (7 + (8 + x)))))))] := 1 + (2 + (3 + (4 + (5 + (6 + (7 + x))))));"
           " RETURN a[36 + x] END StoreIdx;"
           " PROCEDURE StoreCall(x: INTEGER): INTEGER;"
           " BEGIN a[Id(1) + (Id(2) + (Id(3) + (Id(4) + (Id(5) + (Id(6) + (Id(7) + x))))))] :="
           " Id(1) + (Id(2) + (Id(3) + (Id(4) + (Id(5) + (Id(6) + (Id(7) + x))))));"
           " RETURN a[28 + x] END StoreCall;"
           " PROCEDURE Cmp(x: INTEGER): INTEGER; VAR r: INTEGER;"
           " BEGIN r := 0; IF 1 + (2 + (3 + (4 + (5 + (6 + (7 + x)))))) > 7 + (6 + (5 + (4 + (3 + (2 + (1 + x)))))) THEN r := 1 END;"
           " IF 1 + (2 + (3 + (4 + (5 + (6 + (7 + x)))))) = 7 + (6 + (5 + (4 + (3 + (2 + (1 + x)))))) THEN r := 2 END;"
           " RETURN r END Cmp;"
           " PROCEDURE Val(x: INTEGER): BOOLEAN;"
           " RETURN 1 + (2 + (3 + (4 + (5 + (6 + (7 + x)))))) < 7 + (6 + (5 + (4 + (3 + (2 + (1 + x)))))) + 1 END Val;"
           " PROCEDURE UseVal(x: INTEGER): INTEGER; VAR r: INTEGER; BEGIN r := 0; IF Val(x) THEN r := 1 END;"
           " RETURN r END UseVal;"
           " PROCEDURE Inc2(x: INTEGER): INTEGER;"
           " BEGIN r[0] := 0; INC(r[(1 + (1 + (1 + (1 + (1 + (1 + (x - 6)))))))], 1 + (2 + (3 + (4 + (5 + (6 + (7 + x)))))));"
           " RETURN r[1] END Inc2;"
           " PROCEDURE Shift(x: INTEGER): INTEGER;"
           " RETURN LSL(1 + (1 + (1 + (1 + (1 + (1 + (1 + x)))))), 1 + (1 + (1 + (1 + (1 + (1 + (1 + 0))))))) END Shift;"
           " PROCEDURE Div(x: INTEGER): INTEGER;"
           " RETURN (1 + (2 + (3 + (4 + (5 + (6 + (7 + x))))))) DIV (1 + (1 + (1 + (1 + (1 + (1 + (1 + x))))))) END Div;"
           " PROCEDURE Sum3(a, b, c: INTEGER): INTEGER; RETURN a * 10000 + b * 100 + c END Sum3;"
           " PROCEDURE Args(x: INTEGER): INTEGER;"
           " RETURN Sum3(1 + (2 + (3 + (4 + (5 + (6 + (7 + x)))))), Id(x), 1 + (2 + (3 + (4 + (5 + (6 + x)))))) END Args;");

    expect("index chain", src, "Chain", 0, 1, (int64_t)0);
    expect("index chain 3", src, "Chain", 3, 1, (int64_t)3);
    expect("index chain 2", src, "Chain", 2, 1, (int64_t)2);
    expect("deep index store", src, "StoreIdx", 28 + 5, 1, (int64_t)5);
    expect("deep index store with calls", src, "StoreCall", 28 + 4, 1, (int64_t)4);
    expect("deep compare", src, "Cmp", 2, 1, (int64_t)3);
    expect("deep compare value", src, "UseVal", 1, 1, (int64_t)3);
    expect("deep inc", src, "Inc2", 28 + 1, 1, (int64_t)1);
    expect("deep shift", src, "Shift", (7 + 4) << 7, 1, (int64_t)4);
    expect("deep div", src, "Div", (28 + 2) / (7 + 2), 1, (int64_t)2);
    expect("deep args", src, "Args", (28 + 3) * 10000 + 3 * 100 + (21 + 3), 1, (int64_t)3);
}

/* ---- random boolean expressions: branches, values, short-circuit evaluation ---- */

enum { B_TRUE, B_FALSE, B_PARAM, B_REL, B_NOT, B_AND, B_OR, B_CALL, B_BEQ, B_BNE, B_NKINDS };

struct bx {
    int kind;
    int op;           /* B_REL: 0..5 for = # < <= > >= */
    int var;          /* B_PARAM: p or q */
    struct bx *a, *b;
    struct ex *x, *y; /* B_REL operands */
};

static struct bx bxs[4096];
static int nbx;

static struct bx *gen_bx(int depth)
{
    struct bx *e = &bxs[nbx++];

    memset(e, 0, sizeof *e);
    if (depth <= 0 || rndn(10) < 2) {
        int k = rndn(6);

        if (k == 0) {
            e->kind = B_TRUE;
        } else if (k == 1) {
            e->kind = B_FALSE;
        } else if (k == 2) {
            e->kind = B_PARAM;
            e->var = rndn(2);
        } else {
            e->kind = B_REL;
            e->op = rndn(6);
            e->x = gen_ex(1 + rndn(3));
            e->y = gen_ex(1 + rndn(3));
        }
        return e;
    }
    e->kind = B_NOT + rndn(B_NKINDS - B_NOT);
    e->a = gen_bx(depth - 1);
    if (e->kind != B_NOT && e->kind != B_CALL) {
        e->b = gen_bx(depth - 1);
    }
    return e;
}

static const char *rel_text[] = {"=", "#", "<", "<=", ">", ">="};

static void print_bx(const struct bx *e)
{
    switch (e->kind) {
    case B_TRUE: app("TRUE"); break;
    case B_FALSE: app("FALSE"); break;
    case B_PARAM: app("%c", "pq"[e->var]); break;
    case B_REL:
        app("(");
        print_ex(e->x);
        app(" %s ", rel_text[e->op]);
        print_ex(e->y);
        app(")");
        break;
    case B_NOT:
        app("~");
        print_bx(e->a);
        break;
    case B_AND:
    case B_OR:
    case B_BEQ:
    case B_BNE:
        app("(");
        print_bx(e->a);
        app(" %s ", e->kind == B_AND ? "&" : e->kind == B_OR ? "OR" : e->kind == B_BEQ ? "=" : "#");
        print_bx(e->b);
        app(")");
        break;
    case B_CALL:
        app("T(");
        print_bx(e->a);
        app(")");
        break;
    }
}

static int64_t bx_count;

static int eval_bx(const struct bx *e, const int64_t v[3], const int p[2])
{
    int64_t x, y;
    int r;

    switch (e->kind) {
    case B_TRUE: return 1;
    case B_FALSE: return 0;
    case B_PARAM: return p[e->var];
    case B_REL:
        x = eval_ex(e->x, v);
        y = eval_ex(e->y, v);
        return e->op == 0 ? x == y : e->op == 1 ? x != y : e->op == 2 ? x < y
             : e->op == 3 ? x <= y : e->op == 4 ? x > y : x >= y;
    case B_NOT: return !eval_bx(e->a, v, p);
    case B_AND: return eval_bx(e->a, v, p) && eval_bx(e->b, v, p);
    case B_OR: return eval_bx(e->a, v, p) || eval_bx(e->b, v, p);
    case B_CALL:
        r = eval_bx(e->a, v, p);
        bx_count++;
        return r;
    case B_BEQ:
    case B_BNE:
        r = eval_bx(e->a, v, p);
        return e->kind == B_BEQ ? r == eval_bx(e->b, v, p) : r != eval_bx(e->b, v, p);
    }
    return 0;
}

static void test_boolean_fuzz(int count)
{
    static const char *header =
        "MODULE M;\n"
        "VAR cnt: INTEGER;\n"
        "PROCEDURE Add3(a, b, c: INTEGER): INTEGER; RETURN a + b * 3 + c END Add3;\n"
        "PROCEDURE Neg(a: INTEGER): INTEGER; RETURN -a END Neg;\n"
        "PROCEDURE T(v: BOOLEAN): BOOLEAN; BEGIN INC(cnt); RETURN v END T;\n"
        "PROCEDURE F(x, y, z: INTEGER; p, q: BOOLEAN): INTEGER;\n"
        "VAR b: BOOLEAN; r: INTEGER;\n"
        "BEGIN cnt := 0; r := 0;\n";

    for (int i = 0; i < count; i++) {
        struct bx *e;
        struct prog p;
        int bad = 0;

        nex = 0;
        nbx = 0;
        e = gen_bx(2 + rndn(5));
        slen = 0;
        app("%s", header);
        app("IF ");
        print_bx(e);
        app(" THEN r := 1 END;\nb := ");
        print_bx(e);
        app("; IF b THEN r := r + 10 END;\nIF ~");
        print_bx(e);
        app(" THEN r := r + 100 END;\nWHILE ");
        print_bx(e);
        app(" & (r < 1000) DO r := r + 1000 END;\n");
        app("REPEAT r := r + 10000 UNTIL ");
        print_bx(e);
        app(" OR (r > 10000);\nRETURN r + cnt * 100000 END F;\nEND M.");
        if (!build(&p, sbuf, 0)) {
            check(0, "bool fuzz %d did not compile:\n%s", i, sbuf);
            continue;
        }
        for (int t = 0; t < 6 && !bad; t++) {
            int64_t v[3], args[5], want, r = 0;
            int pq[2];
            struct res res;

            for (int k = 0; k < 3; k++) {
                v[k] = rand_value();
                args[k] = v[k];
            }
            pq[0] = rndn(2);
            pq[1] = rndn(2);
            args[3] = pq[0];
            args[4] = pq[1];
            bx_count = 0;
            if (eval_bx(e, v, pq)) {
                r += 1;
            }
            if (eval_bx(e, v, pq)) {
                r += 10;
            }
            if (!eval_bx(e, v, pq)) {
                r += 100;
            }
            while (eval_bx(e, v, pq) && r < 1000) {
                r += 1000;
            }
            do {
                r += 10000;
            } while (!(eval_bx(e, v, pq) || r > 10000));
            want = r + bx_count * 100000;
            res = call(&p, "F", 5, args);
            if (res.kind != R_RETURNED || res.v != want) {
                check(0, "bool fuzz %d: x=%lld y=%lld z=%lld p=%d q=%d kind %d got %lld want %lld\n%s",
                      i, (long long)v[0], (long long)v[1], (long long)v[2], pq[0], pq[1], res.kind,
                      (long long)res.v, (long long)want, sbuf);
                bad = 1;
            }
        }
        if (!bad) {
            check(1, "");
        }
        unbuild(&p);
    }
}

/* ---- pointers, NEW and type tests (step 6) ---- */

/* The same binary search tree, built in C, for the random check below. */
struct cnode {
    int64_t key;
    struct cnode *l, *r;
};

static void c_insert(struct cnode **t, int64_t k)
{
    while (*t != NULL && (*t)->key != k) {
        t = k < (*t)->key ? &(*t)->l : &(*t)->r;
    }
    if (*t == NULL) {
        *t = calloc(1, sizeof **t);
        (*t)->key = k;
    }
}

static int64_t c_height(const struct cnode *t) { return t == NULL ? 0 : 1 + (c_height(t->l) > c_height(t->r) ? c_height(t->l) : c_height(t->r)); }
static int64_t c_count(const struct cnode *t) { return t == NULL ? 0 : 1 + c_count(t->l) + c_count(t->r); }
static int64_t c_sum(const struct cnode *t) { return t == NULL ? 0 : t->key + c_sum(t->l) + c_sum(t->r); }

static void c_free(struct cnode *t)
{
    if (t != NULL) {
        c_free(t->l);
        c_free(t->r);
        free(t);
    }
}

static void test_pointers(void)
{
    const char *src =
        MX("TYPE Node = POINTER TO NodeDesc; NodeDesc = RECORD val: INTEGER; next: Node END;"
           " Shape = POINTER TO ShapeRec; ShapeRec = RECORD id: INTEGER END;"
           " Circle = POINTER TO CircleRec; CircleRec = RECORD (ShapeRec) r: INTEGER END;"
           " Square = POINTER TO SquareRec; SquareRec = RECORD (ShapeRec) side: INTEGER END;"
           " Big = POINTER TO BigRec; BigRec = RECORD (CircleRec) extra: INTEGER END;"
           " Arr = ARRAY 10 OF INTEGER; PA = POINTER TO Arr;"
           " Holder = RECORD s: ShapeRec; c: CircleRec; p: Node END;"
           " VAR head: Node; sr: ShapeRec; cr: CircleRec; hold: Holder; ptrs: ARRAY 4 OF Node; many: ARRAY 40 OF Node;"
           " PROCEDURE Id(x: INTEGER): INTEGER; RETURN x END Id;"
           /* a linked list */
           " PROCEDURE Push(v: INTEGER); VAR n: Node; BEGIN NEW(n); n.val := v; n.next := head; head := n END Push;"
           " PROCEDURE Sum(): INTEGER; VAR n: Node; s: INTEGER;"
           " BEGIN s := 0; n := head; WHILE n # NIL DO s := s + n.val; n := n.next END; RETURN s END Sum;"
           " PROCEDURE Build(k: INTEGER): INTEGER; VAR i: INTEGER;"
           " BEGIN head := NIL; FOR i := 1 TO k DO Push(i) END; RETURN Sum() END Build;"
           " PROCEDURE Reverse(): INTEGER; VAR prev, cur, nxt: Node; r: INTEGER;"
           " BEGIN head := NIL; Push(1); Push(2); Push(3); prev := NIL; cur := head;"
           " WHILE cur # NIL DO nxt := cur.next; cur.next := prev; prev := cur; cur := nxt END;"
           " head := prev; r := head.val * 100 + head.next.val * 10 + head.next.next.val; RETURN r END Reverse;"
           " PROCEDURE NilLocal(): INTEGER; VAR n: Node; BEGIN RETURN n.val END NilLocal;"
           " PROCEDURE NilGlobal(): INTEGER; BEGIN head := NIL; RETURN head.val END NilGlobal;"
           " PROCEDURE NilStore(): INTEGER; BEGIN head := NIL; head.val := 1; RETURN 0 END NilStore;"
           " PROCEDURE Mk(v: INTEGER): Node; VAR n: Node; BEGIN NEW(n); n.val := v; RETURN n END Mk;"
           " PROCEDURE Pair(a, b: Node): INTEGER; RETURN a.val * 10 + b.val END Pair;"
           " PROCEDURE CallResult(): INTEGER; VAR n: Node; BEGIN n := Mk(7); RETURN n.val + Pair(Mk(1), Mk(2)) END CallResult;"
           " PROCEDURE Compare(): INTEGER; VAR a, b: Node; r: INTEGER;"
           " BEGIN r := 0; a := Mk(1); b := Mk(1); IF a = a THEN r := r + 1 END; IF a # b THEN r := r + 10 END;"
           " IF a # NIL THEN r := r + 100 END; IF NIL = head THEN r := r + 1000 END; RETURN r END Compare;"
           /* NEW into every kind of destination */
           " PROCEDURE Dest(): INTEGER; VAR n: Node; r: INTEGER;"
           " BEGIN NEW(ptrs[Id(2)]); ptrs[2].val := 5; NEW(hold.p); hold.p.val := 6; NEW(n); NEW(n.next);"
           " n.next.val := 7; r := ptrs[2].val * 100 + hold.p.val * 10 + n.next.val; RETURN r END Dest;"
           " PROCEDURE Fresh(VAR p: Node); BEGIN NEW(p); p.val := 9 END Fresh;"
           " PROCEDURE ViaVar(): INTEGER; VAR n: Node; BEGIN Fresh(n); Fresh(ptrs[1]); Fresh(hold.p);"
           " RETURN n.val + ptrs[1].val + hold.p.val END ViaVar;"
           " PROCEDURE Nested(): INTEGER; VAR n: Node;"
           "  PROCEDURE Inner(); BEGIN NEW(n); n.val := 4 END Inner;"
           " BEGIN Inner(); RETURN n.val END Nested;"
           /* pointer to array */
           " PROCEDURE ArrP(i: INTEGER): INTEGER; VAR a: PA; k: INTEGER;"
           " BEGIN NEW(a); FOR k := 0 TO 9 DO a[k] := k * k END; a^[3] := a[3] + 1; RETURN a[i] END ArrP;"
           /* garbage in the frame must not turn into pointers */
           " PROCEDURE Dirty(): INTEGER; VAR a: ARRAY 100 OF INTEGER; i: INTEGER;"
           " BEGIN FOR i := 0 TO 99 DO a[i] := 12345678 END; RETURN a[5] END Dirty;"
           " PROCEDURE Clean(): INTEGER; VAR p: ARRAY 40 OF Node; i, c: INTEGER; r: NodeDesc;"
           " BEGIN c := 0; FOR i := 0 TO 39 DO IF p[i] # NIL THEN INC(c) END END;"
           " IF r.next # NIL THEN c := c + 1000 END; RETURN c END Clean;"
           " PROCEDURE DirtyClean(): INTEGER; VAR x: INTEGER; BEGIN x := Dirty(); RETURN Clean() END DirtyClean;"
           " PROCEDURE Exhaust(): INTEGER; VAR i: INTEGER; n: Node; BEGIN FOR i := 1 TO 1000000 DO NEW(n) END; RETURN 0 END Exhaust;"
           /* type extension */
           " PROCEDURE MkCircle(r: INTEGER): Shape; VAR c: Circle; BEGIN NEW(c); c.id := 1; c.r := r; RETURN c END MkCircle;"
           " PROCEDURE MkSquare(s: INTEGER): Shape; VAR q: Square; BEGIN NEW(q); q.id := 2; q.side := s; RETURN q END MkSquare;"
           " PROCEDURE MkBig(r: INTEGER): Shape; VAR b: Big; BEGIN NEW(b); b.id := 3; b.r := r; b.extra := 50; RETURN b END MkBig;"
           " PROCEDURE MkBase(): Shape; VAR s: Shape; BEGIN NEW(s); RETURN s END MkBase;"
           " PROCEDURE Kind(s: Shape): INTEGER; VAR k: INTEGER;"
           " BEGIN CASE s OF Big: k := 4 + s.extra | Circle: k := 1 + s.r | Square: k := 2 + s.side END; RETURN k END Kind;"
           " PROCEDURE KindFirstCircle(s: Shape): INTEGER; VAR k: INTEGER;"
           " BEGIN CASE s OF Circle: k := 1 | Big: k := 4 END; RETURN k END KindFirstCircle;"
           " PROCEDURE Is(s: Shape): INTEGER; VAR r: INTEGER; b: BOOLEAN;"
           " BEGIN r := 0; IF s IS Circle THEN r := 1 END; IF s IS Big THEN r := r + 10 END;"
           " IF s IS Square THEN r := r + 100 END; b := s IS Circle; IF b THEN r := r + 1000 END;"
           " IF ~(s IS Big) THEN r := r + 10000 END; RETURN r END Is;"
           " PROCEDURE Area(s: Shape): INTEGER; RETURN s(Circle).r * s(Circle).r END Area;"
           " PROCEDURE Radius(s: Shape): INTEGER; VAR c: Circle; BEGIN c := s(Circle); RETURN c.r END Radius;"
           " PROCEDURE T1(): INTEGER; RETURN Kind(MkBig(1)) * 10000 + Kind(MkCircle(2)) * 100 + Kind(MkSquare(3)) END T1;"
           " PROCEDURE T2(): INTEGER; RETURN Is(MkCircle(1)) END T2;"
           " PROCEDURE T3(): INTEGER; RETURN Is(MkBig(1)) END T3;"
           " PROCEDURE T4(): INTEGER; RETURN Is(MkSquare(1)) END T4;"
           " PROCEDURE T5(): INTEGER; RETURN Is(MkBase()) END T5;"
           " PROCEDURE T6(): INTEGER; RETURN Is(NIL) END T6;"
           " PROCEDURE T7(): INTEGER; RETURN Area(MkBig(6)) + Radius(MkCircle(3)) END T7;"
           " PROCEDURE T8(): INTEGER; RETURN Area(MkSquare(6)) END T8;"
           " PROCEDURE T9(): INTEGER; RETURN Area(NIL) END T9;"
           " PROCEDURE T10(): INTEGER; RETURN Kind(NIL) END T10;"
           " PROCEDURE T11(): INTEGER; RETURN Kind(MkBase()) END T11;"
           " PROCEDURE T12(): INTEGER; RETURN KindFirstCircle(MkBig(1)) END T12;"
           " PROCEDURE T13(): INTEGER; VAR s: Shape; c: Circle; r: INTEGER;"
           " BEGIN s := MkBig(2); c := s(Big); r := 0; IF c = s THEN r := 1 END; IF s = c THEN r := r + 10 END; RETURN r END T13;"
           /* VAR record parameters carry the dynamic type */
           " PROCEDURE Describe(VAR r: ShapeRec): INTEGER; VAR k: INTEGER;"
           " BEGIN IF r IS BigRec THEN k := 3 ELSIF r IS CircleRec THEN k := 2 ELSIF r IS SquareRec THEN k := 4 ELSE k := 1 END;"
           " RETURN k END Describe;"
           " PROCEDURE Forward(VAR r: ShapeRec): INTEGER; RETURN Describe(r) END Forward;"
           " PROCEDURE ForwardGuard(VAR r: ShapeRec): INTEGER; RETURN Describe(r(CircleRec)) END ForwardGuard;"
           " PROCEDURE RadiusOf(VAR r: ShapeRec): INTEGER; RETURN r(CircleRec).r END RadiusOf;"
           " PROCEDURE Kind2(VAR r: ShapeRec): INTEGER; VAR k: INTEGER;"
           " BEGIN CASE r OF BigRec: k := 3 + r.extra | CircleRec: k := 2 + r.r | SquareRec: k := 4 + r.side END; RETURN k END Kind2;"
           " PROCEDURE Outer(VAR r: ShapeRec): INTEGER;"
           "  PROCEDURE In(): INTEGER; VAR k: INTEGER; BEGIN k := 0; IF r IS CircleRec THEN k := 1 END;"
           "   IF r IS BigRec THEN k := k + 10 END; RETURN k END In;"
           " BEGIN RETURN In() END Outer;"
           " PROCEDURE D1(): INTEGER; RETURN Describe(sr) * 1000 + Describe(cr) * 100 + Describe(hold.s) * 10 + Describe(hold.c) END D1;"
           " PROCEDURE D2(): INTEGER; VAR c: Circle; b: Big; q: Square; s: Shape;"
           " BEGIN NEW(c); NEW(b); NEW(q); s := b; RETURN Describe(c^) * 1000 + Describe(b^) * 100 + Describe(q^) * 10 + Describe(s^) END D2;"
           " PROCEDURE D3(): INTEGER; VAR b: Big; BEGIN NEW(b); RETURN Forward(b^) * 10 + ForwardGuard(b^) END D3;"
           " PROCEDURE D4(): INTEGER; VAR b: Big; BEGIN NEW(b); b.r := 7; RETURN RadiusOf(b^) END D4;"
           " PROCEDURE D5(): INTEGER; RETURN RadiusOf(sr) END D5;"
           " PROCEDURE D6(): INTEGER; VAR b: Big; c: Circle; BEGIN NEW(b); NEW(c); b.r := 1; b.extra := 20; c.r := 30;"
           " RETURN Kind2(b^) * 100 + Kind2(c^) END D6;"
           " PROCEDURE D7(): INTEGER; VAR q: Square; BEGIN NEW(q); q.side := 9; RETURN Kind2(q^) END D7;"
           " PROCEDURE D8(): INTEGER; RETURN Kind2(sr) END D8;"
           " PROCEDURE D9(): INTEGER; VAR b: Big; c: Circle; BEGIN NEW(b); NEW(c); RETURN Outer(b^) * 100 + Outer(c^) * 10 + Outer(sr) END D9;"
           " PROCEDURE D10(): INTEGER; VAR s: Shape; BEGIN s := NIL; RETURN Describe(s^) END D10;"
           " PROCEDURE Bump(VAR r: NodeDesc); BEGIN r.val := r.val + 1 END Bump;"
           " PROCEDURE D11(): INTEGER; VAR n: Node; BEGIN n := Mk(41); Bump(n^); RETURN n.val END D11;"
           " PROCEDURE Deep(s: Shape; n: Node): INTEGER;"
           " RETURN 1 + (2 + (3 + (4 + (5 + (s(Circle).r + (n.next.val + (s(Big).extra + n.val))))))) END Deep;"
           " PROCEDURE DeepCall(s: Shape; n: Node): INTEGER;"
           " RETURN Pair(n.next, n) + (1 + (2 + (3 + (4 + (s(Circle).r * Id(n.val)))))) END DeepCall;"
           " PROCEDURE DeepIs(s: Shape): INTEGER; VAR b: BOOLEAN; r: INTEGER;"
           " BEGIN b := (s IS Big) & (s(Big).extra = 50) OR (s IS Square); r := 0; IF b THEN r := 1 END; RETURN r END DeepIs;"
           " PROCEDURE Pressure(): INTEGER; VAR n: Node;"
           " BEGIN n := Mk(1); n.next := Mk(2); RETURN Deep(MkBig(3), n) * 1000 + DeepCall(MkBig(3), n) END Pressure;"
           " PROCEDURE PIs(): INTEGER; RETURN DeepIs(MkBig(1)) * 100 + DeepIs(MkSquare(1)) * 10 + DeepIs(MkCircle(1)) END PIs;"
           " PROCEDURE Mid(a: INTEGER; VAR r: ShapeRec; b: INTEGER): INTEGER; RETURN a * 100 + Describe(r) * 10 + b END Mid;"
           " PROCEDURE Two(VAR a, b: ShapeRec): INTEGER; RETURN Describe(a) * 10 + Describe(b) END Two;"
           " PROCEDURE M1(): INTEGER; VAR b: Big; BEGIN NEW(b); RETURN Mid(1, b^, 2) END M1;"
           " PROCEDURE M2(): INTEGER; VAR b: Big; BEGIN NEW(b); RETURN Mid(Id(1), b^, Id(2)) END M2;"
           " PROCEDURE M3(): INTEGER; VAR c: Circle; q: Square; BEGIN NEW(c); NEW(q); RETURN Two(c^, q^) END M3;"
           " PROCEDURE M4(): INTEGER; VAR c: Circle; BEGIN NEW(c); RETURN Two(cr, c^) * 100 + Two(sr, hold.c) END M4;"
           " PROCEDURE DeepNew(x: INTEGER): INTEGER;"
           " BEGIN NEW(many[1 + (2 + (3 + (4 + (5 + (6 + x)))))]); many[21 + x].val := 8; RETURN many[x + 21].val END DeepNew;"
           " PROCEDURE Plain(): INTEGER; VAR p, q: PA; k: INTEGER; b: BOOLEAN;"
           " BEGIN NEW(p); p[0] := 5; q := p; k := 0; b := p IS PA; IF b THEN k := 1 END; IF q IS PA THEN k := k + 10 END;"
           " q := NIL; IF ~(q IS PA) THEN k := k + 100 END; CASE p OF PA: k := k + p[0] END; RETURN k + p(PA)^[0] END Plain;"
           " PROCEDURE PlainNil(): INTEGER; VAR p: PA; BEGIN p := NIL; CASE p OF PA: p[0] := 1 END; RETURN 0 END PlainNil;"
           " PROCEDURE Tight(s: Shape): INTEGER; RETURN 1 + (2 + (3 + (4 + s(Circle).r))) END Tight;"
           " PROCEDURE NilIs(s: Shape): INTEGER; VAR a: Arr; r: INTEGER; BEGIN a[Id(2)] := 1; r := 0;"
           " IF s IS Circle THEN r := 1 END; IF ~(s IS Circle) THEN r := r + 10 END; RETURN r END NilIs;"
           " PROCEDURE NilGuard(s: Shape): INTEGER; VAR a: Arr; c: Circle; r: INTEGER; BEGIN a[Id(2)] := 1; r := 0;"
           " c := s(Circle); IF c = NIL THEN r := 5 END; RETURN r END NilGuard;"
           " PROCEDURE NilCase(s: Shape): INTEGER; VAR a: Arr; r: INTEGER; BEGIN a[Id(2)] := 1; r := 0;"
           " CASE s OF Circle: r := 1 END; RETURN r END NilCase;"
           " PROCEDURE N1(): INTEGER; RETURN NilIs(NIL) END N1;"
           " PROCEDURE N2(): INTEGER; RETURN NilGuard(NIL) END N2;"
           " PROCEDURE N3(): INTEGER; RETURN NilCase(NIL) END N3;"
           " PROCEDURE N4(): INTEGER; RETURN Tight(MkCircle(5)) END N4;"
           " PROCEDURE D12(): INTEGER; VAR a, b: Node; BEGIN a := Mk(5); b := Mk(6); a^ := b^; b.val := 0; RETURN a.val END D12;");

    expect("list", src, "Build", 5050, 1, (int64_t)100);
    expect("empty list", src, "Build", 0, 1, (int64_t)0);
    expect("reverse a list", src, "Reverse", 123, 0);
    expect_trap("nil local", src, "NilLocal", 2, 0);
    expect_trap("nil global", src, "NilGlobal", 2, 0);
    expect_trap("nil store", src, "NilStore", 2, 0);
    expect("pointer from a function", src, "CallResult", 7 + 12, 0);
    expect("pointer comparisons", src, "Compare", 1 + 10 + 100 + 1000, 0);
    expect("NEW into elements, fields and fields of objects", src, "Dest", 567, 0);
    expect("NEW through VAR parameters", src, "ViaVar", 27, 0);
    expect("NEW of an outer variable", src, "Nested", 4, 0);
    expect("pointer to array", src, "ArrP", 16, 1, (int64_t)4);
    expect("pointer to array, a square", src, "ArrP", 81, 1, (int64_t)9);
    expect_trap("pointer to array, index", src, "ArrP", 1, 1, (int64_t)10);
    expect("locals are cleared", src, "DirtyClean", 0, 0);
    expect_trap("heap exhausted", src, "Exhaust", 7, 0);

    expect("type case, three arms", src, "T1", 540305, 0);
    expect("is: circle", src, "T2", 1 + 1000 + 10000, 0);
    expect("is: big is a circle too", src, "T3", 1 + 10 + 1000, 0);
    expect("is: square", src, "T4", 100 + 10000, 0);
    expect("is: the base", src, "T5", 10000, 0);
    expect("is: NIL", src, "T6", 10000, 0);
    expect("guards", src, "T7", 36 + 3, 0);
    expect_trap("guard fails", src, "T8", 3, 0);
    expect_trap("guard of NIL passes, the dereference traps", src, "T9", 2, 0);
    expect_trap("type case of NIL", src, "T10", 5, 0);
    expect_trap("type case without a matching arm", src, "T11", 5, 0);
    expect("first matching arm wins", src, "T12", 1, 0);
    expect("pointers of different types compare", src, "T13", 11, 0);

    expect("tag of record variables", src, "D1", 1000 + 200 + 10 + 2, 0);
    expect("tag of heap objects", src, "D2", 2000 + 300 + 40 + 3, 0);
    expect("tag passed on", src, "D3", 33, 0);
    expect("guard on a VAR record", src, "D4", 7, 0);
    expect_trap("guard on a VAR record fails", src, "D5", 3, 0);
    expect("type case on a VAR record", src, "D6", (3 + 20) * 100 + 32, 0);
    expect("type case on a VAR record, another arm", src, "D7", 13, 0);
    expect_trap("type case on a VAR record, no arm", src, "D8", 5, 0);
    expect("type test through a static link", src, "D9", 11 * 100 + 1 * 10 + 0, 0);
    expect_trap("a record through NIL", src, "D10", 2, 0);
    expect("record through a pointer as a VAR argument", src, "D11", 42, 0);
    expect("deep expressions with guards", src, "Pressure", 71 * 1000 + (21 + 10 + 3), 0);
    expect("NEW with a deep destination", src, "DeepNew", 8, 1, (int64_t)3);
    expect("pointers to arrays: tests against their own type", src, "Plain", 1 + 10 + 100 + 5 + 5, 0);
    expect_trap("type case of a NIL array pointer", src, "PlainNil", 5, 0);
    expect("NIL is not a Circle (after a range check left t5 non-zero)", src, "N1", 10, 0);
    expect("a NIL guard passes", src, "N2", 5, 0);
    expect_trap("type case of NIL (after a range check)", src, "N3", 5, 0);
    expect("a guard at the end of a long sum", src, "N4", 15, 0);
    expect("tag with plain arguments around it", src, "M1", 132, 0);
    expect("tag with calls in the arguments", src, "M2", 132, 0);
    expect("two records", src, "M3", 24, 0);
    expect("two records, variables and fields", src, "M4", 22 * 100 + 12, 0);
    expect("type tests in conditions", src, "PIs", 110, 0);
    expect("assignment of records through pointers", src, "D12", 6, 0);
}

/* What NEW leaves in the header: the address of a descriptor inside the code. A descriptor is
 * the length n of the chain of record types from the root down to the object's type, then n
 * identities (64-bit), root first. */
static void test_headers(void)
{
    const char *src =
        MX("TYPE Node = POINTER TO NodeDesc; NodeDesc = RECORD val: INTEGER; next: Node END;"
           " Shape = POINTER TO ShapeRec; ShapeRec = RECORD id: INTEGER END;"
           " Circle = POINTER TO CircleRec; CircleRec = RECORD (ShapeRec) r: INTEGER END;"
           " Arr = ARRAY 4 OF INTEGER; PA = POINTER TO Arr;"
           " VAR n: Node; s: Shape; c: Circle; a: PA;"
           " PROCEDURE Make(); BEGIN NEW(n); NEW(s); NEW(c); NEW(a) END Make;");
    struct prog p;
    uint64_t tag[4], ptr[4], len[3], id[3][2];
    const char *name[4] = {"n", "s", "c", "a"};

    if (!build(&p, src, 0)) {
        check(0, "headers: did not compile");
        return;
    }
    init(&p);
    check(call(&p, "Make", 0, NULL).kind == R_RETURNED, "headers: Make");
    for (int i = 0; i < 4; i++) {
        ptr[i] = (uint64_t)global(&p, name[i]);
        rv_read(&sim, ptr[i] - 8, &tag[i], 8);
        if (i < 3) {
            check(tag[i] >= BASE && tag[i] + 16 <= BASE + p.code.size && tag[i] % 8 == 0,
                  "header %d points into the code, aligned: %#llx", i, (unsigned long long)tag[i]);
            rv_read(&sim, tag[i], &len[i], 8);
            check(len[i] == (i == 2 ? 2u : 1u), "descriptor %d: chain length %llu", i, (unsigned long long)len[i]);
            for (uint64_t k = 0; k < len[i] && k < 2; k++) {
                rv_read(&sim, tag[i] + 8 + 8 * k, &id[i][k], 8);
            }
        } else {
            check(tag[i] == 0, "an array has no descriptor");
        }
    }
    check(tag[0] != tag[1] && tag[1] != tag[2] && tag[0] != tag[2], "three types, three descriptors");
    check(id[0][0] != id[1][0], "two root types have different identities");
    check(id[2][0] == id[1][0], "Circle's chain starts with Shape's identity");
    check(id[2][1] != id[2][0], "and ends with its own");
    check(ptr[0] % 16 == 8 && ptr[1] % 16 == 8 && ptr[3] % 16 == 8, "objects follow a 16-aligned header block");
    unbuild(&p);
}

/* The binary search tree, with VAR pointer parameters, against a model in C. */
static void test_tree_fuzz(int rounds)
{
    const char *src =
        MX("TYPE Tree = POINTER TO TNode; TNode = RECORD key: INTEGER; left, right: Tree END;"
           " VAR root: Tree; x: INTEGER;"
           " PROCEDURE Insert(VAR t: Tree; k: INTEGER);"
           " BEGIN IF t = NIL THEN NEW(t); t.key := k ELSIF k < t.key THEN Insert(t.left, k)"
           " ELSIF k > t.key THEN Insert(t.right, k) END END Insert;"
           " PROCEDURE Count(t: Tree): INTEGER; VAR c: INTEGER;"
           " BEGIN IF t = NIL THEN c := 0 ELSE c := 1 + Count(t.left) + Count(t.right) END; RETURN c END Count;"
           " PROCEDURE Sum(t: Tree): INTEGER; VAR c: INTEGER;"
           " BEGIN IF t = NIL THEN c := 0 ELSE c := t.key + Sum(t.left) + Sum(t.right) END; RETURN c END Sum;"
           " PROCEDURE Height(t: Tree): INTEGER; VAR a, b: INTEGER;"
           " BEGIN IF t = NIL THEN a := 0 ELSE a := Height(t.left); b := Height(t.right);"
           " IF b > a THEN a := b END; INC(a) END; RETURN a END Height;"
           " PROCEDURE Run(seed, n: INTEGER): INTEGER; VAR i: INTEGER;"
           " BEGIN root := NIL; x := seed; FOR i := 1 TO n DO"
           " x := (x * 1103515245 + 12345) MOD 2147483648; Insert(root, x DIV 65536 MOD 500) END;"
           " RETURN Count(root) * 1000000 + Height(root) * 10000 + Sum(root) MOD 10000 END Run;");

    for (int round = 0; round < rounds; round++) {
        struct prog p;
        int64_t seed = 1 + round * 7919, n = 1 + (round * 37) % 300, x = seed, want;
        struct cnode *root = NULL;
        struct res r;
        int64_t args[2];

        for (int64_t i = 0; i < n; i++) {
            x = (x * 1103515245 + 12345) % 2147483648;
            c_insert(&root, x / 65536 % 500);
        }
        want = c_count(root) * 1000000 + c_height(root) * 10000 + c_sum(root) % 10000;
        c_free(root);
        if (!build(&p, src, 0)) {
            check(0, "tree: did not compile");
            return;
        }
        init(&p);
        args[0] = seed;
        args[1] = n;
        r = call(&p, "Run", 2, args);
        check(r.kind == R_RETURNED && r.v == want, "tree %d: kind %d got %lld want %lld", round, r.kind,
              (long long)r.v, (long long)want);
        unbuild(&p);
    }
}

/* ---- string literals ---- */

static void test_strings(void)
{
    const char *src =
        MX("CONST Hello = \"hello\"; Empty = \"\";"
           " VAR buf: ARRAY 16 OF CHAR; big: ARRAY 40 OF CHAR;"
           " PROCEDURE Len(s: ARRAY OF CHAR): INTEGER; VAR n: INTEGER;"
           " BEGIN n := 0; WHILE (n < LEN(s)) & (s[n] # 0X) DO INC(n) END; RETURN n END Len;"
           " PROCEDURE Arr(s: ARRAY OF CHAR): INTEGER; RETURN LEN(s) END Arr;"
           " PROCEDURE Sum(s: ARRAY OF CHAR): INTEGER; VAR i, t: INTEGER;"
           " BEGIN i := 0; t := 0; WHILE s[i] # 0X DO t := t + ORD(s[i]); INC(i) END; RETURN t END Sum;"
           " PROCEDURE Code(c: CHAR): INTEGER; RETURN ORD(c) END Code;"
           " PROCEDURE Two(a, b: ARRAY OF CHAR): INTEGER; RETURN Len(a) * 100 + Len(b) END Two;"
           " PROCEDURE Change(VAR s: ARRAY OF CHAR); BEGIN s[0] := \"Z\" END Change;"
           " PROCEDURE T1(): INTEGER; RETURN Len(\"abc\") END T1;"
           " PROCEDURE T2(): INTEGER; RETURN Arr(\"abc\") END T2;"
           " PROCEDURE T3(): INTEGER; RETURN Len(Hello) * 10 + Arr(Hello) END T3;"
           " PROCEDURE T4(): INTEGER; BEGIN buf := \"hi\"; RETURN Len(buf) * 100 + ORD(buf[1]) END T4;"
           " PROCEDURE T5(): INTEGER; BEGIN buf := \"a longer one\"; buf := \"x\";"
           " RETURN Len(buf) * 1000 + ORD(buf[2]) END T5;"
           " PROCEDURE T6(): INTEGER; BEGIN big := \"0123456789012345678901234567890123456\";"
           " RETURN Len(big) * 100 + ORD(big[36]) END T6;"
           " PROCEDURE T7(): INTEGER; RETURN Len(\"\") * 10 + Arr(Empty) END T7;"
           " PROCEDURE T8(): INTEGER; RETURN Sum(\"ab\") + Sum(\"ab\") + Sum(\"b\") END T8;"
           " PROCEDURE T9(): INTEGER; RETURN Code(\"x\") END T9;"
           " PROCEDURE T10(): INTEGER; RETURN Two(\"abcd\", \"xy\") + Two(Hello, \"\") END T10;"
           " PROCEDURE T11(): INTEGER; BEGIN buf := \"abc\"; Change(buf); RETURN ORD(buf[0]) * 10 + Len(buf) END T11;"
           " PROCEDURE T12(): INTEGER; VAR loc: ARRAY 8 OF CHAR; BEGIN loc := \"loc\"; RETURN Len(loc) + Sum(loc) END T12;"
           " PROCEDURE T13(i: INTEGER): INTEGER; BEGIN RETURN Len(\"abcdef\") + Arr(\"abcdef\") + i END T13;");

    expect("string to open array", src, "T1", 3, 0);
    expect("literal length counts the NUL", src, "T2", 4, 0);
    expect("named string constant", src, "T3", 5 * 10 + 6, 0);
    expect("assign a string", src, "T4", 2 * 100 + 'i', 0);
    expect("a shorter string leaves the rest", src, "T5", 1 * 1000 + 'l', 0);
    expect("a long string assignment", src, "T6", 37 * 100 + '6', 0);
    expect("empty string", src, "T7", 0 * 10 + 1, 0);
    expect("repeated literal", src, "T8", 2 * (97 + 98) + 98, 0);
    expect("one-character string as CHAR", src, "T9", 'x', 0);
    expect("two string arguments", src, "T10", 4 * 100 + 2 + 5 * 100 + 0, 0);
    expect("string through a VAR parameter", src, "T11", 'Z' * 10 + 3, 0);
    expect("string into a local array", src, "T12", 3 + 'l' + 'o' + 'c', 0);
    expect("strings with arguments after", src, "T13", 6 + 7 + 5, 1, (int64_t)5);
    expect_gen_error("assign a string to a non-char array",
                     MX("VAR a: ARRAY 4 OF INTEGER; PROCEDURE Q(); BEGIN a := \"hi\" END Q;"), "");
}

/* ---- SET ---- */

static const char *set_src(void)
{
    return MX("TYPE R = RECORD s: SET; n: INTEGER END; VAR gs: SET; ga: ARRAY 3 OF SET; gr: R;"
              " PROCEDURE Id(x: INTEGER): INTEGER; RETURN x END Id;"
              " PROCEDURE Add(a, b: SET): SET; RETURN a + b END Add;"
              " PROCEDURE Sub(a, b: SET): SET; RETURN a - b END Sub;"
              " PROCEDURE Mul(a, b: SET): SET; RETURN a * b END Mul;"
              " PROCEDURE Div(a, b: SET): SET; RETURN a / b END Div;"
              " PROCEDURE Neg(a: SET): SET; RETURN -a END Neg;"
              " PROCEDURE In(x: INTEGER; s: SET): INTEGER; VAR r: INTEGER;"
              " BEGIN IF x IN s THEN r := 1 ELSE r := 0 END; RETURN r END In;"
              " PROCEDURE InV(x: INTEGER; s: SET): INTEGER; VAR b: BOOLEAN; r: INTEGER;"
              " BEGIN b := x IN s; IF b THEN r := 1 ELSE r := 0 END; RETURN r END InV;"
              " PROCEDURE Sub2(a, b: SET): INTEGER; VAR r: INTEGER; BEGIN r := 0;"
              " IF a <= b THEN r := r + 1 END; IF a >= b THEN r := r + 2 END;"
              " IF a = b THEN r := r + 4 END; IF a # b THEN r := r + 8 END; RETURN r END Sub2;"
              " PROCEDURE SubV(a, b: SET): INTEGER; VAR p, q, e, n: BOOLEAN; r: INTEGER;"
              " BEGIN p := a <= b; q := a >= b; e := a = b; n := a # b; r := 0;"
              " IF p THEN r := r + 1 END; IF q THEN r := r + 2 END; IF e THEN r := r + 4 END; IF n THEN r := r + 8 END;"
              " RETURN r END SubV;"
              " PROCEDURE Cons(x, y: INTEGER): SET; RETURN {x, y..y + 2, 5} END Cons;"
              " PROCEDURE Range(lo, hi: INTEGER): SET; RETURN {lo..hi} END Range;"
              " PROCEDURE Const(): SET; RETURN {0, 3..5, 63} END Const;"
              " PROCEDURE Empty(): SET; RETURN {} END Empty;"
              " PROCEDURE T1(): INTEGER; VAR s: SET; BEGIN s := {}; INCL(s, 3); INCL(s, 63); INCL(s, Id(5)); EXCL(s, 3);"
              " RETURN ORD(s) END T1;"
              " PROCEDURE T2(): INTEGER; BEGIN gs := {1}; INCL(gs, 2); ga[1] := {7}; INCL(ga[Id(1)], 9); EXCL(ga[1], 7);"
              " gr.s := {4}; INCL(gr.s, 6); gr.n := ORD(gr.s); RETURN ORD(gs) + ORD(ga[1]) * 100 + gr.n * 100000 END T2;"
              " PROCEDURE Bad(x: INTEGER): INTEGER; VAR s: SET; BEGIN s := {}; INCL(s, x); RETURN ORD(s) END Bad;"
              " PROCEDURE Bad2(x: INTEGER): INTEGER; VAR s: SET; BEGIN s := {}; EXCL(s, x); RETURN ORD(s) END Bad2;"
              " PROCEDURE ByVar(VAR s: SET; x: INTEGER); BEGIN INCL(s, x) END ByVar;"
              " PROCEDURE T3(): INTEGER; VAR s: SET; BEGIN s := {}; ByVar(s, 2); ByVar(gs, 10); ByVar(ga[2], 12);"
              " RETURN ORD(s) + ORD(gs) + ORD(ga[2]) END T3;"
              " PROCEDURE Take(s: SET): INTEGER; RETURN ORD(s) END Take;"
              " PROCEDURE ArgLit(): INTEGER; RETURN Take({1, 2}) END ArgLit;"
              " PROCEDURE ArgVar(): INTEGER; BEGIN gs := {4}; RETURN Take(gs) END ArgVar;"
              " PROCEDURE ArgNeg(): INTEGER; BEGIN gs := {4}; RETURN Take(-gs) END ArgNeg;"
              " PROCEDURE Deep(a, b, c: SET; x: INTEGER): INTEGER; VAR r: INTEGER;"
              " BEGIN IF (x IN a + b) & (x + 1 IN b * c) OR (a - c <= b / c) THEN r := 1 ELSE r := 0 END; RETURN r END Deep;");
}

static void test_sets(void)
{
    const char *src = set_src();
    const int64_t A = 0x0f0f, B = 0x00ff, C = (int64_t)0x8000000000000001ull;

    expect("set +", src, "Add", A | B, 2, A, B);
    expect("set -", src, "Sub", A & ~B, 2, A, B);
    expect("set *", src, "Mul", A & B, 2, A, B);
    expect("set /", src, "Div", A ^ B, 2, A, B);
    expect("set unary -", src, "Neg", ~A, 1, A);
    expect("set unary - of empty", src, "Neg", -1, 1, (int64_t)0);
    expect("IN yes", src, "In", 1, 2, (int64_t)3, A);
    expect("IN no", src, "In", 0, 2, (int64_t)4, A);
    expect("IN bit 63", src, "In", 1, 2, (int64_t)63, C);
    expect("IN bit 0", src, "In", 1, 2, (int64_t)0, C);
    expect("IN 64 is in no set", src, "In", 0, 2, (int64_t)64, (int64_t)-1);
    expect("IN 128 is in no set", src, "In", 0, 2, (int64_t)128, (int64_t)-1);
    expect("IN negative is in no set", src, "In", 0, 2, (int64_t)-1, (int64_t)-1);
    expect("IN as a value", src, "InV", 1, 2, (int64_t)8, A);
    expect("IN as a value, no", src, "InV", 0, 2, (int64_t)4, A);
    expect("IN as a value, 64", src, "InV", 0, 2, (int64_t)64, (int64_t)-1);
    expect("relations equal", src, "Sub2", 1 + 2 + 4, 2, A, A);
    expect("relations subset", src, "Sub2", 1 + 8, 2, B, A | B);
    expect("relations superset", src, "Sub2", 2 + 8, 2, A | B, B);
    expect("relations unrelated", src, "Sub2", 8, 2, A, B << 4 ^ 1);
    expect("relations as values", src, "SubV", 1 + 8, 2, B, A | B);
    expect("relations as values, equal", src, "SubV", 1 + 2 + 4, 2, (int64_t)0, (int64_t)0);
    expect("constructor", src, "Cons", (1 << 2) | (1 << 7) | (1 << 8) | (1 << 9) | (1 << 5), 2, (int64_t)2, (int64_t)7);
    expect("constructor with 63", src, "Cons", (int64_t)((1ull << 61) | (1ull << 62) | (1ull << 63) | 32 | 1), 2, (int64_t)0, (int64_t)61);
    expect("range", src, "Range", 0x7f8, 2, (int64_t)3, (int64_t)10);
    expect("range 0..63", src, "Range", -1, 2, (int64_t)0, (int64_t)63);
    expect("range single", src, "Range", (int64_t)(1ull << 63), 2, (int64_t)63, (int64_t)63);
    expect("range empty", src, "Range", 0, 2, (int64_t)5, (int64_t)4);
    expect("constant set", src, "Const", (int64_t)((1ull << 63) | 1 | 8 | 16 | 32), 0);
    expect("empty set", src, "Empty", 0, 0);
    expect("INCL EXCL", src, "T1", (1 << 5) | (int64_t)(1ull << 63), 0);
    expect("INCL EXCL on globals, elements and fields", src, "T2",
           (1 << 1 | 1 << 2) + (1 << 9) * 100 + (1 << 4 | 1 << 6) * 100000, 0);
    expect("INCL through VAR parameters", src, "T3", (1 << 2) + (1 << 10) + (1 << 12), 0);
    expect("set literal argument", src, "ArgLit", 6, 0);
    expect("set variable argument", src, "ArgVar", 16, 0);
    expect("set negation argument", src, "ArgNeg", ~16, 0);
    for (int x = 0; x < 66; x += 5) { /* a mixed condition, against the same thing in C */
        const uint64_t ts[3][3] = {{(uint64_t)A, (uint64_t)B, (uint64_t)C}, {(uint64_t)B, (uint64_t)C, (uint64_t)A},
                                   {(uint64_t)C, (uint64_t)A, (uint64_t)B}};

        for (int t = 0; t < 3; t++) {
            uint64_t a = ts[t][0], b = ts[t][1], c = ts[t][2];
            int in1 = x < 64 && (((a | b) >> x) & 1), in2 = x + 1 < 64 && (((b & c) >> (x + 1)) & 1);
            int want = (in1 && in2) || ((a & ~c & ~(b ^ c)) == 0);

            expect("nested set condition", src, "Deep", want, 4, (int64_t)a, (int64_t)b, (int64_t)c, (int64_t)x);
        }
    }
    expect_trap("set element out of range (constructor, low)", src, "Range", 8, 2, (int64_t)-1, (int64_t)3);
    expect_trap("set element out of range (constructor, high)", src, "Range", 8, 2, (int64_t)3, (int64_t)64);
    expect_trap("set element out of range (cons)", src, "Cons", 8, 2, (int64_t)64, (int64_t)0);
    expect_trap("INCL out of range", src, "Bad", 8, 1, (int64_t)64);
    expect_trap("INCL negative", src, "Bad", 8, 1, (int64_t)-3);
    expect_trap("EXCL out of range", src, "Bad2", 8, 1, (int64_t)100);
    expect("INCL last valid element", src, "Bad", (int64_t)(1ull << 63), 1, (int64_t)63);
}

/* ---- SET: random expressions against a C evaluation ---- */

/* A random set expression is kept as a tree as well as text, so that C can evaluate it for
 * any values of a, b and c. */
struct sx {
    int op;       /* 'a','b','c': a parameter; 'k': constant; '+', '-', '*', '/'; '~': unary minus */
    int l, r;
    uint64_t k;
};

static int gen_sx(struct sx *pool, int *np, int depth, char *out, size_t cap)
{
    char l[500], r[500];
    int me = (*np)++;
    int k;

    pool[me].l = pool[me].r = -1;
    pool[me].k = 0;
    if (depth == 0 || rndn(5) == 0) {
        k = rndn(5);
        if (k < 3) {
            pool[me].op = 'a' + k;
            snprintf(out, cap, "%c", 'a' + k);
        } else {
            uint64_t m = 0;
            size_t n = 1;
            int cnt = rndn(4);

            pool[me].op = 'k';
            out[0] = '{';
            for (int i = 0; i < cnt; i++) {
                int lo = rndn(64), hi = rndn(4) == 0 ? rndn(64) : lo;

                n += (size_t)snprintf(out + n, cap - n, "%s%d", i > 0 ? ", " : "", lo);
                if (hi != lo) {
                    n += (size_t)snprintf(out + n, cap - n, "..%d", hi);
                }
                for (int j = lo; j <= hi; j++) {
                    m |= (uint64_t)1 << j;
                }
            }
            snprintf(out + n, cap - n, "}");
            pool[me].k = m;
        }
        return me;
    }
    if (rndn(6) == 0) {
        pool[me].op = '~';
        pool[me].l = gen_sx(pool, np, depth - 1, l, sizeof l);
        snprintf(out, cap, "(-%s)", l);
        return me;
    }
    pool[me].l = gen_sx(pool, np, depth - 1, l, sizeof l);
    pool[me].r = gen_sx(pool, np, depth - 1, r, sizeof r);
    pool[me].op = "+-*/"[rndn(4)];
    snprintf(out, cap, "(%s %c %s)", l, pool[me].op, r);
    return me;
}

static uint64_t eval_sx(const struct sx *pool, int i, const uint64_t *v)
{
    uint64_t x, y;

    switch (pool[i].op) {
    case 'a': case 'b': case 'c': return v[pool[i].op - 'a'];
    case 'k': return pool[i].k;
    case '~': return ~eval_sx(pool, pool[i].l, v);
    default: break;
    }
    x = eval_sx(pool, pool[i].l, v);
    y = eval_sx(pool, pool[i].r, v);
    switch (pool[i].op) {
    case '+': return x | y;
    case '-': return x & ~y;
    case '*': return x & y;
    default: return x ^ y;
    }
}

static void test_set_fuzz(int rounds)
{
    enum { PER = 6 };
    static const char *const rel_text[] = {"=", "#", "<=", ">="};

    for (int round = 0; round < rounds; round++) {
        static char src[40000];
        struct sx pool[PER * 3][200];
        int np[PER * 3], roots[PER * 3], rel[PER];
        char text[PER * 3][1500];
        size_t n = 0;
        struct prog p;

        n += (size_t)snprintf(src + n, sizeof src - n, "MODULE M; ");
        for (int i = 0; i < PER; i++) {
            /* F: a set expression; G: a relation of two; H: x IN expression */
            for (int k = 0; k < 3; k++) {
                int idx = i * 3 + k;

                np[idx] = 0;
                roots[idx] = gen_sx(pool[idx], &np[idx], 1 + rndn(4), text[idx], sizeof text[idx]);
            }
            rel[i] = rndn(4);
            n += (size_t)snprintf(src + n, sizeof src - n,
                                  "PROCEDURE F%d(a, b, c: SET): SET; RETURN %s END F%d; "
                                  "PROCEDURE G%d(a, b, c: SET): INTEGER; VAR r: INTEGER; BEGIN "
                                  "IF %s %s %s THEN r := 1 ELSE r := 0 END; RETURN r END G%d; "
                                  "PROCEDURE V%d(a, b, c: SET): INTEGER; VAR t: BOOLEAN; r: INTEGER; BEGIN "
                                  "t := %s %s %s; IF t THEN r := 1 ELSE r := 0 END; RETURN r END V%d; "
                                  "PROCEDURE H%d(x: INTEGER; a, b, c: SET): INTEGER; VAR r: INTEGER; BEGIN "
                                  "IF x IN %s THEN r := 1 ELSE r := 0 END; RETURN r END H%d; ",
                                  i, text[i * 3], i, i, text[i * 3], rel_text[rel[i]], text[i * 3 + 1], i, i,
                                  text[i * 3], rel_text[rel[i]], text[i * 3 + 1], i, i, text[i * 3 + 2], i);
        }
        snprintf(src + n, sizeof src - n, "END M.");
        if (!build(&p, src, 0)) {
            check(0, "set fuzz %d: did not compile:\n%s", round, src);
            return;
        }
        init(&p);
        for (int i = 0; i < PER; i++) {
            for (int t = 0; t < 4; t++) {
                uint64_t v[3];
                int64_t args[4];
                uint64_t x, y;
                int want;
                struct res r;
                char name[16];
                int64_t xv = t == 0 ? 3 : t == 1 ? 63 : t == 2 ? 64 : (int64_t)(rnd() % 70) - 3;

                for (int k = 0; k < 3; k++) {
                    v[k] = t == 3 && k == 0 ? 0 : rndn(3) == 0 ? ~(uint64_t)0 : rnd() & (rndn(2) ? rnd() : ~(uint64_t)0);
                    args[k] = (int64_t)v[k];
                }
                snprintf(name, sizeof name, "F%d", i);
                r = call(&p, name, 3, args);
                x = eval_sx(pool[i * 3], roots[i * 3], v);
                check(r.kind == R_RETURNED && (uint64_t)r.v == x, "set fuzz %d F%d: got %llx want %llx\n%s", round, i,
                      (unsigned long long)r.v, (unsigned long long)x, src);
                y = eval_sx(pool[i * 3 + 1], roots[i * 3 + 1], v);
                switch (rel[i]) {
                case 0: want = x == y; break;
                case 1: want = x != y; break;
                case 2: want = (x & ~y) == 0; break;
                default: want = (y & ~x) == 0; break;
                }
                snprintf(name, sizeof name, "G%d", i);
                r = call(&p, name, 3, args);
                check(r.kind == R_RETURNED && r.v == want, "set fuzz %d G%d: got %lld want %d\n%s", round, i, (long long)r.v, want, src);
                snprintf(name, sizeof name, "V%d", i);
                r = call(&p, name, 3, args);
                check(r.kind == R_RETURNED && r.v == want, "set fuzz %d V%d: got %lld want %d\n%s", round, i, (long long)r.v, want, src);
                {
                    uint64_t z = eval_sx(pool[i * 3 + 2], roots[i * 3 + 2], v);
                    int64_t hargs[4] = {xv, args[0], args[1], args[2]};

                    want = xv >= 0 && xv <= 63 && ((z >> xv) & 1) != 0;
                    snprintf(name, sizeof name, "H%d", i);
                    r = call(&p, name, 4, hargs);
                    check(r.kind == R_RETURNED && r.v == want, "set fuzz %d H%d x=%lld: got %lld want %d\n%s", round, i,
                          (long long)xv, (long long)r.v, want, src);
                }
            }
        }
        unbuild(&p);
    }
}

/* ---- string comparison and COPY ---- */

static const char *cmp_src(void)
{
    return MX("CONST Abc = \"abc\";"
              " VAR a, b: ARRAY 8 OF CHAR; f: ARRAY 3 OF CHAR;"
              " PROCEDURE Id(x: INTEGER): INTEGER; RETURN x END Id;"
              " PROCEDURE Fill(VAR s: ARRAY OF CHAR; c: CHAR); VAR i: INTEGER; BEGIN FOR i := 0 TO LEN(s) - 1 DO s[i] := c END END Fill;"
              /* all six relations as one number, each as a condition */
              " PROCEDURE Rel(VAR x, y: ARRAY OF CHAR): INTEGER; VAR r: INTEGER; BEGIN r := 0;"
              " IF x = y THEN r := r + 1 END; IF x # y THEN r := r + 2 END; IF x < y THEN r := r + 4 END;"
              " IF x <= y THEN r := r + 8 END; IF x > y THEN r := r + 16 END; IF x >= y THEN r := r + 32 END; RETURN r END Rel;"
              /* the same as values */
              " PROCEDURE RelV(VAR x, y: ARRAY OF CHAR): INTEGER; VAR r: INTEGER; p: BOOLEAN; BEGIN r := 0;"
              " p := x = y; IF p THEN r := r + 1 END; p := x # y; IF p THEN r := r + 2 END; p := x < y; IF p THEN r := r + 4 END;"
              " p := x <= y; IF p THEN r := r + 8 END; p := x > y; IF p THEN r := r + 16 END; p := x >= y; IF p THEN r := r + 32 END;"
              " RETURN r END RelV;"
              " PROCEDURE T1(): INTEGER; BEGIN a := \"abc\"; b := \"abd\"; RETURN Rel(a, b) END T1;"
              " PROCEDURE T2(): INTEGER; BEGIN a := \"abc\"; b := \"abc\"; RETURN Rel(a, b) END T2;"
              " PROCEDURE T3(): INTEGER; BEGIN a := \"abd\"; b := \"abc\"; RETURN Rel(a, b) END T3;"
              " PROCEDURE T4(): INTEGER; BEGIN a := \"ab\"; b := \"abc\"; RETURN Rel(a, b) END T4;"
              " PROCEDURE T5(): INTEGER; BEGIN a := \"\"; b := \"\"; RETURN Rel(a, b) END T5;"
              " PROCEDURE T6(): INTEGER; BEGIN a := \"\"; b := \"x\"; RETURN Rel(a, b) END T6;"
              " PROCEDURE T7(): INTEGER; BEGIN a := \"abc\"; RETURN Rel(a, a) END T7;"
              " PROCEDURE T8(): INTEGER; BEGIN a := \"abd\"; b := \"abc\"; RETURN RelV(a, b) END T8;"
              " PROCEDURE T9(): INTEGER; BEGIN a := \"abc\"; b := \"abc\"; RETURN RelV(a, b) END T9;"
              /* against literals, with the array first and second */
              " PROCEDURE L1(): INTEGER; VAR r: INTEGER; BEGIN a := \"abc\"; r := 0;"
              " IF a = \"abc\" THEN r := r + 1 END; IF \"abc\" = a THEN r := r + 2 END; IF a < \"abd\" THEN r := r + 4 END;"
              " IF \"abd\" > a THEN r := r + 8 END; IF a # Abc THEN r := r + 16 END; IF Abc <= a THEN r := r + 32 END; RETURN r END L1;"
              " PROCEDURE L2(): INTEGER; VAR r: INTEGER; BEGIN r := 0;"
              " IF \"a\" < \"b\" THEN r := r + 1 END; IF \"b\" < \"a\" THEN r := r + 2 END; IF \"\" = \"\" THEN r := r + 4 END;"
              " IF \"ab\" < \"abc\" THEN r := r + 8 END; RETURN r END L2;"
              /* an array with no NUL: all of it is compared */
              " PROCEDURE U1(): INTEGER; BEGIN Fill(f, \"x\"); RETURN Rel(f, f) END U1;"
              " PROCEDURE U2(): INTEGER; VAR r: INTEGER; BEGIN Fill(f, \"x\"); r := 0;"
              " IF f = \"xxx\" THEN r := r + 1 END; IF f > \"xx\" THEN r := r + 2 END; IF f < \"xxy\" THEN r := r + 4 END; RETURN r END U2;"
              /* high characters compare as unsigned */
              " PROCEDURE H1(): INTEGER; VAR r: INTEGER; BEGIN a[0] := CHR(200); a[1] := 0X; b[0] := CHR(65); b[1] := 0X;"
              " r := 0; IF a > b THEN r := 1 END; RETURN r END H1;"
              /* in bigger expressions: live temporaries must survive */
              " PROCEDURE X1(n: INTEGER): INTEGER; BEGIN a := \"abc\"; b := \"abd\";"
              " RETURN n + Id(3) * (Id(2) + n) + ORD(a < b) * 100 END X1;"
              " PROCEDURE X2(n: INTEGER): INTEGER; VAR r: INTEGER; BEGIN a := \"abc\"; b := \"abc\"; r := 0;"
              " IF (n > 0) & (a = b) & (Id(n) # 0) OR (a # b) THEN r := 1 END; RETURN r END X2;"
              " PROCEDURE Open1(s: ARRAY OF CHAR; t: ARRAY OF CHAR): INTEGER; VAR r: INTEGER; BEGIN r := 0;"
              " IF s < t THEN r := r + 1 END; IF s = \"hi\" THEN r := r + 2 END; IF t # \"\" THEN r := r + 4 END; RETURN r END Open1;"
              " PROCEDURE O1(): INTEGER; RETURN Open1(\"ab\", \"b\") END O1;"
              " PROCEDURE O2(): INTEGER; RETURN Open1(\"hi\", \"\") END O2;"
              /* COPY */
              " PROCEDURE C1(): INTEGER; BEGIN Fill(a, \"z\"); COPY(\"hello\", a); RETURN ORD(a[0]) * 1000000 + ORD(a[4]) * 10000 + ORD(a[5]) * 100 + ORD(a[6]) END C1;"
              " PROCEDURE C2(): INTEGER; BEGIN Fill(a, \"z\"); COPY(\"0123456789\", a); RETURN ORD(a[6]) * 100 + ORD(a[7]) END C2;"
              " PROCEDURE C3(): INTEGER; BEGIN Fill(f, \"z\"); COPY(\"abcdef\", f); RETURN ORD(f[0]) * 10000 + ORD(f[1]) * 100 + ORD(f[2]) END C3;"
              " PROCEDURE C4(): INTEGER; BEGIN a := \"first\"; COPY(a, b); COPY(\"\", a); RETURN ORD(b[0]) * 100 + ORD(a[0]) END C4;"
              " PROCEDURE C5(): INTEGER; VAR e: ARRAY 1 OF CHAR; BEGIN e[0] := \"q\"; COPY(\"abc\", e); RETURN ORD(e[0]) END C5;"
              " PROCEDURE Cp(VAR d: ARRAY OF CHAR; s: ARRAY OF CHAR); BEGIN COPY(s, d) END Cp;"
              " PROCEDURE C6(): INTEGER; BEGIN Cp(b, \"copied\"); RETURN ORD(b[0]) * 100 + ORD(b[5]) END C6;"
              " PROCEDURE C7(): INTEGER; BEGIN a := \"same\"; COPY(a, a); RETURN ORD(a[0]) * 100 + ORD(a[3]) END C7;");
}

static void test_string_compare(void)
{
    const char *src = cmp_src();
    /* bits: = 1, # 2, < 4, <= 8, > 16, >= 32 */
    const int LT = 2 + 4 + 8, EQ = 1 + 8 + 32, GT = 2 + 16 + 32;

    expect("abc < abd", src, "T1", LT, 0);
    expect("abc = abc", src, "T2", EQ, 0);
    expect("abd > abc", src, "T3", GT, 0);
    expect("prefix is smaller", src, "T4", LT, 0);
    expect("empty = empty", src, "T5", EQ, 0);
    expect("empty < x", src, "T6", LT, 0);
    expect("same array", src, "T7", EQ, 0);
    expect("relations as values >", src, "T8", GT, 0);
    expect("relations as values =", src, "T9", EQ, 0);
    expect("against literals and a named constant", src, "L1", 1 + 2 + 4 + 8 + 0 + 32, 0);
    expect("literal with literal", src, "L2", 1 + 4 + 8, 0);
    expect("an array without a NUL", src, "U1", EQ, 0);
    expect("an array without a NUL against literals", src, "U2", 1 + 2 + 4, 0);
    expect("characters compare as unsigned", src, "H1", 1, 0);
    expect("string comparison inside an expression", src, "X1", 5 + 3 * (2 + 5) + 100, 1, (int64_t)5);
    expect("string comparison in a condition", src, "X2", 1, 1, (int64_t)1);
    expect("string comparison in a condition, false", src, "X2", 0, 1, (int64_t)0);
    expect("open array parameters", src, "O1", 1 + 4, 0);
    expect("open array parameters 2", src, "O2", 2, 0);
    expect("COPY", src, "C1", 'h' * 1000000 + 'o' * 10000 + 0 * 100 + 'z', 0);
    expect("COPY cuts to fit", src, "C2", '6' * 100 + 0, 0);
    expect("COPY into a short array", src, "C3", 'a' * 10000 + 'b' * 100 + 0, 0);
    expect("COPY from an array, and an empty string", src, "C4", 'f' * 100 + 0, 0);
    expect("COPY into one character", src, "C5", 0, 0);
    expect("COPY through parameters", src, "C6", 'c' * 100 + 'd', 0);
    expect("COPY onto itself", src, "C7", 's' * 100 + 'e', 0);
}

/* ---- procedure variables ---- */

static void test_multidim(void)
{
    const char *src =
        MX("TYPE Rec = RECORD x, y, z: INTEGER END; VAR rm: ARRAY 2, 3 OF Rec; m: ARRAY 3, 4 OF INTEGER; c: ARRAY 2, 3 OF CHAR; v: ARRAY 5 OF INTEGER;"
           " cube: ARRAY 2, 3, 4 OF INTEGER;"
           " PROCEDURE Fill; VAR i, j: INTEGER; BEGIN FOR i := 0 TO 2 DO FOR j := 0 TO 3 DO m[i, j] := 10 * i + j END END END Fill;"
           " PROCEDURE Sum(a: ARRAY OF ARRAY OF INTEGER): INTEGER; VAR i, j, s: INTEGER;"
           " BEGIN s := 0; FOR i := 0 TO LEN(a, 0) - 1 DO FOR j := 0 TO LEN(a, 1) - 1 DO s := s + a[i, j] * (i + 1) END END; RETURN s END Sum;"
           " PROCEDURE SumV(VAR a: ARRAY OF ARRAY OF INTEGER): INTEGER; VAR i, j, s: INTEGER;"
           " BEGIN s := 0; FOR i := 0 TO LEN(a) - 1 DO FOR j := 0 TO LEN(a[0]) - 1 DO s := s + a[i][j] END END; RETURN s END SumV;"
           " PROCEDURE Row(a: ARRAY OF INTEGER): INTEGER; VAR i, s: INTEGER; BEGIN s := 0; FOR i := 0 TO LEN(a) - 1 DO s := s * 3 + a[i] END; RETURN s END Row;"
           " PROCEDURE Rows(VAR a: ARRAY OF ARRAY OF INTEGER; k: INTEGER): INTEGER; BEGIN RETURN Row(a[k]) END Rows;"
           " PROCEDURE Fwd(VAR a: ARRAY OF ARRAY OF INTEGER): INTEGER; BEGIN RETURN SumV(a) + 1000 * LEN(a, 1) END Fwd;"
           " PROCEDURE Scribble(a: ARRAY OF ARRAY OF INTEGER): INTEGER; VAR i, j: INTEGER;"
           " BEGIN FOR i := 0 TO LEN(a) - 1 DO FOR j := 0 TO LEN(a, 1) - 1 DO a[i, j] := -1 END END; RETURN a[1, 1] END Scribble;"
           " PROCEDURE Set(VAR a: ARRAY OF ARRAY OF INTEGER; i, j, x: INTEGER); BEGIN a[i, j] := x END Set;"
           " PROCEDURE Cube(VAR a: ARRAY OF ARRAY OF ARRAY OF INTEGER): INTEGER; VAR i, j, k, s: INTEGER;"
           " BEGIN s := 0; FOR i := 0 TO LEN(a, 0) - 1 DO FOR j := 0 TO LEN(a, 1) - 1 DO FOR k := 0 TO LEN(a, 2) - 1 DO"
           " s := s + a[i, j, k] * (100 * i + 10 * j + k + 1) END END END; RETURN s * 1000 + LEN(a, 0) * 100 + LEN(a, 1) * 10 + LEN(a, 2) END Cube;"
           " PROCEDURE Plane(VAR a: ARRAY OF ARRAY OF ARRAY OF INTEGER; i: INTEGER): INTEGER; BEGIN RETURN Sum(a[i]) END Plane;"
           " PROCEDURE Chars(VAR a: ARRAY OF ARRAY OF CHAR): INTEGER; VAR i, j, s: INTEGER;"
           " BEGIN s := 0; FOR i := 0 TO LEN(a) - 1 DO FOR j := 0 TO LEN(a, 1) - 1 DO s := s * 7 + ORD(a[i, j]) END END; RETURN s END Chars;"

           " PROCEDURE T1(): INTEGER; BEGIN Fill; RETURN Sum(m) END T1;"
           " PROCEDURE T2(): INTEGER; BEGIN Fill; RETURN SumV(m) END T2;"
           " PROCEDURE T3(): INTEGER; BEGIN Fill; RETURN Rows(m, 0) * 10000 + Rows(m, 2) END T3;"
           " PROCEDURE T4(): INTEGER; BEGIN Fill; RETURN Fwd(m) END T4;"
           " PROCEDURE T5(): INTEGER; VAR r: INTEGER; BEGIN Fill; r := Scribble(m); RETURN r * 1000 + m[1, 1] END T5;"
           " PROCEDURE T6(): INTEGER; BEGIN Fill; Set(m, 2, 3, 77); Set(m, 0, 0, 5); RETURN m[2, 3] * 100 + m[0, 0] + m[1, 2] * 100000 END T6;"
           " PROCEDURE T7(): INTEGER; VAR i, j, k: INTEGER; BEGIN FOR i := 0 TO 1 DO FOR j := 0 TO 2 DO FOR k := 0 TO 3 DO"
           " cube[i, j, k] := i + j + k END END END; RETURN Cube(cube) END T7;"
           " PROCEDURE T8(): INTEGER; VAR i, j, k: INTEGER; BEGIN FOR i := 0 TO 1 DO FOR j := 0 TO 2 DO FOR k := 0 TO 3 DO"
           " cube[i, j, k] := 10 * i + j + k END END END; RETURN Plane(cube, 1) * 10 + Plane(cube, 0) END T8;"
           " PROCEDURE T9(): INTEGER; VAR i, j: INTEGER; BEGIN FOR i := 0 TO 1 DO FOR j := 0 TO 2 DO c[i, j] := CHR(65 + 3 * i + j) END END; RETURN Chars(c) END T9;"

           " PROCEDURE T11(): INTEGER; BEGIN Fill; RETURN Rows(m, 3) END T11;"
           " PROCEDURE T12(): INTEGER; BEGIN Fill; Set(m, 1, 4, 1); RETURN 0 END T12;"
           " PROCEDURE T13(): INTEGER; BEGIN Fill; Set(m, -1, 0, 1); RETURN 0 END T13;"
           " PROCEDURE T14(): INTEGER; VAR x, r: INTEGER; BEGIN Fill; x := 5; r := Sum(m) + x; RETURN r + Sum(m) * 100 + Row(m[1]) END T14;"
           " PROCEDURE Nest(VAR a: ARRAY OF ARRAY OF INTEGER): INTEGER; VAR t: INTEGER;"
           " PROCEDURE In(i: INTEGER): INTEGER; BEGIN RETURN a[i, LEN(a, 1) - 1] + LEN(a) END In;"
           " BEGIN t := In(1) + In(2); RETURN t END Nest;"
           " PROCEDURE T16(): INTEGER; BEGIN Fill; RETURN Nest(m) END T16;"
           " PROCEDURE RSum(VAR a: ARRAY OF ARRAY OF Rec): INTEGER; VAR i, j, s: INTEGER;"
           " BEGIN s := 0; FOR i := 0 TO LEN(a) - 1 DO FOR j := 0 TO LEN(a, 1) - 1 DO s := s * 5 + a[i, j].x + 2 * a[i, j].z END END; RETURN s END RSum;"
           " PROCEDURE T17(): INTEGER; VAR i, j: INTEGER; BEGIN FOR i := 0 TO 1 DO FOR j := 0 TO 2 DO rm[i, j].x := i + j; rm[i, j].z := j END END; RETURN RSum(rm) END T17;"
           " PROCEDURE Last(a: ARRAY OF INTEGER): INTEGER; RETURN a[LEN(a) - 1] END Last;"
           " PROCEDURE Mod(a: ARRAY OF INTEGER): INTEGER; BEGIN a[0] := 99; RETURN a[0] END Mod;"
           " PROCEDURE T15(): INTEGER; VAR r: INTEGER; BEGIN v[0] := 1; v[1] := 2; r := Mod(v); RETURN r * 100 + v[0] * 10 + Last(v) * 0 END T15;");

    expect("a fixed matrix as an open one", src, "T1", 356, 0);
    expect("VAR matrix, a[i][j] and LEN(a[0])", src, "T2", 138, 0);
    expect("a row of an open matrix as an open array", src, "T3", 18 * 10000 + 818, 0);
    expect("an open matrix passed on", src, "T4", 138 + 4000, 0);
    expect("a value matrix is a copy", src, "T5", -1000 + 11, 0);
    expect("assign through a VAR matrix", src, "T6", 1207705, 0);
    expect("three dimensions", src, "T7", 5290234, 0);
    expect("a plane of a cube", src, "T8", 3148, 0);
    expect("a matrix of CHAR", src, "T9", 1277787, 0);

    expect_trap("row index out of range", src, "T11", 1, 0);
    expect_trap("column index out of range", src, "T12", 1, 0);
    expect_trap("negative row index", src, "T13", 1, 0);
    expect("live temporaries around matrix calls", src, "T14", 36379, 0);
    expect("a nested procedure uses a matrix parameter", src, "T16", (13 + 3) + (23 + 3), 0);
    expect("a matrix of records", src, "T17", 2677, 0);
    expect("a value open array is a copy", src, "T15", 9910, 0);
}

static void test_procvars(void)
{
    const char *src =
        MX("TYPE Fn = PROCEDURE(x: INTEGER): INTEGER; Op = PROCEDURE(VAR a: INTEGER); Th = PROCEDURE;"
           " Cmp = PROCEDURE(a, b: ARRAY OF CHAR): INTEGER;"
           " Obj = POINTER TO ObjRec; ObjRec = RECORD f: Fn; n: INTEGER END; Holder = RECORD h: Th END;"
           " VAR gf: Fn; tab: ARRAY 3 OF Fn; cnt: INTEGER; o: Obj; hold: Holder; cmpv: Cmp;"
           " PROCEDURE Id(x: INTEGER): INTEGER; RETURN x END Id;"
           " PROCEDURE Inc1(x: INTEGER): INTEGER; RETURN x + 1 END Inc1;"
           " PROCEDURE Dbl(x: INTEGER): INTEGER; RETURN x * 2 END Dbl;"
           " PROCEDURE Sq(x: INTEGER): INTEGER; RETURN x * x END Sq;"
           " PROCEDURE Tick; BEGIN INC(cnt) END Tick;"
           " PROCEDURE Zero(VAR a: INTEGER); BEGIN a := 0 END Zero;"
           " PROCEDURE Longer(a, b: ARRAY OF CHAR): INTEGER; VAR i, j: INTEGER;"
           " BEGIN i := 0; WHILE (i < LEN(a)) & (a[i] # 0X) DO INC(i) END; j := 0;"
           " WHILE (j < LEN(b)) & (b[j] # 0X) DO INC(j) END; RETURN i - j END Longer;"
           " PROCEDURE Apply(f: Fn; x: INTEGER): INTEGER; RETURN f(x) END Apply;"
           " PROCEDURE Pick(i: INTEGER): Fn; VAR r: Fn; BEGIN IF i = 0 THEN r := Inc1 ELSE r := Sq END; RETURN r END Pick;"
           " PROCEDURE T1(): INTEGER; BEGIN gf := Dbl; RETURN gf(21) END T1;"
           " PROCEDURE T2(): INTEGER; BEGIN tab[0] := Inc1; tab[1] := Dbl; tab[2] := Sq;"
           " RETURN tab[0](5) * 10000 + tab[1](5) * 100 + tab[Id(2)](Id(5)) END T2;"
           " PROCEDURE T3(): INTEGER; RETURN Apply(Sq, 7) + Apply(Inc1, 1) END T3;"
           " PROCEDURE T4(): INTEGER; VAR h: Th; BEGIN cnt := 0; h := Tick; h(); h(); hold.h := Tick; hold.h(); RETURN cnt END T4;"
           " PROCEDURE T5(): INTEGER; VAR x: INTEGER; z: Op; BEGIN x := 9; z := Zero; z(x); RETURN x END T5;"
           " PROCEDURE T6(): INTEGER; VAR r: INTEGER; BEGIN r := 0; gf := NIL; IF gf = NIL THEN r := 1 END;"
           " gf := Dbl; IF gf # NIL THEN r := r + 2 END; IF gf = Dbl THEN r := r + 4 END; IF gf = Sq THEN r := r + 8 END;"
           " RETURN r END T6;"
           " PROCEDURE T7(): INTEGER; BEGIN gf := NIL; RETURN gf(1) END T7;"
           " PROCEDURE T8(): INTEGER; BEGIN NEW(o); o.f := Dbl; o.n := 4; RETURN o.f(o.n) + o.f(Inc1(o.n)) END T8;"
           " PROCEDURE T9(): INTEGER; BEGIN gf := Inc1; RETURN gf(gf(gf(1))) + 3 * gf(2) END T9;"
           " PROCEDURE T10(): INTEGER; VAR f: Fn; BEGIN RETURN f(1) END T10;"
           " PROCEDURE T11(): INTEGER; VAR f: Fn; BEGIN f := Dbl; RETURN Id(1) + f(Id(2)) + Id(3) + f(f(Id(4))) END T11;"
           " PROCEDURE T12(): INTEGER; VAR f: Fn; BEGIN f := Pick(1); RETURN f(6) * 100 + Apply(Pick(0), 7) END T12;"
           " PROCEDURE T13(): INTEGER; BEGIN cmpv := Longer; RETURN cmpv(\"abcd\", \"ab\") * 10 + cmpv(\"x\", \"xyz\") END T13;"
           " PROCEDURE T14(): INTEGER; VAR r: INTEGER; f: Fn; BEGIN f := Dbl; r := 0;"
           " IF (f(3) = 6) & (f # NIL) THEN r := 1 END; IF f(Id(1)) + f(2) = 6 THEN r := r + 2 END; RETURN r END T14;");

    expect("assign and call a procedure variable", src, "T1", 42, 0);
    expect("procedure variables in an array", src, "T2", 6 * 10000 + 10 * 100 + 25, 0);
    expect("a procedure as an argument", src, "T3", 49 + 2, 0);
    expect("parameterless procedure variables, local and in a record", src, "T4", 3, 0);
    expect("a VAR parameter through a procedure variable", src, "T5", 0, 0);
    expect("comparing procedure variables", src, "T6", 1 + 2 + 4, 0);
    expect_trap("calling NIL", src, "T7", 2, 0);
    expect("procedure variable in a record on the heap", src, "T8", 8 + 10, 0);
    expect("nested calls through a variable", src, "T9", 4 + 9, 0);
    expect_trap("calling an unset local", src, "T10", 2, 0);
    expect("live temporaries around calls through a variable", src, "T11", 1 + 4 + 3 + 16, 0);
    expect("a procedure returned by a function", src, "T12", 36 * 100 + 8, 0);
    expect("open array parameters through a variable", src, "T13", 2 * 10 + (1 - 3), 0);
    expect("conditions with procedure variables", src, "T14", 1 + 2, 0);
}

/* ---- things the generator refuses for now ---- */

static void test_unsupported(void)
{
    expect_gen_error("too many parameters",
                     MX("PROCEDURE P(a, b, c, d, e, f, g, h, i: INTEGER); END P;"), "too many parameters");
    expect_gen_error("open array takes two words",
                     MX("PROCEDURE P(a: ARRAY OF INTEGER; b, c, d, e, f, g, h: INTEGER); END P;"),
                     "too many parameters");
    expect_gen_error("frame too large",
                     MX("PROCEDURE P(); VAR big: ARRAY 4100 OF INTEGER; BEGIN big[0] := 1 END P;"),
                     "too large");
    expect_gen_error("missing module", "MODULE M; IMPORT Out; END M.", "not found");
}

static void test_more_addressing(void)
{
    const char *src =
        MX("TYPE P = RECORD x, y: INTEGER; c: CHAR; b: BYTE END;"
           " Wide = RECORD pad: ARRAY 400 OF INTEGER; v, w: INTEGER END;"
           " Row = ARRAY 3 OF BYTE;"
           " VAR recs: ARRAY 5 OF P; rows: ARRAY 4 OF Row; wide: Wide; g: ARRAY 30 OF INTEGER; rr: ARRAY 30 OF P;"
           " big2: ARRAY 6 OF Wide;"
           " PROCEDURE Swap(VAR a, b: INTEGER); VAR t: INTEGER; BEGIN t := a; a := b; b := t END Swap;"
           " PROCEDURE Id(x: INTEGER): INTEGER; RETURN x END Id;"
           " PROCEDURE FieldAddr(VAR r: P): INTEGER; BEGIN r.x := 1; r.y := 2; Swap(r.x, r.y);"
           " RETURN r.x * 10 + r.y END FieldAddr;"
           " PROCEDURE CallFieldAddr(): INTEGER; RETURN FieldAddr(recs[3]) * 100 + recs[3].x END CallFieldAddr;"
           " PROCEDURE WideAddr(VAR r: Wide): INTEGER; BEGIN r.v := 3; r.w := 4; Swap(r.v, r.w);"
           " RETURN r.v * 10 + r.w END WideAddr;"
           " PROCEDURE CallWide(): INTEGER; RETURN WideAddr(wide) END CallWide;"
           " PROCEDURE VarIndex(i: INTEGER): INTEGER; VAR k: INTEGER;"
           " BEGIN FOR k := 0 TO 4 DO recs[k].x := k; recs[k].y := k * 10 END;"
           " RETURN recs[i].x + recs[i].y END VarIndex;"
           " PROCEDURE RowIndex(i, j: INTEGER): INTEGER; VAR a, b: INTEGER;"
           " BEGIN FOR a := 0 TO 3 DO FOR b := 0 TO 2 DO rows[a, b] := a * 3 + b END END;"
           " RETURN rows[i, j] END RowIndex;"
           " PROCEDURE DeepOpen(VAR a: ARRAY OF INTEGER; x: INTEGER): INTEGER;"
           " BEGIN a[1 + (2 + (3 + (4 + (5 + (6 + x)))))] := 77; RETURN a[21 + x] + a[1 + (2 + (3 + (4 + (5 + (6 + x)))))] END DeepOpen;"
           " PROCEDURE CallDeep(x: INTEGER): INTEGER; BEGIN RETURN DeepOpen(g, x) END CallDeep;"
           " PROCEDURE DeepField(VAR r: Wide; x: INTEGER): INTEGER;"
           " BEGIN r.pad[1 + (2 + (3 + (4 + (5 + (6 + x)))))] := 5; RETURN r.pad[21 + x] END DeepField;"
           " PROCEDURE CallDeepField(x: INTEGER): INTEGER; RETURN DeepField(wide, x) END CallDeepField;"
           " PROCEDURE Fill(VAR a: ARRAY OF INTEGER; v: INTEGER); VAR i: INTEGER;"
           " BEGIN FOR i := 0 TO LEN(a) - 1 DO a[i] := v + i END END Fill;"
           " PROCEDURE FillArg(): INTEGER; VAR h: ARRAY 4 OF INTEGER; i, s: INTEGER;"
           " BEGIN Fill(h, Id(10)); s := 0; FOR i := 0 TO 3 DO s := s + h[i] END; RETURN s END FillArg;"
           " PROCEDURE RecDeep(x: INTEGER): INTEGER;"
           " BEGIN rr[0].x := 11; rr[0].y := 22;"
           " rr[1 + (2 + (3 + (4 + (5 + (6 + x)))))] := rr[0]; RETURN rr[x + 21].y END RecDeep;"
           " PROCEDURE BigIndex(i: INTEGER): INTEGER;"
           " BEGIN big2[i].v := 9; big2[i].pad[399] := 8; RETURN big2[i].v + big2[i].pad[399] END BigIndex;");

    expect("field address through VAR", src, "CallFieldAddr", 2100 + 2, 0);
    expect("far field address through VAR", src, "CallWide", 43, 0);
    expect("index with record stride", src, "VarIndex", 33, 1, (int64_t)3);
    expect_trap("record stride index range", src, "VarIndex", 1, 1, (int64_t)5);
    expect("index with stride 3", src, "RowIndex", 3 * 3 + 2, 2, (int64_t)3, (int64_t)2);
    expect("index with stride 3, middle", src, "RowIndex", 1 * 3 + 1, 2, (int64_t)1, (int64_t)1);
    expect_trap("stride 3 inner range", src, "RowIndex", 1, 2, (int64_t)1, (int64_t)3);
    expect("deep index on open array", src, "CallDeep", 154, 1, (int64_t)0);
    expect_trap("deep index on open array, range", src, "CallDeep", 1, 1, (int64_t)0 + 0 + 0 + 0 + 100);
    expect("deep index on VAR record field", src, "CallDeepField", 5, 1, (int64_t)2);
    expect("open array and call arguments", src, "FillArg", 10 + 11 + 12 + 13, 0);
    expect("deep record destination", src, "RecDeep", 22, 1, (int64_t)0);
    expect("array of big records", src, "BigIndex", 17, 1, (int64_t)5);
}

static void test_open_positions(void)
{
    const char *src =
        MX("VAR g, h: ARRAY 4 OF INTEGER; big: ARRAY 5000 OF INTEGER;"
           " PROCEDURE Fill(VAR a: ARRAY OF INTEGER; v: INTEGER); VAR i: INTEGER;"
           " BEGIN FOR i := 0 TO LEN(a) - 1 DO a[i] := v + i END END Fill;"
           " PROCEDURE Second(k: INTEGER; VAR a: ARRAY OF INTEGER): INTEGER;"
           " BEGIN a[k] := 40 + k; RETURN a[k] * 100 + LEN(a) END Second;"
           " PROCEDURE SecondVal(k: INTEGER; a: ARRAY OF INTEGER): INTEGER;"
           " BEGIN a[0] := 99; RETURN a[k] * 100 + LEN(a) END SecondVal;"
           " PROCEDURE Two(VAR a: ARRAY OF INTEGER; VAR b: ARRAY OF INTEGER): INTEGER;"
           " BEGIN RETURN LEN(a) * 1000 + LEN(b) * 100 + a[1] * 10 + b[2] END Two;"
           " PROCEDURE TwoVal(a: ARRAY OF INTEGER; b: ARRAY OF INTEGER): INTEGER;"
           " BEGIN a[1] := 7; b[2] := 8; RETURN LEN(a) * 1000 + LEN(b) * 100 + a[1] * 10 + b[2] END TwoVal;"
           " PROCEDURE Mixed(x: INTEGER; a: ARRAY OF INTEGER; y: INTEGER; VAR b: ARRAY OF INTEGER; z: INTEGER): INTEGER;"
           " BEGIN RETURN x + y * 10 + z * 100 + LEN(a) * 1000 + LEN(b) * 10000 + a[3] * 100000 + b[1] * 1000000 END Mixed;"
           " PROCEDURE Outer(a: ARRAY OF INTEGER; n: INTEGER): INTEGER;"
           "  PROCEDURE Inner(): INTEGER; BEGIN RETURN LEN(a) * 10 + a[n] END Inner;"
           " BEGIN RETURN Inner() END Outer;"
           " PROCEDURE Sink(a: ARRAY OF INTEGER): INTEGER; RETURN LEN(a) END Sink;"
           " PROCEDURE CallSecond(): INTEGER; BEGIN Fill(g, 1); RETURN Second(2, g) * 10 + g[2] - 40 END CallSecond;"
           " PROCEDURE CallSecondVal(): INTEGER; BEGIN Fill(g, 1); RETURN SecondVal(2, g) * 10 + g[0] END CallSecondVal;"
           " PROCEDURE CallTwo(): INTEGER; BEGIN Fill(g, 1); Fill(h, 5); RETURN Two(g, h) END CallTwo;"
           " PROCEDURE CallTwoVal(): INTEGER; BEGIN Fill(g, 1); Fill(h, 5); RETURN TwoVal(g, h) * 10 + g[1] END CallTwoVal;"
           " PROCEDURE CallMixed(): INTEGER; BEGIN Fill(g, 1); Fill(h, 5); RETURN Mixed(1, g, 2, h, 3) END CallMixed;"
           " PROCEDURE CallOuter(): INTEGER; BEGIN Fill(g, 10); RETURN Outer(g, 3) END CallOuter;"
           " PROCEDURE CallBig(): INTEGER; RETURN Sink(big) END CallBig;"
           " PROCEDURE CallSmall(): INTEGER; RETURN Sink(g) END CallSmall;");

    expect("open array VAR in second position", src, "CallSecond", 42042, 0);
    expect("open array value in second position", src, "CallSecondVal", 3041, 0);
    expect("two VAR open arrays", src, "CallTwo", 4000 + 400 + 20 + 7, 0);
    expect("two value open arrays", src, "CallTwoVal", (4000 + 400 + 70 + 8) * 10 + 2, 0);
    expect("mixed open arrays", src, "CallMixed", 1 + 20 + 300 + 4000 + 40000 + 400000 + 6000000, 0);
    expect("outer open array from nested procedure", src, "CallOuter", 40 + 13, 0);
    expect("small value open array", src, "CallSmall", 4, 0);
    expect_trap("large value open array", src, "CallBig", 7, 0);

}

static struct ob_unit lib_unit;
static struct ob_obj *lib_obj;

static struct ob_obj *find_lib(void *ctx, const char *name)
{
    struct ob_error err;

    (void)ctx;
    if (strcmp(name, "Lib") != 0) {
        return NULL;
    }
    if (lib_obj == NULL) {
        if (ob_parse("MODULE Lib; VAR v*: INTEGER; PROCEDURE F*(x: INTEGER): INTEGER; RETURN x END F; END Lib.",
                     &lib_unit, &err) != 0 ||
            ob_check(&lib_unit, NULL, NULL, &err) != 0) {
            printf("BROKEN LIBRARY\n");
            exit(2);
        }
        lib_obj = lib_unit.module->obj;
    }
    return lib_obj;
}

static void test_limits(void)
{
    struct prog p;
    struct ob_unit u;
    struct ob_code c;
    struct ob_error err;
    char *huge;
    size_t n = 0, cap = 800000;

    expect_gen_error("module variables too large",
                     MX("VAR big: ARRAY 200000000 OF INTEGER;"), "too large");

    /* an import: the module body of Lib is run first, and F is called through a slot */
    check(ob_parse("MODULE M; IMPORT Lib; VAR x: INTEGER; BEGIN x := Lib.F(1) END M.", &u, &err) == 0 &&
          ob_check(&u, find_lib, NULL, &err) == 0, "import program checks");
    check(ob_gen(&u, &c, &err) == 0 && c.nimports == 2, "imports are accepted: %s", err.msg);
    if (c.nimports == 2) {
        check(strcmp(c.imports[0].lib, "Lib") == 0 && strcmp(c.imports[0].name, "$init") == 0, "$init first");
        check(strcmp(c.imports[1].name, "F") == 0 && strcmp(c.imports[1].sig, "Lib.F(INTEGER):INTEGER") == 0,
              "F with its signature");
        check(c.imports[1].slot == c.imports[0].slot + 8 && c.data_size >= c.imports[1].slot + 8, "slots");
    }
    ob_code_free(&c);
    ob_unit_free(&u);

    /* a branch that has to jump more than 1 MiB */
    huge = malloc(cap);
    n += (size_t)snprintf(huge, cap, "MODULE M; VAR x: INTEGER; b: BOOLEAN; BEGIN IF b THEN ");
    for (int i = 0; i < 60000; i++) {
        n += (size_t)snprintf(huge + n, cap - n, "x := x + 1; ");
    }
    snprintf(huge + n, cap - n, "END END M.");
    check(ob_parse(huge, &u, &err) == 0 && ob_check(&u, NULL, NULL, &err) == 0, "huge program checks");
    check(ob_gen(&u, &c, &err) != 0 && strstr(err.msg, "too large") != NULL, "huge program: %s", err.msg);
    ob_unit_free(&u);
    free(huge);

    /* the data block too far away to reach */
    if (build(&p, MX("VAR x: INTEGER; PROCEDURE F(): INTEGER; BEGIN x := 1; RETURN x END F;"), 0)) {
        check(ob_code_link(&p.code, (uint64_t)1 << 40) == -1, "linking out of reach is refused");
        check(ob_code_link(&p.code, (uint64_t)1 << 30) == 0, "linking 1 GiB away works");
        unbuild(&p);
    }
}

/* ---- REAL ---- */

static int64_t bits(double d)
{
    int64_t v;

    memcpy(&v, &d, sizeof v);
    return v;
}

static double dbl(int64_t v)
{
    double d;

    memcpy(&d, &v, sizeof d);
    return d;
}

/* Same value: identical bits, or both NaN (the simulator makes the canonical NaN). */
static int same_real(int64_t got, double want)
{
    double d = dbl(got);

    if (want != want) {
        return d != d;
    }
    return got == bits(want);
}

/* Run proc with REAL arguments (given as doubles) and expect a REAL result. */
static void expect_real(const char *what, const char *src, const char *proc, double want, int n, ...)
{
    struct prog p;
    int64_t args[8];
    va_list ap;
    struct res r;

    va_start(ap, n);
    for (int i = 0; i < n; i++) {
        args[i] = bits(va_arg(ap, double));
    }
    va_end(ap);
    if (!build(&p, src, 0)) {
        check(0, "%s: did not compile", what);
        return;
    }
    r = init(&p);
    check(r.kind == R_RETURNED, "%s: module body ended with kind %d", what, r.kind);
    r = call(&p, proc, n, args);
    check(r.kind == R_RETURNED && same_real(r.v, want), "%s: kind %d, got %.17g, want %.17g", what,
          r.kind, dbl(r.v), want);
    unbuild(&p);
}

/* Reference arithmetic: volatile, so that the host never fuses a multiply and an add. */
static double r_add(double a, double b) { volatile double r = a + b; return r; }
static double r_sub(double a, double b) { volatile double r = a - b; return r; }
static double r_mul(double a, double b) { volatile double r = a * b; return r; }
static double r_div(double a, double b) { volatile double r = a / b; return r; }

static const double reals[] = {
    0.0, -0.0, 1.0, -1.0, 0.5, 1.5, -2.5, 3.0, 10.0, 1e10, -1e10, 1e300, -1e300, 1e-300,
    4.9406564584124654e-324, 2.2250738585072014e-308, 1.7976931348623157e308, 0.1, 0.2, 0.3,
    123456.789, -0.000123, 9007199254740993.0, 4503599627370496.5, 2147483648.0, 1.0 / 3.0,
};
#define NREALS ((int)(sizeof reals / sizeof reals[0]))

#define TRAP_RANGE_CODE 8

static void test_real_directed(void)
{
    double inf = 1.0 / r_sub(1.0, 1.0), nan = r_sub(inf, inf);

    expect_real("literal", MX("PROCEDURE F(): REAL; RETURN 1.5 END F;"), "F", 1.5, 0);
    expect_real("negative literal", MX("PROCEDURE F(): REAL; RETURN -2.25E+3 END F;"), "F", -2250.0, 0);
    expect_real("const expression", MX("CONST c = 1.5 * 4.0 - 0.25; PROCEDURE F(): REAL; RETURN c END F;"), "F",
                5.75, 0);
    expect_real("add", MX("PROCEDURE F(a, b: REAL): REAL; RETURN a + b END F;"), "F", 0.1 + 0.2, 2, 0.1, 0.2);
    expect_real("sub", MX("PROCEDURE F(a, b: REAL): REAL; RETURN a - b END F;"), "F", 1.0 - 0.9, 2, 1.0, 0.9);
    expect_real("mul", MX("PROCEDURE F(a, b: REAL): REAL; RETURN a * b END F;"), "F", 1.1 * 1.1, 2, 1.1, 1.1);
    expect_real("div", MX("PROCEDURE F(a, b: REAL): REAL; RETURN a / b END F;"), "F", 1.0 / 3.0, 2, 1.0, 3.0);
    expect_real("div by zero is inf", MX("PROCEDURE F(a, b: REAL): REAL; RETURN a / b END F;"), "F", inf, 2,
                1.0, 0.0);
    expect_real("0/0 is NaN", MX("PROCEDURE F(a, b: REAL): REAL; RETURN a / b END F;"), "F", nan, 2, 0.0, 0.0);
    expect_real("overflow is inf", MX("PROCEDURE F(a: REAL): REAL; RETURN a * a END F;"), "F", inf, 1, 1e200);
    expect_real("negate", MX("PROCEDURE F(a: REAL): REAL; RETURN -a END F;"), "F", -3.5, 1, 3.5);
    expect_real("negate zero", MX("PROCEDURE F(a: REAL): REAL; RETURN -a END F;"), "F", -0.0, 1, 0.0);
    expect_real("unary plus", MX("PROCEDURE F(a: REAL): REAL; RETURN +a END F;"), "F", 3.5, 1, 3.5);
    expect_real("ABS", MX("PROCEDURE F(a: REAL): REAL; RETURN ABS(a) END F;"), "F", 7.25, 1, -7.25);
    expect_real("ABS of -0", MX("PROCEDURE F(a: REAL): REAL; RETURN ABS(a) END F;"), "F", 0.0, 1, -0.0);
    expect_real("FLT of a constant", MX("PROCEDURE F(a: REAL): REAL; RETURN FLT(7) + a END F;"), "F", 7.5, 1, 0.5);
    expect_real("FLT of a variable", MX("PROCEDURE F(a: REAL): REAL; VAR i: INTEGER; BEGIN i := -12345; RETURN FLT(i) * a END F;"),
                "F", -12345.0, 1, 1.0);
    expect("FLT then FLOOR", MX("PROCEDURE F(i: INTEGER): INTEGER; RETURN FLOOR(FLT(i)) END F;"), "F", -77, 1,
           (int64_t)-77);
    expect("FLT of a large integer",
           MX("PROCEDURE F(i: INTEGER): INTEGER; RETURN FLOOR(FLT(i)) END F;"), "F", 9007199254740992LL, 1,
           (int64_t)9007199254740993LL);
    expect("FLOOR rounds down",
           MX("PROCEDURE F(a: REAL): INTEGER; RETURN FLOOR(a) END F;"), "F", -3, 1, bits(-2.5));
    expect("FLOOR of a positive", MX("PROCEDURE F(a: REAL): INTEGER; RETURN FLOOR(a) END F;"), "F", 2, 1,
           bits(2.999));
    expect("FLOOR of -0.0", MX("PROCEDURE F(a: REAL): INTEGER; RETURN FLOOR(a) END F;"), "F", 0, 1, bits(-0.0));
    expect("FLOOR of the largest INTEGER-sized value",
           MX("PROCEDURE F(a: REAL): INTEGER; RETURN FLOOR(a) END F;"), "F", INT64_MIN, 1, bits(-9223372036854775808.0));
    expect("FLOOR just below 2^63",
           MX("PROCEDURE F(a: REAL): INTEGER; RETURN FLOOR(a) END F;"), "F", 9223372036854774784LL, 1,
           bits(9223372036854774784.0));
    expect_trap("FLOOR of 2^63", MX("PROCEDURE F(a: REAL): INTEGER; RETURN FLOOR(a) END F;"), "F", TRAP_RANGE_CODE, 1,
                bits(9223372036854775808.0));
    expect_trap("FLOOR below -2^63", MX("PROCEDURE F(a: REAL): INTEGER; RETURN FLOOR(a) END F;"), "F",
                TRAP_RANGE_CODE, 1, bits(-1e19));
    expect_trap("FLOOR of inf", MX("PROCEDURE F(a: REAL): INTEGER; RETURN FLOOR(a) END F;"), "F", TRAP_RANGE_CODE, 1,
                bits(inf));
    expect_trap("FLOOR of NaN", MX("PROCEDURE F(a: REAL): INTEGER; RETURN FLOOR(a) END F;"), "F", TRAP_RANGE_CODE, 1,
                bits(nan));
    /* a flag left over from earlier arithmetic must not cause a trap */
    expect("FLOOR after an inexact and an invalid operation",
           MX("PROCEDURE F(a: REAL): INTEGER; VAR x: REAL; BEGIN x := a / a; x := a * 0.1 RETURN FLOOR(a) END F;"),
           "F", 0, 1, bits(0.0));
}

/* One comparison with every pair of interesting values, against C. */
static void test_real_compare(void)
{
    static const char *ops[6] = {"=", "#", "<", "<=", ">", ">="};
    double inf = 1.0 / r_sub(1.0, 1.0), nan = r_sub(inf, inf);
    double vals[NREALS + 3];
    int nv = 0;

    for (int i = 0; i < NREALS; i++) {
        vals[nv++] = reals[i];
    }
    vals[nv++] = inf;
    vals[nv++] = -inf;
    vals[nv++] = nan;
    for (int o = 0; o < 6; o++) {
        char src[1024];
        struct prog p;

        /* the same relation as a value, as an IF condition, negated, and in a loop condition */
        snprintf(src, sizeof src,
                 "MODULE M;"
                 " PROCEDURE V(a, b: REAL): INTEGER; VAR t: BOOLEAN; k: INTEGER; BEGIN t := a %s b; k := 0; IF t THEN k := 1 END; RETURN k END V;"
                 " PROCEDURE C(a, b: REAL): INTEGER; VAR k: INTEGER; BEGIN IF a %s b THEN k := 1 ELSE k := 0 END; RETURN k END C;"
                 " PROCEDURE N(a, b: REAL): INTEGER; VAR k: INTEGER; BEGIN IF ~(a %s b) THEN k := 1 ELSE k := 0 END; RETURN k END N;"
                 " PROCEDURE W(a, b: REAL): INTEGER; VAR k: INTEGER; BEGIN k := 0;"
                 " WHILE (a %s b) & (k < 1) DO INC(k) END; RETURN k END W;"
                 " PROCEDURE R(a, b: REAL): INTEGER; VAR k: INTEGER; BEGIN k := 0;"
                 " REPEAT INC(k) UNTIL ~(a %s b) OR (k > 2); RETURN k END R;"
                 " PROCEDURE O(a, b: REAL): INTEGER; VAR k: INTEGER; BEGIN k := 0; IF (a %s b) OR (b %s a) THEN k := 1 END; RETURN k END O;"
                 " END M.",
                 ops[o], ops[o], ops[o], ops[o], ops[o], ops[o], ops[o]);
        if (!build(&p, src, 0)) {
            check(0, "compare %s: did not compile", ops[o]);
            continue;
        }
        (void)init(&p);
        for (int i = 0; i < nv; i++) {
            for (int j = 0; j < nv; j++) {
                double a = vals[i], b = vals[j];
                int64_t args[2] = {bits(a), bits(b)};
                int want = o == 0 ? a == b : o == 1 ? a != b : o == 2 ? a < b : o == 3 ? a <= b : o == 4 ? a > b : a >= b;
                int want_o = o == 0 ? (a == b || b == a) : o == 1 ? (a != b || b != a) : o == 2 ? (a < b || b < a)
                           : o == 3 ? (a <= b || b <= a) : o == 4 ? (a > b || b > a) : (a >= b || b >= a);
                struct res r;

                r = call(&p, "V", 2, args);
                check(r.kind == R_RETURNED && r.v == want, "value %g %s %g: got %lld want %d", a, ops[o], b,
                      (long long)r.v, want);
                r = call(&p, "C", 2, args);
                check(r.kind == R_RETURNED && r.v == want, "if %g %s %g: got %lld want %d", a, ops[o], b,
                      (long long)r.v, want);
                r = call(&p, "N", 2, args);
                check(r.kind == R_RETURNED && r.v == !want, "if not %g %s %g: got %lld want %d", a, ops[o], b,
                      (long long)r.v, !want);
                r = call(&p, "W", 2, args);
                check(r.kind == R_RETURNED && r.v == want, "while %g %s %g: got %lld want %d", a, ops[o], b,
                      (long long)r.v, want);
                r = call(&p, "R", 2, args);
                check(r.kind == R_RETURNED && r.v == (want ? 3 : 1), "repeat %g %s %g: got %lld want %d", a,
                      ops[o], b, (long long)r.v, want ? 3 : 1);
                r = call(&p, "O", 2, args);
                check(r.kind == R_RETURNED && r.v == want_o, "or %g %s %g: got %lld want %d", a, ops[o], b,
                      (long long)r.v, want_o);
            }
        }
        unbuild(&p);
    }
    /* a constant compared with a variable, and two constants */
    expect("constant on the right", MX("PROCEDURE F(a: REAL): INTEGER; VAR k: INTEGER; BEGIN k := 0; IF a < 2.5 THEN k := 1 END; RETURN k END F;"),
           "F", 1, 1, bits(2.0));
    expect("constant on the left", MX("PROCEDURE F(a: REAL): INTEGER; VAR k: INTEGER; BEGIN k := 0; IF 2.5 < a THEN k := 1 END; RETURN k END F;"),
           "F", 0, 1, bits(2.0));
}

/* REAL in variables, parameters, records, arrays, and across calls. */
static void test_real_storage(void)
{
    expect_real("module variable",
                MX("VAR g: REAL; PROCEDURE F(a: REAL): REAL; BEGIN g := a * 2.0; RETURN g + 1.0 END F;"), "F", 8.0, 1, 3.5);
    expect_real("local variable",
                MX("PROCEDURE F(a: REAL): REAL; VAR t, u: REAL; BEGIN t := a; u := t * t; RETURN u - t END F;"), "F",
                6.0, 1, 3.0);
    expect_real("VAR parameter",
                MX("PROCEDURE Dbl(VAR x: REAL); BEGIN x := x + x END Dbl;"
                   " PROCEDURE F(a: REAL): REAL; VAR t: REAL; BEGIN t := a; Dbl(t); Dbl(t); RETURN t END F;"),
                "F", 10.0, 1, 2.5);
    expect_real("function result used as an argument",
                MX("PROCEDURE Sq(x: REAL): REAL; RETURN x * x END Sq;"
                   " PROCEDURE F(a: REAL): REAL; RETURN Sq(Sq(a) + 1.0) END F;"),
                "F", 100.0, 1, 3.0);
    expect_real("mixed INTEGER and REAL parameters",
                MX("PROCEDURE G(i: INTEGER; x: REAL; j: INTEGER; y: REAL): REAL; RETURN FLT(i * j) * x + y END G;"
                   " PROCEDURE F(a: REAL): REAL; RETURN G(3, a, 4, 0.5) END F;"),
                "F", 24.5, 1, 2.0);
    expect_real("record field",
                MX("TYPE R = RECORD n: INTEGER; x, y: REAL; c: CHAR END;"
                   " PROCEDURE F(a: REAL): REAL; VAR r: R; BEGIN r.n := 2; r.x := a; r.y := a * 3.0; r.c := \"q\";"
                   " RETURN r.x + r.y + FLT(r.n) END F;"),
                "F", 10.0, 1, 2.0);
    expect_real("array element",
                MX("VAR v: ARRAY 5 OF REAL;"
                   " PROCEDURE F(a: REAL): REAL; VAR i: INTEGER; s: REAL; BEGIN"
                   " FOR i := 0 TO 4 DO v[i] := a * FLT(i) END;"
                   " s := 0.0; FOR i := 0 TO 4 DO s := s + v[i] END; RETURN s END F;"),
                "F", 15.0, 1, 1.5);
    expect_real("open array of REAL",
                MX("PROCEDURE Sum(VAR a: ARRAY OF REAL): REAL; VAR i: INTEGER; s: REAL; BEGIN"
                   " s := 0.0; FOR i := 0 TO LEN(a) - 1 DO s := s + a[i] END; RETURN s END Sum;"
                   " PROCEDURE F(a: REAL): REAL; VAR v: ARRAY 4 OF REAL; BEGIN"
                   " v[0] := a; v[1] := a + 1.0; v[2] := a + 2.0; v[3] := a + 3.0; RETURN Sum(v) END F;"),
                "F", 14.0, 1, 2.0);
    expect_real("array value parameter and copy",
                MX("TYPE V = ARRAY 3 OF REAL;"
                   " PROCEDURE Bump(a: V): REAL; BEGIN a[0] := a[0] + 100.0; RETURN a[0] + a[1] + a[2] END Bump;"
                   " PROCEDURE F(x: REAL): REAL; VAR v, w: V; BEGIN v[0] := x; v[1] := 2.0; v[2] := 3.0;"
                   " w := v; w[1] := 0.0; RETURN Bump(v) + v[0] + w[1] END F;"),
                "F", 106.0 + 1.0, 1, 1.0);
    expect_real("pointer to a record with a REAL",
                MX("TYPE P = POINTER TO N; N = RECORD x: REAL; next: P END;"
                   " PROCEDURE F(a: REAL): REAL; VAR p, q: P; BEGIN NEW(p); NEW(q); p.x := a; q.x := a * 2.0; p.next := q;"
                   " RETURN p.x + p.next.x END F;"),
                "F", 6.0, 1, 2.0);
    expect_real("global initial value is zero",
                MX("VAR g: REAL; PROCEDURE F(): REAL; RETURN g END F;"), "F", 0.0, 0);
    expect_real("REAL beside an INTEGER in the data block",
                MX("VAR i: INTEGER; x: REAL; j: INTEGER;"
                   " PROCEDURE F(a: REAL): REAL; BEGIN i := 7; x := a; j := 9; RETURN x + FLT(i + j) END F;"),
                "F", 18.5, 1, 2.5);
    /* more live values than registers: spilling, and across a call */
    expect_real("deep expression",
                MX("PROCEDURE F(a, b, c, d: REAL): REAL;"
                   " RETURN a * (b + (c * (d - (a / (b * (c + (d * (a - b)))))))) END F;"),
                "F",
                r_mul(1.5, r_add(2.5, r_mul(3.5, r_sub(4.5, r_div(1.5, r_mul(2.5, r_add(3.5, r_mul(4.5, r_sub(1.5, 2.5))))))))),
                4, 1.5, 2.5, 3.5, 4.5);
    expect_real("expression around a call",
                MX("PROCEDURE Id(x: REAL): REAL; RETURN x END Id;"
                   " PROCEDURE F(a, b: REAL): REAL; RETURN a * (b + Id(a - (b * (a + Id(b))))) END F;"),
                "F", r_mul(2.0, r_add(3.0, r_sub(2.0, r_mul(3.0, r_add(2.0, 3.0))))), 2, 2.0, 3.0);
}

static void test_real_pack(void)
{
    static const double vs[] = {1.0, -1.0, 0.5, 3.0, 1e10, 1e-10, 123.456, 1e300, 1e-300,
                                4.9406564584124654e-324, 2.2250738585072014e-308, 2.2250738585072009e-308,
                                1.7976931348623157e308, 0.0, -0.0, 6.5, -77.125};
    static const int ns[] = {0, 1, -1, 5, -5, 52, -52, 100, -100, 1000, -1000, 1023, -1022, -1074, 2000, -2000,
                             3000, -3000, 100000, -100000};
    double inf = 1.0 / r_sub(1.0, 1.0), nan = r_sub(inf, inf);
    struct prog p;
    const char *src =
        MX("VAR x: REAL; k: INTEGER;"
           " PROCEDURE Pack(a: REAL; n: INTEGER): REAL; BEGIN x := a; PACK(x, n); RETURN x END Pack;"
           " PROCEDURE Unx(a: REAL): REAL; BEGIN x := a; UNPK(x, k); RETURN x END Unx;"
           " PROCEDURE Unk(a: REAL): INTEGER; BEGIN x := a; UNPK(x, k); RETURN k END Unk;"
           " PROCEDURE Again(a: REAL): REAL; BEGIN x := a; UNPK(x, k); PACK(x, k); RETURN x END Again;"
           " PROCEDURE Elem(n: INTEGER): REAL; VAR v: ARRAY 3 OF REAL; e: ARRAY 3 OF INTEGER; BEGIN"
           " v[1] := 12.0; UNPK(v[1], e[2]); PACK(v[1], e[2] + n); RETURN v[1] + FLT(e[2]) END Elem;");

    if (!build(&p, src, 0)) {
        check(0, "pack: did not compile");
        return;
    }
    (void)init(&p);
    for (int i = 0; i < (int)(sizeof vs / sizeof vs[0]); i++) {
        for (int j = 0; j < (int)(sizeof ns / sizeof ns[0]); j++) {
            double a = vs[i];
            int64_t args[2] = {bits(a), ns[j]};
            struct res r = call(&p, "Pack", 2, args);
            double want = ldexp(a, ns[j]);

            /* the result may differ from ldexp in the last bit only where it is subnormal */
            if (r.kind == R_RETURNED && !same_real(r.v, want) && fabs(want) < 2.2250738585072014e-308 &&
                fabs(dbl(r.v) - want) <= 4.9406564584124654e-324) {
                checks++;
            } else {
                check(r.kind == R_RETURNED && same_real(r.v, want), "PACK(%.17g, %d): got %.17g want %.17g", a,
                      ns[j], dbl(r.v), want);
            }
        }
        {
            double a = vs[i];
            int64_t args[1] = {bits(a)};
            struct res rx = call(&p, "Unx", 1, args), rk = call(&p, "Unk", 1, args), ra = call(&p, "Again", 1, args);
            int e;
            double m = frexp(a, &e);
            double want_x = a == 0.0 ? a : m * 2.0;
            int want_k = a == 0.0 ? 0 : e - 1;

            check(rx.kind == R_RETURNED && same_real(rx.v, want_x), "UNPK(%.17g) x: got %.17g want %.17g", a,
                  dbl(rx.v), want_x);
            check(rk.kind == R_RETURNED && rk.v == want_k, "UNPK(%.17g) n: got %lld want %d", a, (long long)rk.v,
                  want_k);
            check(ra.kind == R_RETURNED && same_real(ra.v, a), "UNPK then PACK of %.17g: got %.17g", a, dbl(ra.v));
        }
    }
    {
        int64_t args[2] = {bits(inf), 0};
        struct res r = call(&p, "Unk", 1, args);

        check(r.kind == R_RETURNED && r.v == 0, "UNPK inf n");
        r = call(&p, "Unx", 1, args);
        check(r.kind == R_RETURNED && same_real(r.v, inf), "UNPK inf x");
        args[0] = bits(nan);
        r = call(&p, "Unk", 1, args);
        check(r.kind == R_RETURNED && r.v == 0, "UNPK NaN n");
        r = call(&p, "Unx", 1, args);
        check(r.kind == R_RETURNED && same_real(r.v, nan), "UNPK NaN x");
        args[0] = bits(inf);
        args[1] = 5;
        r = call(&p, "Pack", 2, args);
        check(r.kind == R_RETURNED && same_real(r.v, inf), "PACK inf");
        args[0] = bits(nan);
        r = call(&p, "Pack", 2, args);
        check(r.kind == R_RETURNED && same_real(r.v, nan), "PACK NaN");
        args[0] = 3;
        r = call(&p, "Elem", 1, args);
        check(r.kind == R_RETURNED && same_real(r.v, 12.0 * 8.0 + 3.0), "PACK and UNPK on elements: got %.17g",
              dbl(r.v));
    }
    unbuild(&p);
}

/* ---- random REAL expressions against a C reference ---- */

enum { RE_CONST, RE_VAR, RE_NEG, RE_ABS, RE_ADD, RE_SUB, RE_MUL, RE_DIV, RE_FLT, RE_NKINDS };

struct rex {
    int kind, var;
    double c;
    struct rex *a, *b;
};

static struct rex rexs[4096];
static int nrex;

static struct rex *rmk(int kind, struct rex *a, struct rex *b)
{
    struct rex *e = &rexs[nrex++];

    memset(e, 0, sizeof *e);
    e->kind = kind;
    e->a = a;
    e->b = b;
    return e;
}

static struct rex *rgen(int depth)
{
    struct rex *e;
    int k;

    if (depth <= 0 || rndn(10) < 2) {
        if (rndn(4) == 0) {
            e = rmk(RE_CONST, NULL, NULL);
            e->c = (double)((int)(rnd() % 20001) - 10000) / 64.0;
            return e;
        }
        e = rmk(RE_VAR, NULL, NULL);
        e->var = rndn(4);
        return e;
    }
    k = rndn(9) + 2 > RE_FLT ? RE_ADD + rndn(4) : 2 + rndn(RE_FLT - 1);
    if (k == RE_NEG || k == RE_ABS || k == RE_FLT) {
        return rmk(k, rgen(depth - 1), NULL);
    }
    return rmk(k, rgen(depth - 1), rgen(depth - 1));
}

static double reval(const struct rex *e, const double *v)
{
    switch (e->kind) {
    case RE_CONST: return e->c;
    case RE_VAR: return v[e->var];
    case RE_NEG: return -reval(e->a, v);
    case RE_ABS: return fabs(reval(e->a, v));
    case RE_ADD: { double x = reval(e->a, v); return r_add(x, reval(e->b, v)); }
    case RE_SUB: { double x = reval(e->a, v); return r_sub(x, reval(e->b, v)); }
    case RE_MUL: { double x = reval(e->a, v); return r_mul(x, reval(e->b, v)); }
    case RE_DIV: { double x = reval(e->a, v); return r_div(x, reval(e->b, v)); }
    default: { /* FLT(FLOOR(x)) for x in range, else x itself */
        double x = reval(e->a, v);

        return x >= -9.0e18 && x <= 9.0e18 ? (double)(int64_t)floor(x) : x;
    }
    }
}

static void rtext(const struct rex *e, char *out, size_t cap)
{
    char a[2048], b[2048];

    switch (e->kind) {
    case RE_CONST:
        snprintf(out, cap, "(%s%.17E)", e->c < 0 ? "-" : "", fabs(e->c));
        break;
    case RE_VAR: snprintf(out, cap, "%c", 'a' + e->var); break;
    case RE_NEG: rtext(e->a, a, sizeof a); snprintf(out, cap, "(-%s)", a); break;
    case RE_ABS: rtext(e->a, a, sizeof a); snprintf(out, cap, "ABS(%s)", a); break;
    case RE_FLT:
        rtext(e->a, a, sizeof a);
        snprintf(out, cap, "Fl(%s)", a);
        break;
    default:
        rtext(e->a, a, sizeof a);
        rtext(e->b, b, sizeof b);
        snprintf(out, cap, "(%s %c %s)", a, e->kind == RE_ADD ? '+' : e->kind == RE_SUB ? '-' : e->kind == RE_MUL ? '*' : '/', b);
        break;
    }
}

static void test_real_fuzz(int rounds)
{
    int built = 0;

    for (int t = 0; t < rounds; t++) {
        struct rex *e;
        char text[8192], src[9000];
        struct prog p;
        double v[4];
        int64_t args[4];
        struct res r;

        nrex = 0;
        e = rgen(2 + rndn(6));
        rtext(e, text, sizeof text);
        snprintf(src, sizeof src,
                 "MODULE M;"
                 " PROCEDURE Fl(x: REAL): REAL; BEGIN IF (x >= -9.0E+18) & (x <= 9.0E+18) THEN x := FLT(FLOOR(x)) END; RETURN x END Fl;"
                 " PROCEDURE F(a, b, c, d: REAL): REAL; RETURN %s END F; END M.",
                 text);
        if (!build(&p, src, 1)) { /* a constant divisor of zero or an overflowing constant: no program */
            continue;
        }
        built++;
        (void)init(&p);
        for (int k = 0; k < 6; k++) {
            for (int i = 0; i < 4; i++) {
                v[i] = rndn(4) == 0 ? reals[rndn(NREALS)] : (double)((int)(rnd() % 2001) - 1000) / 8.0;
                args[i] = bits(v[i]);
            }
            r = call(&p, "F", 4, args);
            check(r.kind == R_RETURNED && same_real(r.v, reval(e, v)), "random REAL %s with %g %g %g %g: got %.17g want %.17g",
                  text, v[0], v[1], v[2], v[3], dbl(r.v), reval(e, v));
        }
        unbuild(&p);
    }
    check(built > rounds / 2, "random REAL: only %d of %d programs compiled", built, rounds);
}

static void test_real(void)
{
    test_real_directed();
    test_real_compare();
    test_real_storage();
    test_real_pack();
    test_real_fuzz(1200);
}

int main(void)
{
    test_constants();
    test_expression_fuzz(3000);
    test_control();
    test_procedures();
    test_arrays();
    test_records();
    test_bytes_and_traps();
    test_inc_and_globals();
    test_pressure();
    test_boolean_fuzz(1500);
    test_unsupported();
    test_more_addressing();
    test_open_positions();
    test_pointers();
    test_strings();
    test_sets();
    test_string_compare();
    test_procvars();
    test_multidim();
    test_set_fuzz(60);
    test_headers();
    test_tree_fuzz(60);
    test_limits();
    test_real();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
