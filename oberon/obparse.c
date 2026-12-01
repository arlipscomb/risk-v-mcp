/* The parser for Oberon-07: recursive descent over the report's grammar, one
 * token of lookahead (plus one place that looks further, see is_guard_ahead).
 * It stops at the first error. See ob.h. */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "ob.h"

/* ---- the arena ---- */

struct ob_block {
    struct ob_block *next;
    size_t used, cap;
};

#define BLOCK_HEADER ((sizeof(struct ob_block) + 15) & ~(size_t)15)
#define BLOCK_SIZE   ((size_t)64 * 1024)

void *ob_alloc(struct ob_arena *a, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (n == 0) {
        n = 16;
    }
    struct ob_block *b = a->blocks;

    if (b == NULL || b->cap - b->used < n) {
        size_t cap = n > BLOCK_SIZE ? n : BLOCK_SIZE;

        b = calloc(1, BLOCK_HEADER + cap);
        if (b == NULL) {
            fprintf(stderr, "obc: out of memory\n");
            abort();
        }
        b->cap = cap;
        b->next = a->blocks;
        a->blocks = b;
    }
    void *p = (unsigned char *)b + BLOCK_HEADER + b->used;

    b->used += n;
    return p;
}

char *ob_strndup(struct ob_arena *a, const char *s, size_t n)
{
    char *d = ob_alloc(a, n + 1);

    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

void ob_arena_free(struct ob_arena *a)
{
    while (a->blocks != NULL) {
        struct ob_block *next = a->blocks->next;

        free(a->blocks);
        a->blocks = next;
    }
}

void ob_unit_free(struct ob_unit *u)
{
    ob_arena_free(&u->arena);
    u->module = NULL;
}

/* ---- parser state and helpers ---- */

struct parser {
    struct ob_scan s;
    struct ob_arena *arena;
    struct ob_error *err;
    int symbols; /* a symbol file: procedures are headings only */
    jmp_buf jb;
};

static void error_at(struct parser *p, int line, int col, const char *fmt, ...)
    __attribute__((noreturn, format(printf, 4, 5)));

static void error_at(struct parser *p, int line, int col, const char *fmt, ...)
{
    va_list ap;

    p->err->line = line;
    p->err->col = col;
    va_start(ap, fmt);
    vsnprintf(p->err->msg, sizeof p->err->msg, fmt, ap);
    va_end(ap);
    longjmp(p->jb, 1);
}

/* Move to the next token; a scanner error is reported as soon as we get there. */
static void next(struct parser *p)
{
    ob_scan_next(&p->s);
    if (p->s.tok == T_ERROR) {
        error_at(p, p->s.tline, p->s.tcol, "%s", p->s.err);
    }
}

static enum ob_tok tok(const struct parser *p)
{
    return p->s.tok;
}

static void expected(struct parser *p, const char *what) __attribute__((noreturn));

static void expected(struct parser *p, const char *what)
{
    error_at(p, p->s.tline, p->s.tcol, "expected %s, found %s", what, ob_tok_name(p->s.tok));
}

static void expect(struct parser *p, enum ob_tok t)
{
    if (p->s.tok != t) {
        expected(p, ob_tok_name(t));
    }
    next(p);
}

static struct ob_node *mk(struct parser *p, enum ob_nkind kind)
{
    struct ob_node *n = ob_alloc(p->arena, sizeof *n);

    n->kind = kind;
    n->line = p->s.tline;
    n->col = p->s.tcol;
    return n;
}

static struct ob_node *mk_at(struct parser *p, enum ob_nkind kind, const struct ob_node *pos)
{
    struct ob_node *n = mk(p, kind);

    n->line = pos->line;
    n->col = pos->col;
    return n;
}

/* The identifier under the cursor, as a string in the arena; moves past it. */
static const char *ident(struct parser *p)
{
    if (p->s.tok != T_IDENT) {
        expected(p, "identifier");
    }
    const char *s = ob_strndup(p->arena, p->s.text, p->s.len);

    next(p);
    return s;
}

/* Append n to a list whose last element is *tail. */
static void append(struct ob_node **head, struct ob_node **tail, struct ob_node *n)
{
    if (*tail == NULL) {
        *head = n;
    } else {
        (*tail)->next = n;
    }
    *tail = n;
}

static struct ob_node *expression(struct parser *p);
static struct ob_node *type(struct parser *p);
static struct ob_node *statements(struct parser *p);
static struct ob_node *declarations(struct parser *p);

/* qualident = [ident "."] ident, as a type name. */
static struct ob_node *qualident(struct parser *p)
{
    struct ob_node *n = mk(p, N_TYPENAME);
    const char *first = ident(p);

    if (tok(p) == T_DOT) {
        next(p);
        n->name2 = first;
        n->name = ident(p);
    } else {
        n->name = first;
    }
    return n;
}

/* ---- expressions ---- */

static struct ob_node *expr_list(struct parser *p)
{
    struct ob_node *head = NULL, *tail = NULL;

    append(&head, &tail, expression(p));
    while (tok(p) == T_COMMA) {
        next(p);
        append(&head, &tail, expression(p));
    }
    return head;
}

/* After a designator: "(" [ExpList] ")". The tree records that there were
 * parentheses, which matters for a call with no arguments. */
static struct ob_node *call_args(struct parser *p, struct ob_node *callee, enum ob_nkind kind)
{
    struct ob_node *n = mk_at(p, kind, callee);

    expect(p, T_LPAREN);
    n->a = callee;
    n->ival = 1;
    if (tok(p) != T_RPAREN) {
        n->b = expr_list(p);
    }
    expect(p, T_RPAREN);
    return n;
}

/* At "(" after a designator: is this a type guard, "(" qualident ")" followed by
 * something that can only continue a designator, or ":="? Then it is a guard for sure.
 * Otherwise it is left to be a call (which the checker may turn into a guard:
 * "p(T)" alone looks exactly like a call with one argument). */
static int is_guard_ahead(const struct parser *p)
{
    struct ob_scan s = p->s;

    ob_scan_next(&s); /* after "(" */
    if (s.tok != T_IDENT) {
        return 0;
    }
    ob_scan_next(&s);
    if (s.tok == T_DOT) {
        ob_scan_next(&s);
        if (s.tok != T_IDENT) {
            return 0;
        }
        ob_scan_next(&s);
    }
    if (s.tok != T_RPAREN) {
        return 0;
    }
    ob_scan_next(&s);
    return s.tok == T_DOT || s.tok == T_LBRACK || s.tok == T_CARET || s.tok == T_LPAREN ||
           s.tok == T_ASSIGN;
}

/* designator = ident {"." ident | "[" ExpList "]" | "^" | "(" qualident ")"}.
 * (A qualified name M.x is a field selection of M here; the checker knows
 * which names are modules.) */
static struct ob_node *designator(struct parser *p)
{
    struct ob_node *n = mk(p, N_IDENT);

    n->name = ident(p);
    for (;;) {
        if (tok(p) == T_DOT) {
            struct ob_node *sel = mk_at(p, N_SELECT, n);

            next(p);
            sel->a = n;
            sel->name = ident(p);
            n = sel;
        } else if (tok(p) == T_LBRACK) {
            struct ob_node *idx = mk_at(p, N_INDEX, n);

            next(p);
            idx->a = n;
            idx->b = expr_list(p);
            expect(p, T_RBRACK);
            n = idx;
        } else if (tok(p) == T_CARET) {
            struct ob_node *d = mk_at(p, N_DEREF, n);

            next(p);
            d->a = n;
            n = d;
        } else if (tok(p) == T_LPAREN && is_guard_ahead(p)) {
            struct ob_node *g = mk_at(p, N_GUARD, n);

            next(p);
            g->a = n;
            g->b = qualident(p);
            expect(p, T_RPAREN);
            n = g;
        } else {
            return n;
        }
    }
}

static struct ob_node *set_expr(struct parser *p)
{
    struct ob_node *n = mk(p, N_SET);
    struct ob_node *tail = NULL;

    expect(p, T_LBRACE);
    if (tok(p) != T_RBRACE) {
        for (;;) {
            struct ob_node *e = mk(p, N_ELEM);

            e->a = expression(p);
            if (tok(p) == T_DOTDOT) {
                next(p);
                e->b = expression(p);
            }
            append(&n->a, &tail, e);
            if (tok(p) != T_COMMA) {
                break;
            }
            next(p);
        }
    }
    expect(p, T_RBRACE);
    return n;
}

static struct ob_node *factor(struct parser *p)
{
    struct ob_node *n;

    switch (tok(p)) {
    case T_INT:
        n = mk(p, N_INT);
        n->ival = p->s.ival;
        next(p);
        return n;
    case T_CHAR:
        n = mk(p, N_CHAR);
        n->ival = p->s.ival;
        next(p);
        return n;
    case T_REAL:
        n = mk(p, N_REAL);
        n->name = ob_strndup(p->arena, p->s.text, p->s.len);
        next(p);
        return n;
    case T_STRING:
        n = mk(p, N_STRING);
        n->name = ob_strndup(p->arena, p->s.text, p->s.len);
        n->len = p->s.len;
        next(p);
        return n;
    case T_NIL:
        n = mk(p, N_NIL);
        next(p);
        return n;
    case T_TRUE:
        n = mk(p, N_TRUE);
        next(p);
        return n;
    case T_FALSE:
        n = mk(p, N_FALSE);
        next(p);
        return n;
    case T_LBRACE:
        return set_expr(p);
    case T_LPAREN:
        next(p);
        n = expression(p);
        expect(p, T_RPAREN);
        return n;
    case T_TILDE:
        n = mk(p, N_UNARY);
        n->op = T_TILDE;
        next(p);
        n->a = factor(p);
        return n;
    case T_IDENT:
        n = designator(p);
        if (tok(p) == T_LPAREN) {
            n = call_args(p, n, N_CALL);
        }
        return n;
    default:
        expected(p, "an expression");
    }
}

static struct ob_node *binary(struct parser *p, enum ob_tok op, struct ob_node *l, struct ob_node *r)
{
    struct ob_node *n = mk_at(p, N_BINARY, l);

    n->op = (int)op;
    n->a = l;
    n->b = r;
    return n;
}

static struct ob_node *term(struct parser *p)
{
    struct ob_node *n = factor(p);

    for (;;) {
        enum ob_tok op = tok(p);

        if (op != T_STAR && op != T_SLASH && op != T_DIV && op != T_MOD && op != T_AMP) {
            return n;
        }
        next(p);
        n = binary(p, op, n, factor(p));
    }
}

static struct ob_node *simple_expression(struct parser *p)
{
    struct ob_node *n;

    if (tok(p) == T_PLUS || tok(p) == T_MINUS) {
        n = mk(p, N_UNARY);
        n->op = (int)tok(p);
        next(p);
        n->a = term(p);
    } else {
        n = term(p);
    }
    for (;;) {
        enum ob_tok op = tok(p);

        if (op != T_PLUS && op != T_MINUS && op != T_OR) {
            return n;
        }
        next(p);
        n = binary(p, op, n, term(p));
    }
}

static struct ob_node *expression(struct parser *p)
{
    struct ob_node *n = simple_expression(p);
    enum ob_tok op = tok(p);

    if (op == T_EQ || op == T_HASH || op == T_LT || op == T_LE || op == T_GT || op == T_GE ||
        op == T_IN || op == T_IS) {
        next(p);
        n = binary(p, op, n, simple_expression(p));
    }
    return n;
}

/* ---- types ---- */

/* identdef = ident ["*"]. Sets the name and the export mark on n. */
static void identdef(struct parser *p, struct ob_node *n)
{
    n->name = ident(p);
    if (tok(p) == T_STAR) {
        n->exported = 1;
        next(p);
    }
}

/* FormalType = {ARRAY OF} qualident. */
static struct ob_node *formal_type(struct parser *p)
{
    if (tok(p) == T_ARRAY) {
        struct ob_node *n = mk(p, N_OPENARRAY);

        next(p);
        expect(p, T_OF);
        n->a = formal_type(p);
        return n;
    }
    return qualident(p);
}

/* FormalParameters = "(" [FPSection {";" FPSection}] ")" [":" qualident].
 * Sets *result, and returns the parameter list. A ';' before ')' is accepted,
 * as Wirth's own compiler does. */
static struct ob_node *formal_parameters(struct parser *p, struct ob_node **result)
{
    struct ob_node *head = NULL, *tail = NULL;

    *result = NULL;
    expect(p, T_LPAREN);
    while (tok(p) == T_VAR || tok(p) == T_IDENT) {
        int is_var = 0;
        struct ob_node *names = NULL, *names_tail = NULL;

        if (tok(p) == T_VAR) {
            is_var = 1;
            next(p);
        }
        for (;;) {
            struct ob_node *n = mk(p, N_FPARAM);

            n->name = ident(p);
            n->is_var = is_var;
            append(&names, &names_tail, n);
            if (tok(p) != T_COMMA) {
                break;
            }
            next(p);
        }
        expect(p, T_COLON);
        struct ob_node *t = formal_type(p);

        for (struct ob_node *n = names; n != NULL;) {
            struct ob_node *after = n->next;

            n->a = t;
            n->next = NULL;
            append(&head, &tail, n);
            n = after;
        }
        if (tok(p) != T_SEMI) {
            break;
        }
        next(p);
    }
    expect(p, T_RPAREN);
    if (tok(p) == T_COLON) {
        next(p);
        *result = qualident(p);
    }
    return head;
}

/* IdentList ":" type, as one node of the given kind per name, all sharing the type. */
static void ident_list_decl(struct parser *p, enum ob_nkind kind,
                            struct ob_node **head, struct ob_node **tail)
{
    struct ob_node *names = NULL, *names_tail = NULL;

    for (;;) {
        struct ob_node *n = mk(p, kind);

        identdef(p, n);
        append(&names, &names_tail, n);
        if (tok(p) != T_COMMA) {
            break;
        }
        next(p);
    }
    expect(p, T_COLON);
    struct ob_node *t = type(p);

    for (struct ob_node *n = names; n != NULL;) {
        struct ob_node *after = n->next;

        n->a = t;
        n->next = NULL;
        append(head, tail, n);
        n = after;
    }
}

static struct ob_node *type(struct parser *p)
{
    struct ob_node *n;

    switch (tok(p)) {
    case T_IDENT:
        return qualident(p);
    case T_ARRAY: {
        struct ob_node *tail = NULL;

        n = mk(p, N_ARRAY);
        next(p);
        append(&n->a, &tail, expression(p));
        while (tok(p) == T_COMMA) {
            next(p);
            append(&n->a, &tail, expression(p));
        }
        expect(p, T_OF);
        n->b = type(p);
        return n;
    }
    case T_RECORD: {
        struct ob_node *tail = NULL;

        n = mk(p, N_RECORD);
        next(p);
        if (tok(p) == T_LPAREN) {
            next(p);
            n->a = qualident(p);
            expect(p, T_RPAREN);
        }
        while (tok(p) == T_IDENT) {
            ident_list_decl(p, N_FIELD, &n->b, &tail);
            if (tok(p) != T_SEMI) {
                break;
            }
            next(p);
        }
        expect(p, T_END);
        return n;
    }
    case T_POINTER:
        n = mk(p, N_POINTER);
        next(p);
        expect(p, T_TO);
        n->a = type(p);
        return n;
    case T_PROCEDURE:
        n = mk(p, N_PROCTYPE);
        next(p);
        if (tok(p) == T_LPAREN) {
            n->a = formal_parameters(p, &n->b);
        }
        return n;
    default:
        expected(p, "a type");
    }
}

/* ---- statements ---- */

static int starts_statement(enum ob_tok t)
{
    return t == T_IDENT || t == T_IF || t == T_CASE || t == T_WHILE || t == T_REPEAT || t == T_FOR;
}

/* StatementSequence for the ones that end a sequence: END ELSE ELSIF UNTIL "|" RETURN. */
static struct ob_node *statement(struct parser *p);

static struct ob_node *statements(struct parser *p)
{
    struct ob_node *head = NULL, *tail = NULL;

    for (;;) {
        struct ob_node *s = statement(p);

        if (s != NULL) {
            append(&head, &tail, s);
        }
        if (tok(p) == T_SEMI) {
            next(p);
            continue;
        }
        if (s != NULL && starts_statement(tok(p))) {
            expected(p, "';'");
        }
        return head;
    }
}

/* One arm of IF or WHILE: expression, then THEN or DO, then statements. */
static struct ob_node *arm(struct parser *p, enum ob_tok keyword)
{
    struct ob_node *n = mk(p, N_ARM);

    n->a = expression(p);
    expect(p, keyword);
    n->b = statements(p);
    return n;
}

static struct ob_node *label(struct parser *p)
{
    struct ob_node *n;

    switch (tok(p)) {
    case T_INT:
        n = mk(p, N_INT);
        n->ival = p->s.ival;
        next(p);
        return n;
    case T_CHAR:
        n = mk(p, N_CHAR);
        n->ival = p->s.ival;
        next(p);
        return n;
    case T_STRING:
        n = mk(p, N_STRING);
        n->name = ob_strndup(p->arena, p->s.text, p->s.len);
        n->len = p->s.len;
        next(p);
        return n;
    case T_IDENT: {
        n = mk(p, N_IDENT);
        n->name = ident(p);
        if (tok(p) == T_DOT) {
            struct ob_node *sel = mk_at(p, N_SELECT, n);

            next(p);
            sel->a = n;
            sel->name = ident(p);
            n = sel;
        }
        return n;
    }
    default:
        expected(p, "a case label");
    }
}

static struct ob_node *statement(struct parser *p)
{
    struct ob_node *n;

    switch (tok(p)) {
    case T_IDENT: {
        struct ob_node *d = designator(p);

        if (tok(p) == T_ASSIGN) {
            n = mk_at(p, N_ASSIGN, d);
            next(p);
            n->a = d;
            n->b = expression(p);
            return n;
        }
        if (tok(p) == T_LPAREN) {
            return call_args(p, d, N_CALLSTMT);
        }
        n = mk_at(p, N_CALLSTMT, d);
        n->a = d;
        return n;
    }
    case T_IF: {
        struct ob_node *tail = NULL;

        n = mk(p, N_IF);
        next(p);
        append(&n->a, &tail, arm(p, T_THEN));
        while (tok(p) == T_ELSIF) {
            next(p);
            append(&n->a, &tail, arm(p, T_THEN));
        }
        if (tok(p) == T_ELSE) {
            next(p);
            n->ival = 1;
            n->b = statements(p);
        }
        expect(p, T_END);
        return n;
    }
    case T_CASE: {
        struct ob_node *tail = NULL;

        n = mk(p, N_CASE);
        next(p);
        n->a = expression(p);
        expect(p, T_OF);
        for (;;) {
            if (tok(p) != T_BAR && tok(p) != T_END) { /* a case may be empty */
                struct ob_node *c = mk(p, N_CASEARM);
                struct ob_node *ltail = NULL;

                for (;;) {
                    struct ob_node *l = mk(p, N_LABEL);

                    l->a = label(p);
                    if (tok(p) == T_DOTDOT) {
                        next(p);
                        l->b = label(p);
                    }
                    append(&c->a, &ltail, l);
                    if (tok(p) != T_COMMA) {
                        break;
                    }
                    next(p);
                }
                expect(p, T_COLON);
                c->b = statements(p);
                append(&n->b, &tail, c);
            }
            if (tok(p) != T_BAR) {
                break;
            }
            next(p);
        }
        if (tok(p) != T_END) {
            expected(p, "'|' or END");
        }
        next(p);
        return n;
    }
    case T_WHILE: {
        struct ob_node *tail = NULL;

        n = mk(p, N_WHILE);
        next(p);
        append(&n->a, &tail, arm(p, T_DO));
        while (tok(p) == T_ELSIF) {
            next(p);
            append(&n->a, &tail, arm(p, T_DO));
        }
        expect(p, T_END);
        return n;
    }
    case T_REPEAT:
        n = mk(p, N_REPEAT);
        next(p);
        n->a = statements(p);
        expect(p, T_UNTIL);
        n->b = expression(p);
        return n;
    case T_FOR:
        n = mk(p, N_FOR);
        next(p);
        n->name = ident(p);
        expect(p, T_ASSIGN);
        n->a = expression(p);
        expect(p, T_TO);
        n->b = expression(p);
        if (tok(p) == T_BY) {
            next(p);
            n->c = expression(p);
        }
        expect(p, T_DO);
        n->d = statements(p);
        expect(p, T_END);
        return n;
    default:
        return NULL; /* the empty statement */
    }
}

/* ---- declarations and modules ---- */

static struct ob_node *procedure(struct parser *p)
{
    struct ob_node *n = mk(p, N_PROC);
    struct ob_node *body;

    expect(p, T_PROCEDURE);
    identdef(p, n);
    if (tok(p) == T_LPAREN) {
        n->a = formal_parameters(p, &n->b);
    }
    if (p->symbols) { /* a heading: there is no body to read; the caller takes the ";" */
        return n;
    }
    expect(p, T_SEMI);

    body = mk(p, N_PROCBODY);
    n->c = body;
    body->a = declarations(p);
    if (tok(p) == T_BEGIN) {
        next(p);
        body->ival = 1;
        body->b = statements(p);
    }
    if (tok(p) == T_RETURN) {
        next(p);
        body->c = expression(p);
    }
    expect(p, T_END);
    if (tok(p) != T_IDENT) {
        expected(p, "the procedure name");
    }
    if (strlen(n->name) != p->s.len || memcmp(n->name, p->s.text, p->s.len) != 0) {
        error_at(p, p->s.tline, p->s.tcol, "the name after END is not %s", n->name);
    }
    next(p);
    return n;
}

/* DeclarationSequence = [CONST {ConstDeclaration ";"}] [TYPE {TypeDeclaration ";"}]
 *                       [VAR {VariableDeclaration ";"}] {ProcedureDeclaration ";"}. */
static struct ob_node *declarations(struct parser *p)
{
    struct ob_node *head = NULL, *tail = NULL;

    if (tok(p) == T_CONST) {
        next(p);
        while (tok(p) == T_IDENT) {
            struct ob_node *n = mk(p, N_CONST);

            identdef(p, n);
            expect(p, T_EQ);
            n->a = expression(p);
            expect(p, T_SEMI);
            append(&head, &tail, n);
        }
    }
    if (tok(p) == T_TYPE) {
        next(p);
        while (tok(p) == T_IDENT) {
            struct ob_node *n = mk(p, N_TYPE);

            identdef(p, n);
            expect(p, T_EQ);
            n->a = type(p);
            expect(p, T_SEMI);
            append(&head, &tail, n);
        }
    }
    if (tok(p) == T_VAR) {
        next(p);
        while (tok(p) == T_IDENT) {
            ident_list_decl(p, N_VAR, &head, &tail);
            expect(p, T_SEMI);
        }
    }
    while (tok(p) == T_PROCEDURE) {
        append(&head, &tail, procedure(p));
        expect(p, T_SEMI);
    }
    if (tok(p) == T_CONST || tok(p) == T_TYPE || tok(p) == T_VAR) {
        error_at(p, p->s.tline, p->s.tcol,
                 "%s is out of order: declarations go CONST, TYPE, VAR, PROCEDURE",
                 ob_tok_name(tok(p)));
    }
    return head;
}

static struct ob_node *module(struct parser *p)
{
    struct ob_node *m = mk(p, N_MODULE);

    expect(p, T_MODULE);
    m->name = ident(p);
    expect(p, T_SEMI);

    if (tok(p) == T_IMPORT) {
        struct ob_node *tail = NULL;

        next(p);
        for (;;) {
            struct ob_node *n = mk(p, N_IMPORT);
            const char *first = ident(p);

            if (tok(p) == T_ASSIGN) { /* alias := Module */
                next(p);
                n->name2 = first;
                n->name = ident(p);
            } else {
                n->name = first;
            }
            append(&m->a, &tail, n);
            if (tok(p) != T_COMMA) {
                break;
            }
            next(p);
        }
        expect(p, T_SEMI);
    }

    m->b = declarations(p);
    if (tok(p) == T_BEGIN) {
        next(p);
        m->ival = 1;
        m->c = statements(p);
    }
    expect(p, T_END);
    if (tok(p) != T_IDENT) {
        expected(p, "the module name");
    }
    if (strlen(m->name) != p->s.len || memcmp(m->name, p->s.text, p->s.len) != 0) {
        error_at(p, p->s.tline, p->s.tcol, "the name after END is not %s", m->name);
    }
    next(p);
    if (tok(p) != T_DOT) {
        expected(p, "'.'");
    }
    ob_scan_next(&p->s); /* the last token: an error here would be about text after the end */
    if (p->s.tok == T_ERROR) {
        error_at(p, p->s.tline, p->s.tcol, "%s", p->s.err);
    }
    if (tok(p) != T_EOF) {
        error_at(p, p->s.tline, p->s.tcol, "text after the end of the module");
    }
    return m;
}

static int parse_text(const char *src, struct ob_unit *u, struct ob_error *err, int symbols)
{
    struct parser p;

    memset(u, 0, sizeof *u);
    memset(err, 0, sizeof *err);
    p.arena = &u->arena;
    p.err = err;
    p.symbols = symbols;
    if (setjmp(p.jb) != 0) {
        ob_arena_free(&u->arena);
        u->module = NULL;
        return -1;
    }
    ob_scan_init(&p.s, src);
    if (p.s.tok == T_ERROR) {
        error_at(&p, p.s.tline, p.s.tcol, "%s", p.s.err);
    }
    u->module = module(&p);
    return 0;
}

int ob_parse(const char *src, struct ob_unit *u, struct ob_error *err)
{
    return parse_text(src, u, err, 0);
}

int ob_parse_symbols(const char *src, struct ob_unit *u, struct ob_error *err)
{
    return parse_text(src, u, err, 1);
}
