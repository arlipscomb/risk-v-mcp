#define _POSIX_C_SOURCE 200809L
/* Parser tests: good programs against their exact tree dump, bad programs
 * against the exact error position and message. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ob.h"

static int failures, checks;

#define WRAP(body) "MODULE M; " body " END M."

static char *dump_of(const char *src, struct ob_error *err, int *ok)
{
    struct ob_unit u;
    char *buf = NULL;
    size_t size = 0;

    *ok = ob_parse(src, &u, err) == 0;
    if (!*ok) {
        return NULL;
    }
    FILE *f = open_memstream(&buf, &size);

    ob_dump(f, u.module);
    fclose(f);
    ob_unit_free(&u);
    if (size > 0 && buf[size - 1] == '\n') {
        buf[size - 1] = '\0';
    }
    return buf;
}

static void good(const char *src, const char *want)
{
    struct ob_error err;
    int ok;
    char *got = dump_of(src, &err, &ok);

    checks++;
    if (!ok) {
        failures++;
        printf("FAIL: %s\n  unexpected error %d:%d: %s\n", src, err.line, err.col, err.msg);
    } else if (strcmp(got, want) != 0) {
        failures++;
        printf("FAIL: %s\n  want %s\n  got  %s\n", src, want, got);
    }
    free(got);
}

static void bad(const char *src, int line, int col, const char *msg)
{
    struct ob_error err;
    int ok;
    char *got = dump_of(src, &err, &ok);

    checks++;
    if (ok) {
        failures++;
        printf("FAIL: %s\n  parsed, want error %d:%d %s\n", src, line, col, msg);
    } else if (err.line != line || err.col != col || strcmp(err.msg, msg) != 0) {
        failures++;
        printf("FAIL: %s\n  want %d:%d %s\n  got  %d:%d %s\n", src, line, col, msg,
               err.line, err.col, err.msg);
    }
    free(got);
}

/* Statements inside a module body, expected as the BEGIN list. */
static void stmts(const char *body, const char *want)
{
    char src[512], exp[1024];

    snprintf(src, sizeof src, "MODULE M; BEGIN %s END M.", body);
    snprintf(exp, sizeof exp, "(MODULE M (BEGIN%s%s))", *want ? " " : "", want);
    good(src, exp);
}

int main(void)
{
    good("MODULE M; END M.", "(MODULE M)");
    good("MODULE M; BEGIN END M.", "(MODULE M (BEGIN))");
    good("MODULE M; IMPORT A, b := C; END M.", "(MODULE M (IMPORT A) (IMPORT C AS b))");
    good(WRAP("CONST a* = 1; b = 0FFH; c = 41X;"),
         "(MODULE M (CONST a* 1) (CONST b 255) (CONST c chr(65)))");
    good(WRAP("VAR x, y*: INTEGER;"), "(MODULE M (VAR x INTEGER) (VAR y* INTEGER))");
    bad(WRAP("TYPE T = ARRAY OF INTEGER;"), 1, 26, "expected an expression, found OF"); /* open arrays only for parameters */
    good(WRAP("TYPE R = RECORD a, b: INTEGER; c: P END; Q = RECORD (R) END;"),
         "(MODULE M (TYPE R (RECORD - (field a INTEGER) (field b INTEGER) (field c P)))"
         " (TYPE Q (RECORD R)))");
    good(WRAP("TYPE P = POINTER TO R; F = PROCEDURE; G = PROCEDURE (x: INTEGER): BOOLEAN;"),
         "(MODULE M (TYPE P (POINTER R)) (TYPE F (PROCEDURE (params) -))"
         " (TYPE G (PROCEDURE (params (param x INTEGER)) BOOLEAN)))");
    good(WRAP("TYPE A = ARRAY 3 OF ARRAY 2 OF M.T;"),
         "(MODULE M (TYPE A (ARRAY (3) (ARRAY (2) M.T))))");
    good(WRAP("PROCEDURE P; END P;"), "(MODULE M (PROC P (params) - (BODY)))");
    good(WRAP("PROCEDURE P*(VAR a, b: ARRAY OF ARRAY OF CHAR; c: INTEGER): INTEGER;"
              " VAR i: INTEGER; BEGIN i := 1; RETURN i END P;"),
         "(MODULE M (PROC P* (params (param VAR a (OPENARRAY (OPENARRAY CHAR)))"
         " (param VAR b (OPENARRAY (OPENARRAY CHAR))) (param c INTEGER)) INTEGER"
         " (BODY (VAR i INTEGER) (BEGIN (:= i 1)) (RETURN i))))");
    good(WRAP("PROCEDURE P(a: INTEGER;); END P;"),
         "(MODULE M (PROC P (params (param a INTEGER)) - (BODY)))");
    good(WRAP("PROCEDURE P; PROCEDURE Q; END Q; BEGIN Q END P;"),
         "(MODULE M (PROC P (params) - (BODY (PROC Q (params) - (BODY)) (BEGIN (call! Q)))))");
    good(WRAP("PROCEDURE F(): INTEGER; RETURN 1 END F;"),
         "(MODULE M (PROC F (params) INTEGER (BODY (RETURN 1))))");

    /* statements */
    stmts("", "");
    stmts(";;", "");
    stmts("x := 1; y := 2", "(:= x 1) (:= y 2)");
    stmts("x := 1;", "(:= x 1)");
    stmts("P", "(call! P)");
    stmts("P()", "(call! P)");  /* placeholder, fixed below */
    stmts("P(1, x)", "(call! P 1 x)");
    stmts("a.b[1, 2]^.c := 0", "(:= (. (^ ([] (. a b) 1 2)) c) 0)");
    stmts("IF a THEN b := 1 END", "(IF (arm a (:= b 1)))");
    stmts("IF a THEN ELSE END", "(IF (arm a) (ELSE))");
    stmts("IF a THEN x := 1 ELSIF b THEN x := 2 ELSIF c THEN ELSE x := 3 END",
          "(IF (arm a (:= x 1)) (arm b (:= x 2)) (arm c) (ELSE (:= x 3)))");
    stmts("WHILE a DO x := 1 ELSIF b DO x := 2 END", "(WHILE (arm a (:= x 1)) (arm b (:= x 2)))");
    stmts("REPEAT x := 1; y := 2 UNTIL a # b", "(REPEAT ((:= x 1) (:= y 2)) (# a b))");
    stmts("FOR i := 1 TO 9 DO P END", "(FOR i 1 9 - ((call! P)))");
    stmts("FOR i := 9 TO 1 BY -1 DO END", "(FOR i 9 1 (- 1) ())");
    stmts("CASE x OF END", "(CASE x)");
    stmts("CASE x OF 1: a | 2, 4..6: b; c | | \"a\": d END",
          "(CASE x (arm (1) (call! a)) (arm (2 (.. 4 6)) (call! b) (call! c)) (arm (\"a\") (call! d)))");
    stmts("CASE x OF 1: a | 41X: b | K.c: d END",
          "(CASE x (arm (1) (call! a)) (arm (chr(65)) (call! b)) (arm ((. K c)) (call! d)))");
    stmts("p(T).f := 1", "(:= (. (guard p T) f) 1)");
    stmts("p(M.T)^.f := 1", "(:= (. (^ (guard p M.T)) f) 1)");
    stmts("p^(T).f := 1", "(:= (. (guard (^ p) T) f) 1)");
    stmts("p(T)", "(call! p T)");        /* a lone p(T) is left to the checker */
    stmts("p(T)(U)", "(call! (guard p T) U)");
    stmts("a[i](T) := 1", "(:= (guard ([] a i) T) 1)");
    stmts("x := p(T)", "(:= x (call p T))");

    /* expressions */
    stmts("x := a + b * c - d", "(:= x (- (+ a (* b c)) d))");
    stmts("x := a - b - c", "(:= x (- (- a b) c))");
    stmts("x := -a + b", "(:= x (+ (- a) b))");
    stmts("x := +a * b", "(:= x (+ (* a b)))" /* unary binds over the whole term */);
    stmts("x := a DIV b MOD c * d / e & f", "(:= x (& (/ (* (MOD (DIV a b) c) d) e) f))");
    stmts("x := a OR b & c", "(:= x (OR a (& b c)))");
    stmts("x := a < b", "(:= x (< a b))");
    stmts("x := a IN s", "(:= x (IN a s))");
    stmts("x := p IS T", "(:= x (IS p T))");
    stmts("x := ~a & b", "(:= x (& (~ a) b))");
    stmts("x := (a + b) * c", "(:= x (* (+ a b) c))");
    stmts("x := f()", "(:= x (call f))");
    stmts("x := f(a, b[1])", "(:= x (call f a ([] b 1)))");
    stmts("x := {}", "(:= x (set))");
    stmts("x := {1, 3..5, a}", "(:= x (set 1 (.. 3 5) a))");
    stmts("x := NIL", "(:= x NIL)");
    stmts("x := TRUE & ~FALSE", "(:= x (& TRUE (~ FALSE)))");
    stmts("x := \"hi\"", "(:= x \"hi\")");
    stmts("x := \"\"", "(:= x \"\")");
    stmts("x := 1.5E3", "(:= x real(1.5E3))");
    stmts("x := 3.", "(:= x real(3.))");
    stmts("x := 0.0", "(:= x real(0.0))");
    stmts("x := 1.5E+3", "(:= x real(1.5E+3))");
    stmts("x := 25.0E-2", "(:= x real(25.0E-2))");
    stmts("x := -1.5", "(:= x (- real(1.5)))");
    stmts("x := 7FFFFFFFFFFFFFFFH", "(:= x 9223372036854775807)");
    stmts("x := 8000000000000000H", "(:= x -9223372036854775808)");
    stmts("x := 9223372036854775807", "(:= x 9223372036854775807)");
    stmts("x := 0DH", "(:= x 13)");
    stmts("x := 22X", "(:= x chr(34))");
    stmts("(* a (* b *) c *) x := 1", "(:= x 1)");

    /* errors */
    bad("", 1, 1, "expected MODULE, found end of file");
    bad("MODULE M; BEGIN x := f(1).g END M.", 1, 26, "expected END, found '.'");
    bad("MODULE M; VAR x: INTEGER BEGIN END M.", 1, 26, "expected ';', found BEGIN");
    bad("MODULE M; END N.", 1, 15, "the name after END is not M");
    bad("MODULE M; PROCEDURE P; END Q; END M.", 1, 28, "the name after END is not P");
    bad("MODULE M; (* x", 1, 11, "unterminated comment");
    bad("MODULE M; BEGIN x := \"ab END M.", 1, 22, "unterminated string");
    bad("MODULE M; BEGIN CASE x OF 1: y := 1 ELSE y := 2 END END M.", 1, 37,
        "expected '|' or END, found ELSE");
    bad("MODULE M; END M. x", 1, 18, "text after the end of the module");
    bad("MODULE M; END M. (*", 1, 18, "unterminated comment");
    bad("MODULE M; VAR x: INTEGER; CONST c = 1; END M.", 1, 27,
        "CONST is out of order: declarations go CONST, TYPE, VAR, PROCEDURE");
    bad("MODULE M; PROCEDURE P; END P; VAR x: INTEGER; END M.", 1, 31,
        "VAR is out of order: declarations go CONST, TYPE, VAR, PROCEDURE");
    bad("MODULE M; BEGIN x := 1 y := 2 END M.", 1, 24, "expected ';', found identifier");
    bad("MODULE M; BEGIN x := END M.", 1, 22, "expected an expression, found END");
    bad("MODULE M; BEGIN x := 1 +; END M.", 1, 25, "expected an expression, found ';'");
    bad("MODULE M; BEGIN IF x END END M.", 1, 22, "expected THEN, found END");
    bad("MODULE M; BEGIN WHILE x THEN END END M.", 1, 25, "expected DO, found THEN");
    bad("MODULE M; BEGIN FOR i := 1 DO END END M.", 1, 28, "expected TO, found DO");
    bad("MODULE M; BEGIN REPEAT x := 1 END END M.", 1, 31, "expected UNTIL, found END");
    bad("MODULE M; BEGIN x := a[1 END M.", 1, 26, "expected ']', found END");
    bad("MODULE M; BEGIN x := (a END M.", 1, 25, "expected ')', found END");
    bad("MODULE M; TYPE T = 5; END M.", 1, 20, "expected a type, found number");
    bad("MODULE M; TYPE T = ARRAY 3 INTEGER; END M.", 1, 28, "expected OF, found identifier");
    bad("MODULE M; PROCEDURE P; BEGIN RETURN 1; x := 2 END P; END M.", 1, 38,
        "expected END, found ';'");
    bad("MODULE M; PROCEDURE P(x INTEGER); END P; END M.", 1, 25, "expected ':', found identifier");
    bad("MODULE M; PROCEDURE P(x: ARRAY INTEGER); END P; END M.", 1, 32, "expected OF, found identifier");
    bad("MODULE M; PROCEDURE P(x: ARRAY OF RECORD END); END P; END M.", 1, 35,
        "expected identifier, found RECORD");
    bad("MODULE M; BEGIN CASE x OF 1 a END END M.", 1, 29, "expected ':', found identifier");
    bad("MODULE M; BEGIN CASE x OF y + 1: a END END M.", 1, 29, "expected ':', found '+'");
    bad("MODULE M; IMPORT ; END M.", 1, 18, "expected identifier, found ';'");
    bad("MODULE M; CONST a = ; END M.", 1, 21, "expected an expression, found ';'");
    bad("MODULE M; BEGIN 5 END M.", 1, 17, "expected END, found number");
    bad("MODULE M; BEGIN x := 99999999999999999999 END M.", 1, 22, "integer constant too large");
    bad("MODULE M; BEGIN x := 100X END M.", 1, 22, "character constant out of range");
    stmts("x := 100H", "(:= x 256)");
    bad("MODULE M;\n  BEGIN\n    x := $\n  END M.", 3, 10, "unexpected character '$'");
    bad("MODULE M;\nBEGIN\n  x := 1 +\nEND M.", 4, 1, "expected an expression, found END");

    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
