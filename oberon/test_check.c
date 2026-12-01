/* Checker tests. A bad program carries a '@' just before the place where the error
 * must be reported; the test finds it, removes it, and compares line, column and
 * message. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ob.h"

static int failures, checks;

/* Library modules that tests import. They are parsed and checked on first use. */
struct lib {
    const char *name, *src;
    struct ob_unit unit;
    struct ob_obj *obj;
};

static struct lib libs[] = {
    {"Lib",
     "MODULE Lib;\n"
     "CONST K* = 5; Hidden = 1;\n"
     "TYPE R* = RECORD a*: INTEGER; b: INTEGER END;\n"
     "  P* = POINTER TO R;\n"
     "  E* = RECORD (R) c*: BYTE END;\n"
     "  Fn* = PROCEDURE (x: INTEGER): INTEGER;\n"
     "VAR v*: INTEGER; w: INTEGER; r*: R; p*: P; s*: SET;\n"
     "PROCEDURE F*(x: INTEGER): INTEGER; RETURN x END F;\n"
     "PROCEDURE G*; END G;\n"
     "PROCEDURE H(x: INTEGER); END H;\n"
     "END Lib.",
     {{0}, NULL}, NULL},
    {"Other", "MODULE Other; VAR o*: INTEGER; END Other.", {{0}, NULL}, NULL},
};

static struct ob_obj *find_module(void *ctx, const char *name)
{
    (void)ctx;
    for (size_t i = 0; i < sizeof libs / sizeof libs[0]; i++) {
        struct lib *l = &libs[i];
        struct ob_error err;

        if (strcmp(l->name, name) != 0) {
            continue;
        }
        if (l->obj == NULL) {
            if (ob_parse(l->src, &l->unit, &err) != 0 ||
                ob_check(&l->unit, find_module, NULL, &err) != 0) {
                printf("BROKEN LIBRARY %s: %d:%d %s\n", name, err.line, err.col, err.msg);
                exit(2);
            }
            l->obj = l->unit.module->obj;
        }
        return l->obj;
    }
    return NULL;
}

#define M(decl, body) "MODULE M; " decl " BEGIN " body " END M."
#define MI(decl, body) "MODULE M; IMPORT Lib; " decl " BEGIN " body " END M."

static void ok(const char *src)
{
    struct ob_unit u;
    struct ob_error err;

    checks++;
    if (ob_parse(src, &u, &err) != 0) {
        failures++;
        printf("FAIL (parse): %s\n  %d:%d %s\n", src, err.line, err.col, err.msg);
        return;
    }
    if (ob_check(&u, find_module, NULL, &err) != 0) {
        failures++;
        printf("FAIL: %s\n  unexpected error %d:%d: %s\n", src, err.line, err.col, err.msg);
    }
    ob_unit_free(&u);
}

static void bad(const char *marked, const char *msg)
{
    char src[1024];
    int line = 1, col = 1, at_line = 0, at_col = 0;
    size_t j = 0;
    struct ob_unit u;
    struct ob_error err;

    for (const char *p = marked; *p != '\0'; p++) {
        if (*p == '@') {
            at_line = line;
            at_col = col;
            continue;
        }
        src[j++] = *p;
        if (*p == '\n') {
            line++;
            col = 1;
        } else {
            col++;
        }
    }
    src[j] = '\0';
    checks++;
    if (at_line == 0) {
        failures++;
        printf("FAIL: test has no @ marker: %s\n", marked);
        return;
    }
    if (ob_parse(src, &u, &err) != 0) {
        failures++;
        printf("FAIL (parse): %s\n  %d:%d %s\n", src, err.line, err.col, err.msg);
        return;
    }
    if (ob_check(&u, find_module, NULL, &err) == 0) {
        failures++;
        printf("FAIL: %s\n  checked, want error %d:%d %s\n", src, at_line, at_col, msg);
    } else if (err.line != at_line || err.col != at_col || strcmp(err.msg, msg) != 0) {
        failures++;
        printf("FAIL: %s\n  want %d:%d %s\n  got  %d:%d %s\n", src, at_line, at_col, msg,
               err.line, err.col, err.msg);
    }
    ob_unit_free(&u);
}

/* Look up a top-level object of a checked module and hand it to the probe. */
static struct ob_obj *member(struct ob_unit *u, const char *name)
{
    for (struct ob_obj *o = u->module->obj->members; o != NULL; o = o->snext) {
        if (strcmp(o->name, name) == 0) {
            return o;
        }
    }
    return NULL;
}

static int load(const char *src, struct ob_unit *u)
{
    struct ob_error err;

    if (ob_parse(src, u, &err) != 0 || ob_check(u, find_module, NULL, &err) != 0) {
        failures++;
        printf("FAIL: %s\n  unexpected error %d:%d: %s\n", src, err.line, err.col, err.msg);
        return 0;
    }
    return 1;
}

static void const_is(const char *src, const char *name, int64_t want)
{
    struct ob_unit u;

    checks++;
    if (!load(src, &u)) {
        return;
    }
    struct ob_obj *o = member(&u, name);

    if (o == NULL || o->kind != O_CONST || o->val != want) {
        failures++;
        printf("FAIL: %s\n  %s: want %lld, got %lld\n", src, name, (long long)want,
               o != NULL ? (long long)o->val : -12345LL);
    }
    ob_unit_free(&u);
}

static void size_is(const char *src, const char *name, int64_t size, int64_t align)
{
    struct ob_unit u;

    checks++;
    if (!load(src, &u)) {
        return;
    }
    struct ob_obj *o = member(&u, name);

    if (o == NULL || o->type == NULL || o->type->size != size || o->type->align != align) {
        failures++;
        printf("FAIL: %s\n  %s: want size %lld align %lld, got %lld/%lld\n", src, name,
               (long long)size, (long long)align, o && o->type ? (long long)o->type->size : -1LL,
               o && o->type ? (long long)o->type->align : -1LL);
    }
    ob_unit_free(&u);
}

static void offset_is(const char *src, const char *type, const char *field, int64_t want)
{
    struct ob_unit u;

    checks++;
    if (!load(src, &u)) {
        return;
    }
    struct ob_obj *o = member(&u, type);
    struct ob_obj *f = NULL;

    for (const struct ob_type *t = o ? o->type : NULL; t != NULL && f == NULL; t = t->base) {
        for (struct ob_obj *x = t->fields; x != NULL; x = x->next) {
            if (strcmp(x->name, field) == 0) {
                f = x;
            }
        }
    }
    if (f == NULL || f->val != want) {
        failures++;
        printf("FAIL: %s\n  %s.%s: want offset %lld, got %lld\n", src, type, field,
               (long long)want, f != NULL ? (long long)f->val : -1LL);
    }
    ob_unit_free(&u);
}

static void type_is(const char *src, const char *var, const char *want)
{
    struct ob_unit u;
    char buf[80];

    checks++;
    if (!load(src, &u)) {
        return;
    }
    struct ob_obj *o = member(&u, var);

    ob_type_text(o != NULL ? o->type : NULL, buf, sizeof buf);
    if (o == NULL || strcmp(buf, want) != 0) {
        failures++;
        printf("FAIL: %s\n  %s: want type %s, got %s\n", src, var, want, buf);
    }
    ob_unit_free(&u);
}


static void const_real(const char *src, const char *name, double want)
{
    struct ob_unit u;
    double got = 0;

    checks++;
    if (!load(src, &u)) {
        return;
    }
    struct ob_obj *o = member(&u, name);

    if (o != NULL) {
        memcpy(&got, &o->val, sizeof got);
    }
    if (o == NULL || o->kind != O_CONST || o->type->kind != TY_REAL ||
        memcmp(&got, &want, sizeof got) != 0) {
        failures++;
        printf("FAIL: %s\n  %s: want %.17g, got %.17g (type %s)\n", src, name, want, got,
               o != NULL && o->type != NULL && o->type->name != NULL ? o->type->name : "?");
    }
    ob_unit_free(&u);
}

/* The symbol file text of src, read back as a module and checked: the exported REAL
 * constants must come out with exactly the same bits. */
static void real_symbols_round_trip(const char *src, const char *const *names, size_t n)
{
    struct ob_unit u, v;
    struct ob_error err;
    char *text;

    checks++;
    if (!load(src, &u)) {
        return;
    }
    text = ob_symbol_text(&u);
    if (text == NULL || ob_parse_symbols(text, &v, &err) != 0 ||
        ob_check(&v, find_module, NULL, &err) != 0) {
        failures++;
        printf("FAIL: symbol text does not read back: %s\n  %d:%d %s\n", text != NULL ? text : "(null)",
               err.line, err.col, err.msg);
        free(text);
        ob_unit_free(&u);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        struct ob_obj *a = member(&u, names[i]), *b = member(&v, names[i]);

        checks++;
        if (a == NULL || b == NULL || a->val != b->val || b->type->kind != TY_REAL) {
            failures++;
            printf("FAIL: %s did not survive the symbol file:\n%s\n", names[i], text);
        }
    }
    free(text);
    ob_unit_free(&v);
    ob_unit_free(&u);
}

static void test_real(void)
{
    /* literals and constant folding */
    const char *consts =
        "MODULE M; CONST a = 1.5; b = 0.1; c = 3.; d = 2.5E3; e = 1.0E-2; f = -a; g = a + 2.0 * a;"
        " h = a / 4.0; i = ABS(-2.25); j = FLT(3); k = FLT(-7) / 2.0; l = -0.0; m = 1.7976931348623157E308;"
        " n = 4.9406564584124654E-324; o = 123456789.0E+2; p = 9007199254740993.0; q = FLT(ABS(-3) * 2 + 1);"
        " r = a - a; s = +a; END M.";
    const_real(consts, "a", 1.5);
    const_real(consts, "b", 0.1);
    const_real(consts, "c", 3.0);
    const_real(consts, "d", 2500.0);
    const_real(consts, "e", 0.01);
    const_real(consts, "f", -1.5);
    const_real(consts, "g", 4.5);
    const_real(consts, "h", 0.375);
    const_real(consts, "i", 2.25);
    const_real(consts, "j", 3.0);
    const_real(consts, "k", -3.5);
    const_real(consts, "l", -0.0);
    const_real(consts, "m", 1.7976931348623157e308);
    const_real(consts, "n", 4.9406564584124654e-324);
    const_real(consts, "o", 12345678900.0);
    const_real(consts, "p", 9007199254740992.0);
    const_real(consts, "q", 7.0);
    const_real(consts, "r", 0.0);
    const_real(consts, "s", 1.5);
    const_is("MODULE M; CONST a = FLOOR(3.7); b = FLOOR(-3.2); c = FLOOR(-0.0); d = FLOOR(4.0); e = 1.5 < 2.5;"
             " f = 2.5 = 2.5; g = 1.0 # 1.0; h = -1.0 >= 0.0; i = 0.1 + 0.2 = 0.3; END M.", "a", 3);
    const_is("MODULE M; CONST b = FLOOR(-3.2); END M.", "b", -4);
    const_is("MODULE M; CONST c = FLOOR(-0.0); END M.", "c", 0);
    const_is("MODULE M; CONST d = FLOOR(4.0); END M.", "d", 4);
    const_is("MODULE M; CONST e = 1.5 < 2.5; END M.", "e", 1);
    const_is("MODULE M; CONST f = 2.5 = 2.5; END M.", "f", 1);
    const_is("MODULE M; CONST g = 1.0 # 1.0; END M.", "g", 0);
    const_is("MODULE M; CONST h = -1.0 >= 0.0; END M.", "h", 0);
    const_is("MODULE M; CONST i = 0.1 + 0.2 = 0.3; END M.", "i", 0);
    const_is("MODULE M; CONST j = 2.0 <= 2.0; END M.", "j", 1);
    const_is("MODULE M; CONST k = FLOOR(9223372036854774784.0); END M.", "k", 9223372036854774784LL);
    const_is("MODULE M; CONST k = FLOOR(-9223372036854775808.0); END M.", "k", INT64_MIN);

    type_is("MODULE M; VAR x: REAL; END M.", "x", "REAL");
    type_is("MODULE M; CONST a = 1.5; VAR x: REAL; END M.", "a", "REAL");
    size_is("MODULE M; VAR x: REAL; END M.", "x", 8, 8);
    size_is("MODULE M; TYPE A = ARRAY 10 OF REAL; END M.", "A", 80, 8);
    offset_is("MODULE M; TYPE R = RECORD a: BOOLEAN; x: REAL; c: CHAR END; END M.", "R", "x", 8);
    size_is("MODULE M; TYPE R = RECORD a: BOOLEAN; x: REAL; c: CHAR END; END M.", "R", 24, 8);

    /* programs that must check */
    ok(M("VAR x, y: REAL; i: INTEGER; b: BOOLEAN;",
         "x := 1.5; y := x * 2.0 + 0.25; y := y / x - x; x := -y; x := ABS(x); i := FLOOR(x);"
         " x := FLT(i); b := x < y; b := (x >= y) & (x # y); b := x = 1.5; i := FLOOR(x * 100.0);"));
    ok(M("VAR x: REAL; n: INTEGER;", "x := 8.0; UNPK(x, n); PACK(x, n); PACK(x, 3); PACK(x, -2 * n)"));
    ok("MODULE M; VAR y: REAL; PROCEDURE Sq(x: REAL): REAL; RETURN x * x END Sq; BEGIN y := Sq(2.0) + Sq(Sq(1.5)) END M.");
    ok("MODULE M; VAR y: REAL; PROCEDURE Inc(VAR x: REAL); BEGIN x := x + 1.0 END Inc; BEGIN Inc(y) END M.");
    ok("MODULE M; VAR v: ARRAY 4 OF REAL; PROCEDURE Sum(VAR a: ARRAY OF REAL): REAL; VAR i: INTEGER; s: REAL;"
       " BEGIN s := 0.0; FOR i := 0 TO LEN(a) - 1 DO s := s + a[i] END; RETURN s END Sum;"
       " BEGIN v[0] := 1.0; v[3] := Sum(v) END M.");
    ok("MODULE M; TYPE P = RECORD x, y: REAL END; Q = POINTER TO P; VAR q: Q; BEGIN NEW(q); q.x := 1.0; q.y := q.x * 2.0 END M.");
    ok("MODULE M; TYPE F = PROCEDURE (x: REAL): REAL; VAR f: F; y: REAL;"
       " PROCEDURE Id(x: REAL): REAL; RETURN x END Id; BEGIN f := Id; y := f(2.5) END M.");
    ok("MODULE M; CONST pi = 3.14159265358979; VAR r: REAL; BEGIN r := pi * 2.0 * 2.0 END M.");
    ok(M("VAR x: REAL; i: INTEGER;", "IF x < 1.0 THEN i := 1 ELSIF x > 2.0 THEN i := 2 END; WHILE x > 0.0 DO x := x - 1.0 END;"
         " REPEAT x := x + 1.0 UNTIL x >= 3.0; i := FLOOR(x)"));
    ok(M("VAR x: REAL; i: INTEGER;", "i := FLOOR(ABS(x)); x := FLT(ABS(i)); x := FLT(i * 3 + 1) / 2.0"));

    /* programs that must not */
    bad(M("VAR x: REAL; i: INTEGER;", "x := @i"), "cannot assign INTEGER to REAL");
    bad(M("VAR x: REAL; i: INTEGER;", "i := @x"), "cannot assign REAL to INTEGER");
    bad(M("VAR x: REAL;", "x := @1"), "cannot assign INTEGER to REAL");
    bad(M("VAR x: REAL; i: INTEGER;", "x := @x + i"), "INTEGER and REAL cannot be mixed with +: use FLT or FLOOR");
    bad(M("VAR x: REAL; i: INTEGER;", "x := @i * x"), "INTEGER and REAL cannot be mixed with *: use FLT or FLOOR");
    bad(M("VAR x: REAL;", "x := @x - 1"), "INTEGER and REAL cannot be mixed with -: use FLT or FLOOR");
    bad(M("VAR x: REAL; b: BOOLEAN;", "b := @x < 1"), "cannot compare REAL < INTEGER");
    bad(M("VAR x: REAL; b: BOOLEAN;", "b := @x = TRUE"), "cannot compare REAL = BOOLEAN");
    bad(M("VAR x: REAL;", "x := @x DIV 2.0"), "operator DIV cannot be applied to REAL and REAL");
    bad(M("VAR x: REAL;", "x := @x MOD 2.0"), "operator MOD cannot be applied to REAL and REAL");
    bad(M("VAR x: REAL; s: SET;", "s := @-x"), "cannot assign REAL to SET");
    bad(M("VAR x: REAL; b: BOOLEAN;", "b := ~@x"), "the operand of ~ must be BOOLEAN, found REAL");
    bad(M("VAR x: REAL; i: INTEGER;", "i := FLOOR(@i)"), "the argument must be REAL, found INTEGER");
    bad(M("VAR x: REAL; i: INTEGER;", "x := FLT(@x)"), "the argument must be INTEGER, found REAL");
    bad(M("VAR x: REAL;", "x := @FLOOR(x)"), "cannot assign INTEGER to REAL");
    bad(M("VAR x: REAL;", "x := @FLT(1) + 1"), "INTEGER and REAL cannot be mixed with +: use FLT or FLOOR");
    bad(M("VAR x: REAL; i: INTEGER;", "ASSERT(@x)"), "the condition must be BOOLEAN, found REAL");
    bad(M("VAR x: REAL;", "INC(@x)"), "INC needs an INTEGER variable, found REAL");
    bad(M("VAR x: REAL;", "x := ABS(@TRUE)"), "the argument must be INTEGER, found BOOLEAN");
    bad(M("VAR x: REAL; i: INTEGER;", "PACK(@i, 1)"), "PACK needs a REAL variable, found INTEGER");
    bad(M("VAR x: REAL; i: INTEGER;", "PACK(x, @x)"), "the exponent must be INTEGER, found REAL");
    bad(M("VAR x: REAL; i: INTEGER;", "UNPK(@i, i)"), "UNPK needs a REAL variable, found INTEGER");
    bad(M("VAR x: REAL; i: INTEGER;", "UNPK(x, @x)"), "UNPK needs an INTEGER variable for the exponent, found REAL");
    bad(M("VAR x: REAL;", "PACK(@1.5, 1)"), "a variable is expected");
    bad(M("VAR x: REAL; i: INTEGER;", "UNPK(x, @1)"), "a variable is expected");
    bad(M("VAR x: REAL;", "@FOR x := 1 TO 2 DO END"), "the FOR control variable x must be an INTEGER variable");
    bad(M("VAR x: REAL;", "CASE @x OF END"), "CASE needs an INTEGER, CHAR, pointer or record, found REAL");
    bad(M("VAR x: REAL;", "x := {@x}"), "a set element must be INTEGER, found REAL");
    bad(M("VAR x: REAL; s: SET;", "s := {@x}"), "a set element must be INTEGER, found REAL");
    bad(M("VAR x: REAL; s: SET;", "IF @x IN s THEN END"), "operator IN cannot be applied to REAL and SET");
    bad("MODULE M; VAR a: ARRAY @1.5 OF INTEGER; END M.", "a constant INTEGER expression is expected");
    bad("MODULE M; CONST c = 1.5; VAR a: ARRAY @c OF INTEGER; END M.", "a constant INTEGER expression is expected");
    bad("MODULE M; CONST c = @1.0E999; END M.", "the real constant is too large");
    bad("MODULE M; CONST c = @1.0E-999; END M.", "the real constant is too small");
    ok("MODULE M; CONST c = 0.0E-999; d = 0.0; END M.");
    bad("MODULE M; CONST c = 1.0 / @0.0; END M.", "division by zero in a constant divisor");
    bad("MODULE M; CONST c = @1.0E308 * 10.0; END M.", "this constant expression is too large for REAL");
    bad("MODULE M; CONST c = @1.0E308 + 1.0E308; END M.", "this constant expression is too large for REAL");
    bad("MODULE M; CONST c = FLOOR(@1.0E30); END M.", "FLOOR of this constant does not fit an INTEGER");
    bad("MODULE M; CONST c = FLOOR(@9223372036854775808.0); END M.", "FLOOR of this constant does not fit an INTEGER");
    bad("MODULE M; PROCEDURE F(x: REAL): REAL; RETURN @1 END F; END M.", "cannot return INTEGER from a function of type REAL");
    bad("MODULE M; PROCEDURE F(x: REAL); BEGIN END F; BEGIN F(@1) END M.", "argument 1: expected REAL, found INTEGER");
    bad("MODULE M; VAR i: INTEGER; PROCEDURE F(VAR x: REAL); BEGIN END F; BEGIN F(@i) END M.", "argument 1: expected REAL, found INTEGER");

    /* exported constants go through symbol files with the same bits */
    {
        static const char *names[] = { "pi", "neg", "z", "big", "tiny", "third", "one" };

        real_symbols_round_trip(
            "MODULE S; CONST pi* = 3.14159265358979323846; neg* = -0.1; z* = -0.0; big* = 1.7976931348623157E308;"
            " tiny* = 4.9406564584124654E-324; third* = 1.0 / 3.0; one* = 1.0; hidden = 2.0; END S.",
            names, sizeof names / sizeof names[0]);
    }
}

int main(void)
{
    /* ---- constants ---- */
    const char *consts =
        "MODULE M; CONST a = 3; b = a * 4 + 1; c = -a; d = 7 DIV 2; e = (-7) DIV 2; f = (-7) MOD 2;"
        " g = ODD(3); h = ABS(-5); i = LSL(1, 4); j = ASR(-16, 2); k = ROR(1, 1); l = ORD(\"A\");"
        " m = CHR(66); n = 1 < 2; s = {1, 2} + {5}; t = {1..3}; u = 0FFH; v = -s; w = 8000000000000000H;"
        " x = LSL(1, 64); y = ORD(TRUE); z = 10 MOD 3 * 2; END M.";
    const_is(consts, "a", 3);
    const_is(consts, "b", 13);
    const_is(consts, "c", -3);
    const_is(consts, "d", 3);
    const_is(consts, "e", -4);
    const_is(consts, "f", 1);
    const_is(consts, "g", 1);
    const_is(consts, "h", 5);
    const_is(consts, "i", 16);
    const_is(consts, "j", -4);
    const_is(consts, "k", INT64_MIN);
    const_is(consts, "l", 65);
    const_is(consts, "m", 66);
    const_is(consts, "n", 1);
    const_is(consts, "s", 0x26);
    const_is(consts, "t", 0xE);
    const_is(consts, "u", 255);
    const_is(consts, "v", ~(int64_t)0x26);
    const_is(consts, "w", INT64_MIN);
    const_is(consts, "x", 1);
    const_is(consts, "y", 1);
    const_is(consts, "z", 2);
    const_is("MODULE M; CONST a = 9223372036854775807; b = a + 1; END M.", "b", INT64_MIN);
    const_is("MODULE M; CONST a = ABS(8000000000000000H); END M.", "a", INT64_MIN);
    const_is("MODULE M; CONST a = 5 > 3; b = ~a; c = a & ~b; d = b OR c; END M.", "d", 1);
    const char *sets = "MODULE M; CONST s = {0, 63}; a = 0 IN s; b = 64 IN s; c = -1 IN s; d = 63 IN s; END M.";
    const_is(sets, "a", 1);
    const_is(sets, "b", 0);
    const_is(sets, "c", 0);
    const_is(sets, "d", 1);
    const char *rel = "MODULE M; CONST a = {1, 2} <= {1, 2, 3}; b = {1, 4} <= {1, 2, 3}; c = {1,2,3} >= {2}; END M.";
    const_is(rel, "a", 1);
    const_is(rel, "b", 0);
    const_is(rel, "c", 1);
    const char *setops = "MODULE M; CONST a = {1, 2} / {2, 3}; b = {1, 2} * {2, 3}; c = {1, 2} - {2, 3}; END M.";
    const_is(setops, "a", 0xA);
    const_is(setops, "b", 4);
    const_is(setops, "c", 2);
    const_is("MODULE M; CONST a = {5..3}; END M.", "a", 0);
    const_is("MODULE M; CONST a = \"hello\"; b = 5; END M.", "b", 5);
    ok("MODULE M; VAR a: ARRAY 7 OF INTEGER; PROCEDURE P; VAR b: ARRAY LEN(a) OF INTEGER; BEGIN b[6] := 1 END P; END M.");
    bad("MODULE M; VAR a: ARRAY 7 OF INTEGER; PROCEDURE P; VAR b: ARRAY LEN(a) OF INTEGER; BEGIN b[@7] := 1 END P; END M.",
        "the index 7 is out of range 0..6");

    const_is("MODULE M; CONST a = ODD(2); END M.", "a", 0);
    const_is("MODULE M; CONST a = ODD(-3); END M.", "a", 1);
    const_is("MODULE M; CONST a = ROR(5, 0); END M.", "a", 5);
    const char *rels = "MODULE M; CONST a = 3 <= 3; b = 3 < 3; c = 3 >= 3; d = 3 > 3; e = 2 <= 3; f = 4 <= 3;"
                       " g = 3 = 3; h = 3 # 3; i = 4 >= 3; j = 2 >= 3; k = 2 < 3; l = 4 > 3; END M.";
    const_is(rels, "a", 1);
    const_is(rels, "b", 0);
    const_is(rels, "c", 1);
    const_is(rels, "d", 0);
    const_is(rels, "e", 1);
    const_is(rels, "f", 0);
    const_is(rels, "g", 1);
    const_is(rels, "h", 0);
    const_is(rels, "i", 1);
    const_is(rels, "j", 0);
    const_is(rels, "k", 1);
    const_is(rels, "l", 1);

    /* ---- types: sizes, alignment, offsets ---- */
    const char *layout =
        "MODULE M; TYPE T = RECORD a: BYTE; b: INTEGER; c: CHAR END;"
        " A = ARRAY 3, 4 OF INTEGER; B = RECORD x: INTEGER END; E = RECORD (B) y: BYTE END;"
        " S = RECORD p: BYTE; q: BYTE END; Z = RECORD END; N = RECORD r: S; t: BYTE; u: SET END;"
        " Q = ARRAY 5 OF S; END M.";
    size_is(layout, "T", 24, 8);
    offset_is(layout, "T", "a", 0);
    offset_is(layout, "T", "b", 8);
    offset_is(layout, "T", "c", 16);
    size_is(layout, "A", 96, 8);
    size_is(layout, "E", 16, 8);
    offset_is(layout, "E", "y", 8);
    size_is(layout, "S", 2, 1);
    size_is(layout, "Z", 0, 1);
    size_is(layout, "N", 16, 8);
    offset_is(layout, "N", "t", 2);
    offset_is(layout, "N", "u", 8);
    size_is(layout, "Q", 10, 1);
    const char *ptrs = "MODULE M; TYPE P = POINTER TO RECORD END; F = PROCEDURE (x: INTEGER); END M.";
    size_is(ptrs, "P", 8, 8);
    size_is(ptrs, "F", 8, 8);
    size_is("MODULE M; TYPE B = BOOLEAN; C = CHAR; Y = BYTE; END M.", "B", 1, 1);
    type_is("MODULE M; VAR x: ARRAY 3 OF BYTE; END M.", "x", "ARRAY 3 OF BYTE");
    type_is("MODULE M; TYPE R = RECORD END; VAR x: POINTER TO R; END M.", "x", "POINTER TO R");
    type_is("MODULE M; TYPE R = RECORD END; P = POINTER TO R; VAR x: P; END M.", "x", "P");
    type_is("MODULE M; TYPE U = INTEGER; VAR x: U; END M.", "x", "INTEGER");

    /* ---- forward pointers ---- */
    ok("MODULE M; TYPE P = POINTER TO R; R = RECORD next: P; v: INTEGER END; VAR p: P; "
       "BEGIN NEW(p); p.v := 1; p.next := NIL; p.next := p END M.");
    ok("MODULE M; TYPE R = RECORD next: POINTER TO R END; VAR p: POINTER TO R; "
       "BEGIN NEW(p); p.next := p.next END M.");
    ok("MODULE M; TYPE A = POINTER TO B; B = RECORD x: A END; C = POINTER TO B; END M.");
    ok("MODULE M; PROCEDURE P; TYPE Q = POINTER TO R; R = RECORD q: Q END; VAR x: Q; "
       "BEGIN NEW(x); x.q := x END P; END M.");

    /* ---- procedures ---- */
    ok("MODULE M; VAR g: INTEGER;"
       " PROCEDURE F(n: INTEGER): INTEGER; BEGIN IF n < 2 THEN n := 1 ELSE n := n * F(n - 1) END RETURN n END F;"
       " PROCEDURE Swap(VAR a, b: INTEGER); VAR t: INTEGER; BEGIN t := a; a := b; b := t END Swap;"
       " PROCEDURE Outer; VAR x: INTEGER; PROCEDURE Inner; BEGIN x := x + g END Inner; BEGIN Inner END Outer;"
       " BEGIN g := F(5); Swap(g, g); Outer END M.");
    ok("MODULE M; TYPE R = RECORD a: INTEGER END; E = RECORD (R) b: INTEGER END;"
       " VAR r: R; e: E; PROCEDURE P(VAR x: R); BEGIN x.a := 1 END P; PROCEDURE V(x: R); BEGIN END V;"
       " BEGIN P(r); P(e); V(e); r := e END M.");
    ok("MODULE M; VAR a: ARRAY 4 OF INTEGER; m: ARRAY 2, 3 OF INTEGER; s: ARRAY 6 OF CHAR; i: INTEGER;"
       " PROCEDURE Sum(x: ARRAY OF INTEGER): INTEGER; VAR i, t: INTEGER;"
       "  BEGIN t := 0; FOR i := 0 TO LEN(x) - 1 DO t := t + x[i] END RETURN t END Sum;"
       " PROCEDURE Put(VAR x: ARRAY OF INTEGER); BEGIN x[0] := 1 END Put;"
       " PROCEDURE Two(x: ARRAY OF ARRAY OF INTEGER): INTEGER; BEGIN RETURN LEN(x, 1) END Two;"
       " PROCEDURE Str(x: ARRAY OF CHAR); BEGIN END Str;"
       " BEGIN i := Sum(a); Put(a); i := Two(m); Str(s); Str(\"literal\"); Str(\"x\") END M.");
    ok("MODULE M; TYPE Fn = PROCEDURE (x: INTEGER): INTEGER; Pr = PROCEDURE;"
       " VAR f: Fn; p: Pr;"
       " PROCEDURE Inc(x: INTEGER): INTEGER; RETURN x + 1 END Inc; PROCEDURE Nop; END Nop;"
       " PROCEDURE Apply(g: Fn; x: INTEGER): INTEGER; RETURN g(x) END Apply;"
       " BEGIN f := Inc; p := Nop; p; p(); f := NIL; IF f # NIL THEN f := Inc END; "
       "  IF Apply(Inc, 3) = 4 THEN p END END M.");
    ok("MODULE M; PROCEDURE P(a: INTEGER;); END P; BEGIN P(1) END M.");
    ok("MODULE M; PROCEDURE F(): BOOLEAN; RETURN TRUE END F; BEGIN IF F() THEN END END M.");
    ok("MODULE M; TYPE R = RECORD END; P = POINTER TO R; PROCEDURE F(): P; RETURN NIL END F; END M.");
    ok("MODULE M; TYPE Fn = PROCEDURE (): INTEGER; PROCEDURE A(): INTEGER; RETURN 1 END A;"
       " PROCEDURE F(): Fn; RETURN A END F; BEGIN END M.");
    ok("MODULE M; PROCEDURE P; BEGIN END P; PROCEDURE Q; BEGIN P END Q; END M.");
    ok("MODULE M; VAR i: INTEGER; PROCEDURE P(i: INTEGER); BEGIN END P; END M.");

    ok("MODULE M; TYPE Fn = PROCEDURE (a: ARRAY OF INTEGER); VAR f: Fn;"
       " PROCEDURE P(a: ARRAY OF INTEGER); END P; BEGIN f := P END M.");
    bad("MODULE M; TYPE Fn = PROCEDURE (a: ARRAY OF INTEGER); VAR f: Fn;"
        " PROCEDURE P(a: ARRAY OF CHAR); END P; BEGIN f := @P END M.", "cannot assign PROCEDURE to Fn");
    ok("MODULE M; TYPE Fn = PROCEDURE (VAR x: INTEGER); VAR f: Fn;"
       " PROCEDURE P(VAR x: INTEGER); END P; BEGIN f := P END M.");
    bad("MODULE M; TYPE Fn = PROCEDURE (VAR x: INTEGER); VAR f: Fn;"
        " PROCEDURE P(x: INTEGER); END P; BEGIN f := @P END M.", "cannot assign PROCEDURE to Fn");
    bad("MODULE M; TYPE Fn = PROCEDURE (x: INTEGER); VAR f: Fn;"
        " PROCEDURE P(VAR x: INTEGER); END P; BEGIN f := @P END M.", "cannot assign PROCEDURE to Fn");
    ok("MODULE M; TYPE A = POINTER TO ARRAY 3 OF INTEGER; VAR p: A; BEGIN NEW(p); p[1] := 2 END M.");
    ok("MODULE M; PROCEDURE P(x: ARRAY OF INTEGER); VAR a: ARRAY 4 OF INTEGER; BEGIN a := x END P; END M.");
    bad("MODULE M; PROCEDURE P(x: ARRAY OF CHAR); VAR a: ARRAY 4 OF INTEGER; BEGIN a := @x END P; END M.",
        "cannot assign ARRAY OF CHAR to ARRAY 4 OF INTEGER");
    bad("MODULE M; VAR a: ARRAY 3 OF INTEGER; PROCEDURE P(VAR x: ARRAY OF CHAR); END P; BEGIN P(@a) END M.",
        "argument 1: expected ARRAY OF CHAR, found ARRAY 3 OF INTEGER");
    ok("MODULE M; TYPE R = RECORD END; E = RECORD (R) END; P = POINTER TO R; PE = POINTER TO E;"
       " VAR p: P; q: PE; b: BOOLEAN; BEGIN b := p = q; b := q = p; b := q # p END M.");
    ok("MODULE M; TYPE R = RECORD END; E = RECORD (R) END; P = POINTER TO R; PE = POINTER TO E;"
       " VAR p, p0: P; BEGIN CASE p OF PE: | P: END; p := p0 END M.");
    ok("MODULE M; TYPE R = RECORD END; E = RECORD (R) END; F = RECORD (R) END; P = POINTER TO R; PE = POINTER TO E; PF = POINTER TO F;"
       " VAR p, p0: P; BEGIN CASE p OF PE: | PF: END; p := p0 END M.");

    /* ---- statements ---- */
    ok(M("VAR i, j: INTEGER; b: BOOLEAN; c: CHAR; s: SET; y: BYTE;",
         "i := 1; j := i + 2; b := i < j; c := \"x\"; s := {1, 2}; s := {}; y := 3; i := y; y := i; "
         "IF b THEN i := 1 ELSIF ~b THEN i := 2 ELSE i := 3 END; "
         "WHILE i > 0 DO DEC(i) ELSIF j > 0 DO DEC(j) END; REPEAT INC(i); INC(j, 2) UNTIL i > 5; "
         "FOR i := 0 TO 9 DO INCL(s, i); EXCL(s, i) END; FOR j := 9 TO 0 BY -1 DO END; "
         "ASSERT(b); ASSERT(i = 1, 7); b := (3 IN s) OR ODD(i); i := ORD(c) + ORD(b) + ORD(s); "
         "c := CHR(i); i := LSL(i, 2) + ASR(i, 1) + ROR(i, 3) + ABS(i)"));
    ok(M("VAR i: INTEGER; c: CHAR;",
         "CASE i OF 1: i := 2 | 3, 5..7: i := 4 | 10: END; CASE c OF \"a\": i := 1 | \"b\"..\"d\": i := 2 | 41X: END"));
    ok(M("CONST k = 3; VAR i: INTEGER;", "CASE i OF k: i := 1 | 4: i := 2 END"));
    ok(M("VAR a: ARRAY 4 OF INTEGER; m: ARRAY 3, 4 OF CHAR; i: INTEGER;",
         "a[i] := 1; a[3] := a[0]; m[1, 2] := \"x\"; m[1][2] := m[2, 3]; i := LEN(a) + LEN(m) + LEN(m, 1)"));
    ok(M("VAR s: ARRAY 8 OF CHAR; t: ARRAY 8 OF CHAR; c: CHAR; b: BOOLEAN;",
         "s := \"abc\"; s := \"1234567\"; c := s[0]; b := s = \"abc\"; b := s < t; b := s # t; "
         "b := \"a\" = c; b := c < \"z\"; b := \"abc\" # s; COPY(\"hi\", s); COPY(t, s)"));
    ok(M("VAR s, t: ARRAY 8 OF CHAR;", "t := s"));
    ok(M("VAR s: SET; b: BOOLEAN;",
         "b := s = s; b := s # {1}; b := s <= s; b := s >= {}; s := s / {1}; s := -s; s := s - {2} * {3} + {4}"));
    ok(M("TYPE R = RECORD END; P = POINTER TO R; VAR p, q: P; b: BOOLEAN; f: PROCEDURE;",
         "b := p = q; b := p # NIL; b := NIL = p; b := f = NIL; p := NIL; f := NIL"));
    ok(M("VAR i: INTEGER;", "CASE i OF END"));

    /* ---- records, extension, guards ---- */
    ok("MODULE M; TYPE R = RECORD a: INTEGER END; E = RECORD (R) b: INTEGER END; F = RECORD (E) c: INTEGER END;"
       " P = POINTER TO R; PE = POINTER TO E; PF = POINTER TO F; VAR p: P; pe: PE; pf: PF; b: BOOLEAN;"
       " PROCEDURE Q(VAR r: R); BEGIN IF r IS E THEN r(E).b := 1 END;"
       "  CASE r OF E: r.b := 2 | F: r.c := 3 END END Q;"
       " BEGIN NEW(pe); p := pe; pf := NIL; b := p IS PE; pe := p(PE); p(PE).b := 1; pe.a := 1;"
       "  p(PF).c := 4; pe := pf; CASE p OF PE: p.b := 1 | PF: p.c := 2 END END M.");
    ok("MODULE M; TYPE R = RECORD a: INTEGER END; E = RECORD (R) b: INTEGER END; P = POINTER TO R; PE = POINTER TO E;"
       " VAR p: P; PROCEDURE F(x: P); BEGIN IF x IS PE THEN x(PE).b := 1 END END F; BEGIN F(p) END M.");

    /* ---- imports ---- */
    ok(MI("VAR x: Lib.R; y: Lib.P; z: Lib.E; w: Lib.Fn;",
          "x.a := Lib.K; y := Lib.p; NEW(y); y.a := Lib.v + Lib.F(1); Lib.G; z.c := 1; z.a := 2; w := Lib.F; "
          "y := NIL; Lib.p.a := 3; x.a := Lib.r.a"));
    ok("MODULE M; IMPORT L := Lib; VAR x: L.R; BEGIN x.a := L.K END M.");
    ok("MODULE M; IMPORT Lib, Other; BEGIN Lib.G END M.");
    ok("MODULE M; IMPORT Lib; TYPE Mine = RECORD (Lib.R) d: INTEGER END; VAR m: Mine; BEGIN m.a := 1; m.d := 2 END M.");

    /* ---- exports ---- */
    ok("MODULE M; CONST a* = 1; TYPE R* = RECORD f*, g: INTEGER END; VAR v*: INTEGER; PROCEDURE P*; END P; END M.");

    /* ---- errors: names and declarations ---- */
    bad(M("", "@x := 1"), "undefined identifier x");
    bad(M("VAR x: INTEGER;", "x := @y"), "undefined identifier y");
    bad("MODULE M; VAR x: INTEGER; @x: CHAR; END M.", "x is already declared");
    bad("MODULE M; CONST a = 1; VAR @a: INTEGER; END M.", "a is already declared");
    bad("MODULE M; PROCEDURE P(x: INTEGER; @x: CHAR); END P; END M.", "x is already declared");
    bad("MODULE M; PROCEDURE P(x: INTEGER); VAR @x: CHAR; BEGIN END P; END M.", "x is already declared");
    bad("MODULE M; PROCEDURE P; END P; @PROCEDURE P; END P; END M.", "P is already declared");
    bad("MODULE M; TYPE T = RECORD a: INTEGER; @a: CHAR END; END M.", "field a is already declared");
    bad("MODULE M; TYPE R = RECORD a: INTEGER END; E = RECORD (R) @a: CHAR END; END M.", "field a is already declared");
    bad("MODULE M; PROCEDURE P; VAR @x*: INTEGER; BEGIN END P; END M.", "only names declared at module level can be exported");
    bad("MODULE M; PROCEDURE P; @PROCEDURE Q*; END Q; BEGIN END P; END M.", "only names declared at module level can be exported");
    bad("MODULE M; VAR x: @T; END M.", "undefined identifier T");
    bad("MODULE M; VAR y: INTEGER; x: @y; END M.", "y is not a type");
    bad("MODULE M; TYPE T = @U; END M.", "undefined identifier U");
    bad("MODULE M; CONST c = 1; VAR x: @c; END M.", "c is not a type");
    bad(M("TYPE T = INTEGER;", "@T := 1"), "T is a type, not a value");
    bad(M("", "@INC := 1"), "INC is a standard procedure; it must be called");
    bad("MODULE M; IMPORT Lib; BEGIN @Lib := 1 END M.", "Lib is a module; a name inside it is expected");
    bad("MODULE M; IMPORT @SYSTEM; END M.", "SYSTEM is not available: this system is memory-safe");
    bad("MODULE M; IMPORT @Nope; END M.", "module Nope not found");
    bad("MODULE M; IMPORT @M; END M.", "a module cannot import itself");
    bad("MODULE M; IMPORT Lib, @Lib; END M.", "Lib is already declared");
    bad("MODULE M; IMPORT Lib; VAR @Lib: INTEGER; END M.", "Lib is already declared");
    bad(MI("", "@Lib.Nope := 1"), "module Lib has no Nope");
    bad(MI("", "@Lib.Hidden := 1"), "Hidden is not exported by Lib");
    bad(MI("VAR x: @Lib.Nope;", ""), "module Lib has no Nope");
    bad(MI("VAR x: @Q.R;", ""), "undefined identifier Q");
    bad(MI("VAR x: @Lib.K;", ""), "K is not a type");
    bad(MI("VAR x: Lib.R;", "@x.b := 1"), "field b is not exported");
    bad(MI("", "@Lib.v := 1"), "an imported variable is read-only");
    bad(MI("", "@Lib.r.a := 1"), "an imported variable is read-only");
    bad(MI("", "@Lib.r := Lib.r"), "an imported variable is read-only");

    /* ---- errors: constants and array lengths ---- */
    bad("MODULE M; CONST c = @NIL; END M.", "a constant expression is expected");
    bad("MODULE M; VAR v: INTEGER; PROCEDURE P; CONST c = @v; END P; END M.", "a constant expression is expected");
    bad("MODULE M; VAR x: ARRAY @0 OF INTEGER; END M.", "an array length must be positive");
    bad("MODULE M; VAR x: ARRAY @-1 OF INTEGER; END M.", "an array length must be positive");
    bad("MODULE M; VAR v: INTEGER; x: ARRAY @v OF INTEGER; END M.", "a constant INTEGER expression is expected");
    bad("MODULE M; VAR x: ARRAY @TRUE OF INTEGER; END M.", "a constant INTEGER expression is expected");
    bad("MODULE M; VAR x: ARRAY @1000000 OF ARRAY 1000 OF INTEGER; END M.", "the array is too large");
    ok("MODULE M; VAR x: ARRAY 1000 OF ARRAY 1000 OF INTEGER; END M.");
    bad("MODULE M; CONST c = 1 DIV @0; END M.", "the divisor must be positive");
    bad("MODULE M; CONST c = 1 MOD (@-3); END M.", "the divisor must be positive");
    bad(M("VAR i: INTEGER;", "i := @1 / 2"), "'/' needs REAL operands: use DIV for integers, or FLT for real division");
    bad("MODULE M; CONST c = CHR(@256); END M.", "CHR argument 256 is out of range 0..255");
    bad("MODULE M; CONST c = {@64}; END M.", "the set element 64 is out of range 0..63");
    bad("MODULE M; CONST c = {1..@-1}; END M.", "the set element -1 is out of range 0..63");
    bad("MODULE M; VAR x: ARRAY 3 OF INTEGER; BEGIN x[@3] := 1 END M.", "the index 3 is out of range 0..2");
    bad("MODULE M; VAR x: ARRAY 3 OF INTEGER; BEGIN x[@-1] := 1 END M.", "the index -1 is out of range 0..2");
    bad("MODULE M; VAR m: ARRAY 3, 2 OF INTEGER; BEGIN m[1, @2] := 1 END M.", "the index 2 is out of range 0..1");

    /* ---- errors: types ---- */
    bad("MODULE M; VAR x: POINTER TO @INTEGER; END M.", "a pointer must point to a record or an array");
    bad("MODULE M; TYPE P = POINTER TO @T; T = INTEGER; END M.", "a pointer must point to a record or an array");
    bad("MODULE M; TYPE P = POINTER TO @T; VAR T: INTEGER; END M.", "undefined identifier T");
    bad("MODULE M; TYPE P = POINTER TO @T; END M.", "undefined identifier T");
    bad("MODULE M; TYPE E = RECORD (@INTEGER) END; END M.", "the base of a record must be a record type");
    bad("MODULE M; TYPE R = RECORD END; PROCEDURE F(): @R; END F; END M.", "a function cannot return a record or an array");
    bad("MODULE M; TYPE A = ARRAY 2 OF INTEGER; PROCEDURE F(): @A; END F; END M.", "a function cannot return a record or an array");

    /* ---- errors: assignment ---- */
    bad(M("VAR i: INTEGER; b: BOOLEAN;", "i := @b"), "cannot assign BOOLEAN to INTEGER");
    bad(M("VAR i: INTEGER; b: BOOLEAN;", "b := @i"), "cannot assign INTEGER to BOOLEAN");
    bad(M("VAR i: INTEGER; c: CHAR;", "i := @c"), "cannot assign CHAR to INTEGER");
    bad(M("VAR i: INTEGER; c: CHAR;", "c := @i"), "cannot assign INTEGER to CHAR");
    bad(M("VAR c: CHAR;", "c := @\"ab\""), "cannot assign string of 2 to CHAR");
    bad(M("VAR c: CHAR;", "c := @\"\""), "cannot assign string of 0 to CHAR");
    bad(M("VAR s: SET; i: INTEGER;", "s := @i"), "cannot assign INTEGER to SET");
    bad(M("VAR y: BYTE;", "y := @300"), "the constant 300 does not fit a BYTE");
    bad(M("VAR y: BYTE;", "y := @-1"), "the constant -1 does not fit a BYTE");
    bad(M("VAR s: ARRAY 3 OF CHAR;", "s := @\"abc\""), "cannot assign string of 3 to ARRAY 3 OF CHAR");
    bad(M("VAR s: ARRAY 3 OF INTEGER;", "s := @\"a\""), "cannot assign string of 1 to ARRAY 3 OF INTEGER");
    bad(M("VAR a: ARRAY 3 OF INTEGER; b: ARRAY 3 OF INTEGER;", "a := @b"),
        "cannot assign ARRAY 3 OF INTEGER to ARRAY 3 OF INTEGER");
    bad(M("TYPE R = RECORD END; E = RECORD (R) END; VAR r: R; e: E;", "e := @r"), "cannot assign R to E");
    bad(M("TYPE R = RECORD END; E = RECORD (R) END; P = POINTER TO R; PE = POINTER TO E; VAR p: P; q: PE;", "q := @p"),
        "cannot assign P to PE");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P;", "p := @1"), "cannot assign INTEGER to P");
    bad(M("VAR i: INTEGER;", "i := @NIL"), "cannot assign NIL to INTEGER");
    bad(M("VAR f: PROCEDURE; PROCEDURE P(x: INTEGER); END P;", "f := @P"), "cannot assign PROCEDURE to PROCEDURE");
    bad("MODULE M; VAR f: PROCEDURE; PROCEDURE Q; PROCEDURE L; END L; BEGIN f := @L END Q; END M.",
        "a local procedure cannot be used as a value");
    bad(M("CONST k = 1;", "@k := 2"), "a variable is expected");
    bad(M("PROCEDURE P; END P;", "@P := NIL"), "a variable is expected");

    /* ---- errors: operators and designators ---- */
    bad(M("VAR i: INTEGER; b: BOOLEAN;", "i := @b + 1"), "operator + cannot be applied to BOOLEAN and INTEGER");
    bad(M("VAR i: INTEGER; b: BOOLEAN;", "b := @i & b"), "operator & cannot be applied to INTEGER and BOOLEAN");
    bad(M("VAR i: INTEGER; s: SET;", "s := @s + i"), "operator + cannot be applied to SET and INTEGER");
    bad(M("VAR i: INTEGER; s: SET;", "i := @i DIV s"), "operator DIV cannot be applied to INTEGER and SET");
    bad(M("VAR i: INTEGER; b: BOOLEAN;", "b := @i IN i"), "operator IN cannot be applied to INTEGER and INTEGER");
    bad(M("VAR b: BOOLEAN;", "b := @b < b"), "cannot compare BOOLEAN < BOOLEAN");
    bad(M("VAR i: INTEGER; b: BOOLEAN;", "b := @i = b"), "cannot compare INTEGER = BOOLEAN");
    bad(M("VAR s: SET; b: BOOLEAN;", "b := @s < s"), "cannot compare SET < SET");
    bad(M("VAR c: CHAR; b: BOOLEAN;", "b := @c = \"ab\""), "cannot compare CHAR = string of 2");
    bad(M("VAR i: INTEGER; b: BOOLEAN;", "b := @i = NIL"), "cannot compare INTEGER = NIL");
    bad(M("VAR f: PROCEDURE; g: PROCEDURE (x: INTEGER); b: BOOLEAN;", "b := @f = g"), "cannot compare PROCEDURE = PROCEDURE");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P; r: R; b: BOOLEAN;", "b := @p = r"), "cannot compare P = R");
    bad(M("VAR i: INTEGER;", "i := @-TRUE"), "operator - cannot be applied to BOOLEAN");
    bad(M("VAR s: SET;", "s := @+s"), "operator + cannot be applied to SET");
    bad(M("VAR i: INTEGER; b: BOOLEAN;", "b := ~@i"), "the operand of ~ must be BOOLEAN, found INTEGER");
    bad(M("VAR i: INTEGER;", "i := @i[0]"), "INTEGER cannot be indexed");
    bad(M("VAR a: ARRAY 3 OF INTEGER;", "a[@TRUE] := 1"), "an array index must be INTEGER, found BOOLEAN");
    bad(M("VAR i: INTEGER;", "i := @i^"), "INTEGER cannot be dereferenced");
    bad(M("VAR i: INTEGER;", "i := @i.f"), "INTEGER has no fields");
    bad(M("TYPE R = RECORD a: INTEGER END; VAR r: R;", "@r.b := 1"), "R has no field b");
    bad(M("VAR i: INTEGER;", "i := @i(1)"), "INTEGER is not a procedure");
    bad(M("VAR i: INTEGER;", "@i(1)"), "INTEGER is not a procedure");
    bad(M("VAR i: INTEGER;", "@i"), "INTEGER is not a procedure");
    bad(M("VAR i: INTEGER; PROCEDURE P; END P;", "i := @P()"), "a procedure with no result cannot be used in an expression");
    bad(M("PROCEDURE F(): INTEGER; RETURN 1 END F;", "@F()"), "a function's value cannot be discarded");
    bad(M("PROCEDURE F(): INTEGER; RETURN 1 END F;", "@F"), "a function's value cannot be discarded");

    /* ---- errors: guards and type tests ---- */
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P;", "p := @p(1, 2)"), "a type guard names exactly one type");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P;", "p := @p()"), "a type guard names exactly one type");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P;", "p := p(@1)"), "a type name is expected");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P;", "p := p(@Q)"), "undefined identifier Q");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P;", "p := p(@INTEGER)"), "INTEGER is not an extension of P");
    bad(M("TYPE R = RECORD END; E = RECORD (R) END; P = POINTER TO R; PE = POINTER TO E; VAR p: P; e: PE;", "e := e(@P)"),
        "P is not an extension of PE");
    bad(M("TYPE R = RECORD END; VAR r: R; b: BOOLEAN;", "b := @r IS R"), "a record can be tested only through a VAR parameter");
    bad(M("VAR i: INTEGER; b: BOOLEAN;", "b := @i IS INTEGER"), "INTEGER cannot be type-tested");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P; b: BOOLEAN;", "b := p IS @R"), "R is not an extension of P");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P; b: BOOLEAN;", "b := p IS @1"), "a type name is expected");

    /* ---- errors: calls ---- */
    bad(M("PROCEDURE P(x: INTEGER); END P;", "@P"), "too few arguments");
    bad(M("PROCEDURE P(x: INTEGER); END P;", "@P()"), "too few arguments");
    bad(M("PROCEDURE P(x, y: INTEGER); END P;", "@P(1)"), "too few arguments");
    bad(M("PROCEDURE P(x: INTEGER); END P;", "P(1, @2)"), "too many arguments");
    bad(M("PROCEDURE P; END P;", "P(@1)"), "too many arguments");
    bad(M("PROCEDURE P(x: INTEGER); END P;", "P(@TRUE)"), "argument 1: expected INTEGER, found BOOLEAN");
    bad(M("PROCEDURE P(x: INTEGER; c: CHAR); END P;", "P(1, @2)"), "argument 2: expected CHAR, found INTEGER");
    bad(M("PROCEDURE P(VAR x: INTEGER); END P;", "P(@1)"), "argument 1 must be a variable (the parameter is VAR)");
    bad(M("CONST k = 1; PROCEDURE P(VAR x: INTEGER); END P;", "P(@k)"), "argument 1 must be a variable (the parameter is VAR)");
    bad(M("VAR y: BYTE; PROCEDURE P(VAR x: INTEGER); END P;", "P(@y)"), "argument 1: expected INTEGER, found BYTE");
    bad(M("TYPE R = RECORD END; E = RECORD (R) END; VAR r: R; PROCEDURE P(VAR x: E); END P;", "P(@r)"),
        "argument 1: expected E, found R");
    bad(MI("PROCEDURE P(VAR x: INTEGER); END P;", "P(@Lib.v)"), "argument 1: an imported variable is read-only");
    bad(M("VAR a: ARRAY 3 OF INTEGER; PROCEDURE P(x: ARRAY OF CHAR); END P;", "P(@a)"),
        "argument 1: expected ARRAY OF CHAR, found ARRAY 3 OF INTEGER");
    bad(M("VAR m: ARRAY 3 OF ARRAY 2 OF CHAR; PROCEDURE P(x: ARRAY OF CHAR); END P;", "P(@m)"),
        "argument 1: expected ARRAY OF CHAR, found ARRAY 3 OF ARRAY 2 OF CHAR");
    bad(M("VAR i: INTEGER; PROCEDURE P(x: ARRAY OF CHAR); END P;", "P(@i)"), "argument 1: expected ARRAY OF CHAR, found INTEGER");
    bad(M("PROCEDURE P(VAR x: ARRAY OF CHAR); END P;", "P(@\"abc\")"), "argument 1 must be a variable (the parameter is VAR)");
    bad(M("PROCEDURE P(x: ARRAY OF INTEGER); END P;", "P(@\"abc\")"), "argument 1: expected ARRAY OF INTEGER, found string of 3");
    bad(M("TYPE A5 = ARRAY 5 OF CHAR; VAR s: ARRAY 4 OF CHAR; PROCEDURE P(x: A5); END P;", "P(@s)"),
        "argument 1: expected A5, found ARRAY 4 OF CHAR");
    bad(M("TYPE Fn = PROCEDURE (x: INTEGER); PROCEDURE G(x: INTEGER; y: INTEGER); END G; PROCEDURE P(f: Fn); END P;", "P(@G)"),
        "argument 1: expected Fn, found PROCEDURE");
    bad("MODULE M; TYPE Fn = PROCEDURE; PROCEDURE P(f: Fn); END P; PROCEDURE Q; PROCEDURE L; END L; BEGIN P(@L) END Q; END M.",
        "a local procedure cannot be used as a value");

    /* ---- errors: standard procedures ---- */
    bad(M("VAR i: INTEGER;", "i := @ABS()"), "wrong number of arguments to ABS");
    bad(M("VAR i: INTEGER;", "i := @ABS(i, i)"), "wrong number of arguments to ABS");
    bad(M("VAR i: INTEGER;", "i := ABS(@TRUE)"), "the argument must be INTEGER, found BOOLEAN");
    bad(M("VAR i: INTEGER;", "@ABS(i)"), "ABS is a function; its value cannot be discarded");
    bad(M("VAR i: INTEGER;", "i := @INC(i)"), "INC is a procedure and has no value");
    bad(M("VAR i: INTEGER;", "INC(@5)"), "a variable is expected");
    bad(M("VAR b: BOOLEAN;", "INC(@b)"), "INC needs an INTEGER variable, found BOOLEAN");
    bad(M("VAR y: BYTE;", "DEC(@y)"), "DEC needs an INTEGER variable, found BYTE");
    bad(M("VAR i: INTEGER;", "INC(i, @TRUE)"), "the step must be INTEGER, found BOOLEAN");
    bad(MI("", "INC(@Lib.v)"), "an imported variable is read-only");
    bad(M("VAR i: INTEGER;", "INCL(@i, 1)"), "INCL needs a SET variable, found INTEGER");
    bad(M("VAR s: SET;", "INCL(s, @64)"), "the set element 64 is out of range 0..63");
    bad(M("VAR s: SET;", "EXCL(s, @-1)"), "the set element -1 is out of range 0..63");
    bad(M("VAR s: SET;", "EXCL(s, @TRUE)"), "the element must be INTEGER, found BOOLEAN");
    bad(M("VAR i: INTEGER;", "NEW(@i)"), "NEW needs a pointer variable, found INTEGER");
    bad(M("TYPE R = RECORD END; P = POINTER TO R;", "NEW(@P)"), "P is a type, not a value");
    bad(M("VAR i: INTEGER;", "ASSERT(@i)"), "the condition must be BOOLEAN, found INTEGER");
    bad(M("VAR i: INTEGER;", "ASSERT(TRUE, @i)"), "a constant INTEGER expression is expected");
    bad(M("VAR i: INTEGER;", "i := LEN(@i)"), "LEN needs an array, found INTEGER");
    bad(M("VAR a: ARRAY 3 OF INTEGER; i: INTEGER;", "i := LEN(a, @1)"), "the array has no dimension 1");
    bad(M("VAR a: ARRAY 3 OF INTEGER; i: INTEGER;", "i := LEN(a, @-1)"), "the dimension must not be negative");
    bad(M("VAR a: ARRAY 3 OF INTEGER; i: INTEGER;", "i := LEN(a, @i)"), "a constant INTEGER expression is expected");
    bad(M("VAR i: INTEGER;", "i := LSL(@TRUE, 1)"), "the first argument must be INTEGER, found BOOLEAN");
    bad(M("VAR i: INTEGER;", "i := ASR(1, @TRUE)"), "the shift count must be INTEGER, found BOOLEAN");
    bad(M("VAR i: INTEGER;", "i := ORD(@i)"), "ORD needs a CHAR, BOOLEAN or SET, found INTEGER");
    bad(M("VAR i: INTEGER; c: CHAR;", "i := CHR(@c)"), "the argument must be INTEGER, found CHAR");
    bad(M("VAR i: INTEGER;", "i := @CHR(i)"), "cannot assign CHAR to INTEGER");
    bad(M("VAR s: ARRAY 4 OF CHAR;", "COPY(@5, s)"), "COPY needs a string or an array of CHAR, found INTEGER");
    bad(M("VAR s: ARRAY 4 OF CHAR;", "COPY(s, @\"abc\")"), "a variable is expected");
    bad(M("VAR s: ARRAY 4 OF INTEGER;", "COPY(\"a\", @s)"),
        "COPY needs an array of CHAR to copy into, found ARRAY 4 OF INTEGER");

    /* ---- errors: statements ---- */
    bad(M("VAR i: INTEGER;", "IF @i THEN END"), "the condition must be BOOLEAN, found INTEGER");
    bad(M("VAR i: INTEGER; b: BOOLEAN;", "IF b THEN ELSIF @i THEN END"), "the condition must be BOOLEAN, found INTEGER");
    bad(M("VAR i: INTEGER;", "WHILE @i DO END"), "the condition must be BOOLEAN, found INTEGER");
    bad(M("VAR i: INTEGER;", "REPEAT UNTIL @i"), "the condition must be BOOLEAN, found INTEGER");
    bad(M("VAR i: INTEGER;", "@FOR k := 1 TO 2 DO END"), "undefined identifier k");
    bad(M("VAR c: CHAR;", "@FOR c := 1 TO 2 DO END"), "the FOR control variable c must be an INTEGER variable");
    bad(M("CONST k = 1;", "@FOR k := 1 TO 2 DO END"), "the FOR control variable k must be an INTEGER variable");
    bad(M("VAR i: INTEGER;", "FOR i := @TRUE TO 2 DO END"), "the start value must be INTEGER, found BOOLEAN");
    bad(M("VAR i: INTEGER;", "FOR i := 1 TO @TRUE DO END"), "the end value must be INTEGER, found BOOLEAN");
    bad(M("VAR i: INTEGER;", "FOR i := 1 TO 2 BY @i DO END"), "a constant INTEGER expression is expected");
    bad(M("VAR i: INTEGER;", "FOR i := 1 TO 2 BY @0 DO END"), "the step must not be zero");
    bad(M("VAR b: BOOLEAN;", "CASE @b OF END"), "CASE needs an INTEGER, CHAR, pointer or record, found BOOLEAN");
    bad(M("VAR i: INTEGER;", "CASE i OF @\"a\": END"), "a case label must be a constant INTEGER");
    bad(M("VAR i, j: INTEGER;", "CASE i OF @j: END"), "a case label must be a constant INTEGER");
    bad(M("VAR c: CHAR;", "CASE c OF @1: END"), "a case label must be a constant CHAR");
    bad(M("VAR i: INTEGER;", "CASE i OF 1: | @1: END"), "this case label is already used");
    bad(M("VAR i: INTEGER;", "CASE i OF 1..5: | @3, 7: END"), "this case label is already used");
    bad(M("VAR i: INTEGER;", "CASE i OF 1, @1: END"), "this case label is already used");
    bad(M("VAR i: INTEGER;", "CASE i OF 1, 3..5, @4..9: END"), "this case label is already used");
    bad(M("VAR i: INTEGER;", "CASE i OF @5..3: END"), "the case range is empty");
    bad(M("TYPE R = RECORD END; E = RECORD (R) END; P = POINTER TO R; PE = POINTER TO E; VAR p: P;",
          "CASE p OF PE, @P: END"), "a type case arm has one type");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P;", "CASE p OF @INTEGER: END"), "INTEGER is not an extension of P");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P;", "CASE p OF @1: END"), "a type name is expected");
    bad(M("TYPE R = RECORD END; P = POINTER TO R; VAR p: P;", "CASE @p^ OF END"),
        "the selector of a type case must be a variable name");
    bad("MODULE M; TYPE R = RECORD END; PROCEDURE P(r: R); BEGIN CASE @r OF R: END END P; END M.",
        "a record can be tested only through a VAR parameter");

    /* ---- errors: procedures ---- */
    bad("MODULE M; @PROCEDURE F(): INTEGER; BEGIN END F; END M.", "function F must end with RETURN");
    bad("MODULE M; PROCEDURE P; BEGIN RETURN @1 END P; END M.", "a procedure with no result cannot return a value");
    bad("MODULE M; PROCEDURE F(): INTEGER; RETURN @TRUE END F; END M.", "cannot return BOOLEAN from a function of type INTEGER");
    bad("MODULE M; PROCEDURE F(): BOOLEAN; VAR x: @U; RETURN TRUE END F; END M.", "undefined identifier U");
    bad("MODULE M; PROCEDURE F(x: @U); END F; END M.", "undefined identifier U");
    bad("MODULE M; PROCEDURE P; BEGIN @Q END P; PROCEDURE Q; END Q; END M.", "undefined identifier Q");
    bad("MODULE M; PROCEDURE P; BEGIN END P; BEGIN @R END M.", "undefined identifier R");

    test_real();

    printf("%d checks, %d failures\n", checks, failures);
    for (size_t i = 0; i < sizeof libs / sizeof libs[0]; i++) {
        if (libs[i].obj != NULL) {
            ob_unit_free(&libs[i].unit);
        }
    }
    return failures != 0;
}
