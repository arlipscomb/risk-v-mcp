/* The checker: scopes, constants, types and the rules of Oberon-07 (see DESIGN.md).
 *
 * One pass over the tree, in declaration order, since Oberon requires names to be
 * declared before use (a pointer may name its target further down the same TYPE
 * section; those are fixed up at the end of the section). It stops at the first error.
 *
 * What it adds to the tree:
 *   - every expression node has type; constants have is_const and cval (a string
 *     constant keeps its text in name/len); designators have lv (0 not a variable,
 *     1 variable, 2 read-only variable: an imported one);
 *   - every declaration node has obj; a name in an expression has obj;
 *   - a qualified name M.x becomes an N_IDENT with name2 = M and obj set;
 *   - p.f and p[i] on a pointer get an explicit N_DEREF inserted;
 *   - a[i, j] becomes a[i][j];
 *   - p(T) that parses as a call becomes an N_GUARD;
 *   - a one-character string used as a CHAR becomes an N_CHAR;
 *   - calls of standard procedures have obj = the O_STD object (stdid says which).
 */

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "ob.h"

/* ---- the predeclared world ---- */

struct ob_type ob_ty_bool = {.kind = TY_BOOL, .name = "BOOLEAN", .size = 1, .align = 1};
struct ob_type ob_ty_char = {.kind = TY_CHAR, .name = "CHAR", .size = 1, .align = 1};
struct ob_type ob_ty_byte = {.kind = TY_BYTE, .name = "BYTE", .size = 1, .align = 1};
struct ob_type ob_ty_int = {.kind = TY_INT, .name = "INTEGER", .size = 8, .align = 8};
struct ob_type ob_ty_set = {.kind = TY_SET, .name = "SET", .size = 8, .align = 8};
struct ob_type ob_ty_real = {.kind = TY_REAL, .name = "REAL", .size = 8, .align = 8};
struct ob_type ob_ty_nil = {.kind = TY_NIL, .name = "NIL", .size = 8, .align = 8};

#define TYP(n, t) {.kind = O_TYPE, .name = n, .type = &t}
#define STD(n, id) {.kind = O_STD, .name = n, .stdid = id}

static struct ob_obj universe[] = {
    TYP("BOOLEAN", ob_ty_bool), TYP("CHAR", ob_ty_char), TYP("BYTE", ob_ty_byte),
    TYP("INTEGER", ob_ty_int), TYP("SET", ob_ty_set), TYP("REAL", ob_ty_real),
    STD("ABS", S_ABS), STD("ODD", S_ODD), STD("LEN", S_LEN), STD("LSL", S_LSL),
    STD("ASR", S_ASR), STD("ROR", S_ROR), STD("FLOOR", S_FLOOR), STD("FLT", S_FLT),
    STD("ORD", S_ORD), STD("CHR", S_CHR), STD("INC", S_INC), STD("DEC", S_DEC),
    STD("INCL", S_INCL), STD("EXCL", S_EXCL), STD("NEW", S_NEW), STD("ASSERT", S_ASSERT),
    STD("PACK", S_PACK), STD("UNPK", S_UNPK), STD("COPY", S_COPY),
};

/* ---- checker state ---- */

struct scope {
    struct ob_obj *first, *last;
    struct scope *outer;
    int level;
};

struct pending { /* a pointer type whose target is declared further down */
    struct ob_type *t;
    const struct ob_node *at;
    struct pending *next;
};

struct checker {
    struct ob_arena *arena;
    struct ob_error *err;
    jmp_buf jb;
    ob_find_module_fn find;
    void *ctx;
    struct scope *scope;
    struct ob_node *module;
    struct ob_type *result; /* result type of the procedure being checked (NULL: none) */
    struct pending *fwd;
};

static void error_at(struct checker *c, const struct ob_node *at, const char *fmt, ...)
    __attribute__((noreturn, format(printf, 3, 4)));

static void error_at(struct checker *c, const struct ob_node *at, const char *fmt, ...)
{
    va_list ap;

    c->err->line = at->line;
    c->err->col = at->col;
    va_start(ap, fmt);
    vsnprintf(c->err->msg, sizeof c->err->msg, fmt, ap);
    va_end(ap);
    longjmp(c->jb, 1);
}

/* ---- types: names for messages, identity, compatibility ---- */

void ob_type_text(const struct ob_type *t, char *buf, size_t n)
{
    char inner[48];

    if (t == NULL) {
        snprintf(buf, n, "nothing");
    } else if (t->name != NULL) {
        snprintf(buf, n, "%s", t->name);
    } else if (t->kind == TY_ARRAY) {
        ob_type_text(t->base, inner, sizeof inner);
        if (t->len < 0) {
            snprintf(buf, n, "ARRAY OF %s", inner);
        } else {
            snprintf(buf, n, "ARRAY %lld OF %s", (long long)t->len, inner);
        }
    } else if (t->kind == TY_POINTER) {
        ob_type_text(t->base, inner, sizeof inner);
        snprintf(buf, n, "POINTER TO %s", inner);
    } else if (t->kind == TY_RECORD) {
        snprintf(buf, n, "RECORD");
    } else if (t->kind == TY_PROC) {
        snprintf(buf, n, "PROCEDURE");
    } else if (t->kind == TY_STRING) {
        snprintf(buf, n, "string of %lld", (long long)t->len);
    } else {
        snprintf(buf, n, "type");
    }
}

/* A type for use inside one message: four rotating buffers. */
static const char *tn(const struct ob_type *t)
{
    static char bufs[4][56];
    static int next;
    char *b = bufs[next++ & 3];

    ob_type_text(t, b, sizeof bufs[0]);
    return b;
}

static int is_int(const struct ob_type *t)
{
    return t->kind == TY_INT || t->kind == TY_BYTE;
}

/* A REAL constant is kept in the cval field as the 64 bits of the IEEE double. */
static double real_of(int64_t v)
{
    double d;

    memcpy(&d, &v, sizeof d);
    return d;
}

static int64_t bits_of(double d)
{
    int64_t v;

    memcpy(&v, &d, sizeof v);
    return v;
}

static int is_real(const struct ob_type *t)
{
    return t->kind == TY_REAL;
}

static int is_open(const struct ob_type *t)
{
    return t->kind == TY_ARRAY && t->len < 0;
}

static int is_char_array(const struct ob_type *t)
{
    return t->kind == TY_ARRAY && t->base->kind == TY_CHAR;
}

static int proc_equal(const struct ob_type *a, const struct ob_type *b);

/* "Equal types": the same type, or open arrays of equal elements, or procedure types
 * with equal parameter lists. */
static int type_equal(const struct ob_type *a, const struct ob_type *b)
{
    if (a == b) {
        return 1;
    }
    if (a->kind == TY_ARRAY && b->kind == TY_ARRAY && is_open(a) && is_open(b)) {
        return type_equal(a->base, b->base);
    }
    if (a->kind == TY_PROC && b->kind == TY_PROC) {
        return proc_equal(a, b);
    }
    return 0;
}

static int proc_equal(const struct ob_type *a, const struct ob_type *b)
{
    const struct ob_obj *p = a->fields, *q = b->fields;

    if ((a->base == NULL) != (b->base == NULL) ||
        (a->base != NULL && !type_equal(a->base, b->base))) {
        return 0;
    }
    for (; p != NULL && q != NULL; p = p->next, q = q->next) {
        if (p->is_var != q->is_var || !type_equal(p->type, q->type)) {
            return 0;
        }
    }
    return p == NULL && q == NULL;
}

/* a extends b: records by the chain of base types, pointers by their targets. */
static int type_extends(const struct ob_type *a, const struct ob_type *b)
{
    if (a == b) {
        return 1;
    }
    if (a->kind == TY_POINTER && b->kind == TY_POINTER) {
        return a->base != NULL && b->base != NULL && type_extends(a->base, b->base);
    }
    if (a->kind == TY_RECORD && b->kind == TY_RECORD) {
        for (a = a->base; a != NULL; a = a->base) {
            if (a == b) {
                return 1;
            }
        }
    }
    return 0;
}

/* ---- scopes ---- */

static struct ob_obj *scope_find(const struct scope *s, const char *name)
{
    for (struct ob_obj *o = s->first; o != NULL; o = o->snext) {
        if (strcmp(o->name, name) == 0) {
            return o;
        }
    }
    return NULL;
}

static struct ob_obj *lookup(const struct checker *c, const char *name)
{
    for (const struct scope *s = c->scope; s != NULL; s = s->outer) {
        struct ob_obj *o = scope_find(s, name);

        if (o != NULL) {
            return o;
        }
    }
    for (size_t i = 0; i < sizeof universe / sizeof universe[0]; i++) {
        if (strcmp(universe[i].name, name) == 0) {
            return &universe[i];
        }
    }
    return NULL;
}

static struct ob_obj *new_obj(struct checker *c, enum ob_okind kind, const char *name,
                              struct ob_type *type)
{
    struct ob_obj *o = ob_alloc(c->arena, sizeof *o);

    o->kind = kind;
    o->name = name;
    o->type = type;
    o->home = c->module;
    return o;
}

static struct ob_type *new_type(struct checker *c, enum ob_tkind kind)
{
    struct ob_type *t = ob_alloc(c->arena, sizeof *t);

    t->kind = kind;
    t->home = c->module;
    t->size = t->align = 8;
    return t;
}

static void declare(struct checker *c, struct ob_obj *o, const struct ob_node *at)
{
    if (scope_find(c->scope, o->name) != NULL) {
        error_at(c, at, "%s is already declared", o->name);
    }
    if (o->exported && c->scope->level != 0) {
        error_at(c, at, "only names declared at module level can be exported");
    }
    o->level = c->scope->level;
    o->snext = NULL;
    if (c->scope->last == NULL) {
        c->scope->first = o;
    } else {
        c->scope->last->snext = o;
    }
    c->scope->last = o;
}

/* M.name: an object of an imported module. */
static struct ob_obj *module_member(struct checker *c, const struct ob_obj *mod,
                                    const char *name, const struct ob_node *at)
{
    for (struct ob_obj *o = mod->members; o != NULL; o = o->snext) {
        if (strcmp(o->name, name) == 0) {
            if (!o->exported) {
                error_at(c, at, "%s is not exported by %s", name, mod->name);
            }
            return o;
        }
    }
    error_at(c, at, "module %s has no %s", mod->name, name);
}

/* ---- constants and the checker's entry points that call each other ---- */

static void expr(struct checker *c, struct ob_node *n);
static struct ob_type *resolve_type(struct checker *c, struct ob_node *n);
static void statements(struct checker *c, struct ob_node *list);
static void declarations(struct checker *c, struct ob_node *list);

static int64_t const_int(struct checker *c, struct ob_node *n)
{
    expr(c, n);
    if (!n->is_const || !is_int(n->type)) {
        error_at(c, n, "a constant INTEGER expression is expected");
    }
    return n->cval;
}

static int is_str1(const struct ob_node *n)
{
    return n->is_const && n->type->kind == TY_STRING && n->type->len == 1;
}

/* Turn a one-character string constant into a CHAR constant, in place. */
static void to_char(struct ob_node *n)
{
    n->kind = N_CHAR;
    n->ival = (unsigned char)n->name[0];
    n->cval = n->ival;
    n->type = &ob_ty_char;
}

static struct ob_node *as_typename(struct checker *c, struct ob_node *n)
{
    if (n->kind == N_TYPENAME) {
        return n;
    }
    if (n->kind == N_IDENT && n->name2 == NULL && n->obj == NULL) {
        n->kind = N_TYPENAME;
        return n;
    }
    if (n->kind == N_SELECT && n->a->kind == N_IDENT && n->a->name2 == NULL &&
        n->a->obj == NULL) {
        n->kind = N_TYPENAME;
        n->name2 = n->a->name;
        n->a = NULL;
        return n;
    }
    error_at(c, n, "a type name is expected");
}

/* ---- types ---- */

static struct ob_obj *find_field(const struct ob_type *rec, const char *name)
{
    for (; rec != NULL; rec = rec->base) {
        for (struct ob_obj *f = rec->fields; f != NULL; f = f->next) {
            if (strcmp(f->name, name) == 0) {
                return f;
            }
        }
    }
    return NULL;
}

static struct ob_type *make_array(struct checker *c, struct ob_node *lens, struct ob_node *elem)
{
    int64_t len, es;
    struct ob_type *inner, *t;

    if (lens == NULL) {
        return resolve_type(c, elem);
    }
    len = const_int(c, lens);
    if (len <= 0) {
        error_at(c, lens, "an array length must be positive");
    }
    inner = make_array(c, lens->next, elem);
    es = inner->size;
    if (es != 0 && len > ((int64_t)1 << 31) / es) {
        error_at(c, lens, "the array is too large");
    }
    t = new_type(c, TY_ARRAY);
    t->base = inner;
    t->len = len;
    t->size = len * es;
    t->align = inner->align;
    return t;
}

static struct ob_obj *build_params(struct checker *c, struct ob_node *list)
{
    struct ob_obj *head = NULL, *tail = NULL;

    for (struct ob_node *f = list; f != NULL; f = f->next) {
        struct ob_obj *o = new_obj(c, O_PARAM, f->name, resolve_type(c, f->a));

        o->is_var = f->is_var;
        o->decl = f;
        f->obj = o;
        f->type = o->type;
        if (tail == NULL) {
            head = o;
        } else {
            tail->next = o;
        }
        tail = o;
    }
    return head;
}

static struct ob_type *result_type(struct checker *c, struct ob_node *r)
{
    struct ob_type *t;

    if (r == NULL) {
        return NULL;
    }
    t = resolve_type(c, r);
    if (t->kind == TY_RECORD || t->kind == TY_ARRAY) {
        error_at(c, r, "a function cannot return a record or an array");
    }
    return t;
}

static struct ob_type *resolve_record(struct checker *c, struct ob_node *n)
{
    struct ob_type *t = new_type(c, TY_RECORD);
    int64_t off = 0;

    n->type = t; /* so that nothing below can see it half built twice */
    t->align = 1;
    if (n->a != NULL) {
        struct ob_type *b = resolve_type(c, n->a);

        if (b->kind != TY_RECORD) {
            error_at(c, n->a, "the base of a record must be a record type");
        }
        t->base = b;
        off = b->size;
        t->align = b->align;
    }
    struct ob_obj *tail = NULL;

    for (struct ob_node *f = n->b; f != NULL; f = f->next) {
        struct ob_type *ft = resolve_type(c, f->a);
        struct ob_obj *o = new_obj(c, O_FIELD, f->name, ft);

        o->exported = f->exported;
        o->decl = f;
        if (find_field(t, f->name) != NULL) {
            error_at(c, f, "field %s is already declared", f->name);
        }
        off = (off + ft->align - 1) & ~(ft->align - 1);
        o->val = off;
        off += ft->size;
        if (ft->align > t->align) {
            t->align = ft->align;
        }
        f->obj = o;
        f->type = ft;
        if (tail == NULL) {
            t->fields = o;
        } else {
            tail->next = o;
        }
        tail = o;
    }
    t->size = (off + t->align - 1) & ~(t->align - 1);
    return t;
}

static struct ob_type *resolve_pointer(struct checker *c, struct ob_node *n)
{
    struct ob_type *t = new_type(c, TY_POINTER);
    struct ob_node *target = n->a;

    n->type = t;
    if (target->kind == N_TYPENAME && target->name2 == NULL &&
        lookup(c, target->name) == NULL) {
        /* the target is declared further down this TYPE section */
        struct pending *p = ob_alloc(c->arena, sizeof *p);

        t->fwd_name = target->name;
        p->t = t;
        p->at = target;
        p->next = c->fwd;
        c->fwd = p;
        return t;
    }
    t->base = resolve_type(c, target);
    if (t->base->kind != TY_RECORD && t->base->kind != TY_ARRAY) {
        error_at(c, target, "a pointer must point to a record or an array");
    }
    if (is_open(t->base)) {
        error_at(c, target, "a pointer must point to a record or an array");
    }
    return t;
}

static struct ob_type *resolve_type(struct checker *c, struct ob_node *n)
{
    struct ob_type *t;

    if (n->type != NULL) {
        return n->type;
    }
    switch (n->kind) {
    case N_TYPENAME: {
        struct ob_obj *o;

        if (n->name2 != NULL) {
            struct ob_obj *m = lookup(c, n->name2);

            if (m == NULL) {
                error_at(c, n, "undefined identifier %s", n->name2);
            }
            if (m->kind != O_MODULE) {
                error_at(c, n, "%s is not a module", n->name2);
            }
            o = module_member(c, m, n->name, n);
        } else {
            o = lookup(c, n->name);
            if (o == NULL) {
                error_at(c, n, "undefined identifier %s", n->name);
            }
        }
        if (o->kind != O_TYPE) {
            error_at(c, n, "%s is not a type", n->name);
        }
        t = o->type;
        break;
    }
    case N_ARRAY:
        t = make_array(c, n->a, n->b);
        break;
    case N_OPENARRAY:
        t = new_type(c, TY_ARRAY);
        t->base = resolve_type(c, n->a);
        t->len = -1;
        t->size = 0;
        t->align = t->base->align;
        break;
    case N_RECORD:
        t = resolve_record(c, n);
        break;
    case N_POINTER:
        t = resolve_pointer(c, n);
        break;
    case N_PROCTYPE:
        t = new_type(c, TY_PROC);
        t->fields = build_params(c, n->a);
        t->base = result_type(c, n->b);
        break;
    default:
        error_at(c, n, "a type is expected");
    }
    n->type = t;
    return t;
}

/* At the end of a TYPE section: the targets pointers were waiting for. */
static void resolve_pending(struct checker *c)
{
    struct pending *p = c->fwd;

    c->fwd = NULL;
    for (; p != NULL; p = p->next) {
        struct ob_obj *o = scope_find(c->scope, p->t->fwd_name);

        if (o == NULL) {
            error_at(c, p->at, "undefined identifier %s", p->t->fwd_name);
        }
        if (o->kind != O_TYPE) {
            error_at(c, p->at, "%s is not a type", p->t->fwd_name);
        }
        if ((o->type->kind != TY_RECORD && o->type->kind != TY_ARRAY) || is_open(o->type)) {
            error_at(c, p->at, "a pointer must point to a record or an array");
        }
        p->t->base = o->type;
        p->t->fwd_name = NULL;
    }
}

/* ---- compatibility of values ---- */

/* A procedure may be used as a value only if it is declared at module level. */
static void proc_value_ok(struct checker *c, const struct ob_node *e)
{
    if (e->kind == N_IDENT && e->obj != NULL && e->obj->kind == O_PROC && e->obj->level != 0) {
        error_at(c, e, "a local procedure cannot be used as a value");
    }
}

/* An open-array formal type against an actual array: the same number of dimensions
 * and equal element types. */
static int open_compat(const struct ob_type *ft, const struct ob_type *at)
{
    while (ft->kind == TY_ARRAY && is_open(ft)) {
        if (at->kind != TY_ARRAY) {
            return 0;
        }
        ft = ft->base;
        at = at->base;
    }
    return type_equal(ft, at);
}

/* Is the value e assignable to a variable of type tv? A one-character string meeting
 * a CHAR becomes a CHAR constant; a constant that does not fit a BYTE is an error. */
static int compat(struct checker *c, struct ob_type *tv, struct ob_node *e)
{
    struct ob_type *te = e->type;

    if (tv == te) {
        if (tv->kind == TY_PROC) {
            proc_value_ok(c, e);
        }
        return !is_open(tv);
    }
    switch (tv->kind) {
    case TY_INT:
        return te->kind == TY_BYTE;
    case TY_BYTE:
        if (te->kind != TY_INT) {
            return 0;
        }
        if (e->is_const && (e->cval < 0 || e->cval > 255)) {
            error_at(c, e, "the constant %lld does not fit a BYTE", (long long)e->cval);
        }
        return 1;
    case TY_CHAR:
        if (is_str1(e)) {
            to_char(e);
            return 1;
        }
        return 0;
    case TY_RECORD:
        return te->kind == TY_RECORD && type_extends(te, tv);
    case TY_POINTER:
        return te->kind == TY_NIL || (te->kind == TY_POINTER && type_extends(te, tv));
    case TY_PROC:
        if (te->kind == TY_NIL) {
            return 1;
        }
        if (te->kind == TY_PROC && proc_equal(tv, te)) {
            proc_value_ok(c, e);
            return 1;
        }
        return 0;
    case TY_ARRAY:
        if (is_open(tv)) {
            return 0;
        }
        if (te->kind == TY_STRING) {
            return tv->base->kind == TY_CHAR && te->len + 1 <= tv->len;
        }
        return te->kind == TY_ARRAY && is_open(te) && open_compat(te, tv);
    default:
        return 0;
    }
}

static void need_var(struct checker *c, const struct ob_node *n)
{
    if (n->lv == 2) {
        error_at(c, n, "an imported variable is read-only");
    }
    if (n->lv != 1) {
        error_at(c, n, "a variable is expected");
    }
}

static void need_bool(struct checker *c, const struct ob_node *n, const char *what)
{
    if (n->type->kind != TY_BOOL) {
        error_at(c, n, "%s must be BOOLEAN, found %s", what, tn(n->type));
    }
}

static void need_int(struct checker *c, const struct ob_node *n, const char *what)
{
    if (!is_int(n->type)) {
        error_at(c, n, "%s must be INTEGER, found %s", what, tn(n->type));
    }
}

static void need_real(struct checker *c, const struct ob_node *n, const char *what)
{
    if (!is_real(n->type)) {
        error_at(c, n, "%s must be REAL, found %s", what, tn(n->type));
    }
}

/* ---- constant arithmetic ---- */

static int64_t add64(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
static int64_t sub64(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }
static int64_t mul64(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)b); }

/* DIV and MOD for a positive divisor: the quotient rounds down, the remainder is >= 0. */
static int64_t div64(int64_t x, int64_t y)
{
    int64_t q = x / y;

    return (x % y < 0) ? q - 1 : q;
}

static int64_t mod64(int64_t x, int64_t y)
{
    int64_t r = x % y;

    return r < 0 ? r + y : r;
}

static int64_t lsl64(int64_t x, int64_t n) { return (int64_t)((uint64_t)x << (n & 63)); }

static int64_t asr64(int64_t x, int64_t n)
{
    n &= 63;
    return x < 0 ? ~((~x) >> n) : x >> n;
}

static int64_t ror64(int64_t x, int64_t n)
{
    uint64_t u = (uint64_t)x;

    n &= 63;
    return (int64_t)(n == 0 ? u : (u >> n) | (u << (64 - n)));
}

/* ---- expressions ---- */

static int count(const struct ob_node *l)
{
    int k = 0;

    for (; l != NULL; l = l->next) {
        k++;
    }
    return k;
}

/* A name: bind the node to an object. */
static void bind(struct checker *c, struct ob_node *n, struct ob_obj *o)
{
    n->obj = o;
    switch (o->kind) {
    case O_CONST:
        n->type = o->type;
        n->is_const = 1;
        n->cval = o->val;
        if (o->cnode != NULL) {
            n->name = o->cnode->name;
            n->len = o->cnode->len;
        }
        break;
    case O_VAR:
    case O_PARAM:
        n->type = o->type;
        n->lv = (o->home == c->module) ? 1 : 2;
        break;
    case O_PROC:
        n->type = o->type;
        break;
    case O_TYPE:
        error_at(c, n, "%s is a type, not a value", o->name);
    case O_STD:
        error_at(c, n, "%s is a standard procedure; it must be called", o->name);
    case O_MODULE:
        error_at(c, n, "%s is a module; a name inside it is expected", o->name);
    default:
        error_at(c, n, "%s cannot be used here", o->name);
    }
}

static struct ob_node *mk_deref(struct checker *c, struct ob_node *base)
{
    struct ob_node *d = ob_alloc(c->arena, sizeof *d);

    d->kind = N_DEREF;
    d->line = base->line;
    d->col = base->col;
    d->a = base;
    d->type = base->type->base;
    d->lv = 1;
    return d;
}

/* p.f, p[i] with p a pointer: make the dereference explicit. */
static struct ob_node *auto_deref(struct checker *c, struct ob_node *base)
{
    if (base->type->kind == TY_POINTER) {
        return mk_deref(c, base);
    }
    return base;
}

static void select_field(struct checker *c, struct ob_node *n)
{
    struct ob_obj *m = NULL;
    struct ob_obj *f;
    struct ob_type *t;

    if (n->a->kind == N_IDENT && n->a->name2 == NULL) {
        m = lookup(c, n->a->name);
        if (m != NULL && m->kind == O_MODULE) {
            struct ob_obj *o = module_member(c, m, n->name, n);

            n->kind = N_IDENT;
            n->name2 = n->a->name;
            n->a = NULL;
            bind(c, n, o);
            return;
        }
    }
    expr(c, n->a);
    n->a = auto_deref(c, n->a);
    t = n->a->type;
    if (t->kind != TY_RECORD) {
        error_at(c, n, "%s has no fields", tn(n->a->type));
    }
    f = find_field(t, n->name);
    if (f == NULL) {
        error_at(c, n, "%s has no field %s", tn(t), n->name);
    }
    if (f->home != c->module && !f->exported) {
        error_at(c, n, "field %s is not exported", n->name);
    }
    n->obj = f;
    n->type = f->type;
    n->lv = n->a->lv;
}

static void index_one(struct checker *c, struct ob_node *n, struct ob_node *base,
                      struct ob_node *ix)
{
    struct ob_type *t;

    n->kind = N_INDEX;
    n->a = auto_deref(c, base);
    n->b = ix;
    ix->next = NULL;
    t = n->a->type;
    if (t->kind != TY_ARRAY) {
        error_at(c, n, "%s cannot be indexed", tn(t));
    }
    expr(c, ix);
    need_int(c, ix, "an array index");
    if (!is_open(t) && ix->is_const && (ix->cval < 0 || ix->cval >= t->len)) {
        error_at(c, ix, "the index %lld is out of range 0..%lld", (long long)ix->cval,
                 (long long)t->len - 1);
    }
    n->type = t->base;
    n->lv = n->a->lv;
}

static void index_expr(struct checker *c, struct ob_node *n)
{
    struct ob_node *ixs = n->b;
    struct ob_node *base = n->a;

    expr(c, base);
    while (ixs->next != NULL) { /* a[i, j] is a[i][j] */
        struct ob_node *rest = ixs->next;
        struct ob_node *inner = ob_alloc(c->arena, sizeof *inner);

        inner->line = n->line;
        inner->col = n->col;
        index_one(c, inner, base, ixs);
        base = inner;
        ixs = rest;
    }
    index_one(c, n, base, ixs);
}

/* "v IS T" and the guard v(T): v must be a pointer, or a VAR parameter of record
 * type; T must extend its type. Returns T. */
static struct ob_type *type_test_target(struct checker *c, struct ob_node *v, struct ob_node *tn_)
{
    struct ob_type *t, *vt = v->type;

    if (vt->kind == TY_RECORD) {
        if (!(v->kind == N_IDENT && v->obj != NULL && v->obj->kind == O_PARAM && v->obj->is_var)) {
            error_at(c, v, "a record can be tested only through a VAR parameter");
        }
    } else if (vt->kind != TY_POINTER) {
        error_at(c, v, "%s cannot be type-tested", tn(vt));
    }
    t = resolve_type(c, as_typename(c, tn_));
    if (!type_extends(t, vt)) {
        error_at(c, tn_, "%s is not an extension of %s", tn(t), tn(vt));
    }
    return t;
}

static void guard(struct checker *c, struct ob_node *n)
{
    n->type = type_test_target(c, n->a, n->b);
    n->lv = n->a->lv;
}

static void check_arg(struct checker *c, const struct ob_obj *formal, struct ob_node *a, int i)
{
    struct ob_type *ft = formal->type;

    expr(c, a);
    if (formal->is_var) {
        int ok;

        if (a->lv == 2) {
            error_at(c, a, "argument %d: an imported variable is read-only", i);
        }
        if (a->lv != 1) {
            error_at(c, a, "argument %d must be a variable (the parameter is VAR)", i);
        }
        if (is_open(ft)) {
            ok = a->type->kind == TY_ARRAY && open_compat(ft, a->type);
        } else if (ft->kind == TY_RECORD) {
            ok = a->type->kind == TY_RECORD && type_extends(a->type, ft);
        } else {
            ok = type_equal(ft, a->type);
        }
        if (!ok) {
            error_at(c, a, "argument %d: expected %s, found %s", i, tn(ft), tn(a->type));
        }
        return;
    }
    if (is_open(ft)) {
        if (a->type->kind == TY_STRING && ft->base->kind == TY_CHAR) {
            return;
        }
        if (a->type->kind != TY_ARRAY || !open_compat(ft, a->type)) {
            error_at(c, a, "argument %d: expected %s, found %s", i, tn(ft), tn(a->type));
        }
        return;
    }
    if (!compat(c, ft, a)) {
        error_at(c, a, "argument %d: expected %s, found %s", i, tn(ft), tn(a->type));
    }
}

static void check_args(struct checker *c, struct ob_node *call, const struct ob_type *proc)
{
    const struct ob_obj *f = proc->fields;
    struct ob_node *a = call->b;
    int i = 1;

    for (; f != NULL; f = f->next, i++) {
        if (a == NULL) {
            error_at(c, call, "too few arguments");
        }
        check_arg(c, f, a, i);
        a = a->next;
    }
    if (a != NULL) {
        error_at(c, a, "too many arguments");
    }
}

static void arity(struct checker *c, struct ob_node *n, const char *name, int lo, int hi)
{
    int k = count(n->b);

    if (k < lo || k > hi) {
        error_at(c, n, "wrong number of arguments to %s", name);
    }
}

static void std_call(struct checker *c, struct ob_node *n, struct ob_obj *o, int stmt)
{
    struct ob_node *a1 = n->b;
    struct ob_node *a2 = a1 != NULL ? a1->next : NULL;
    const char *nm = o->name;
    int is_func = o->stdid <= S_CHR;

    n->obj = o;
    n->a->obj = o;
    if (is_func && stmt) {
        error_at(c, n, "%s is a function; its value cannot be discarded", nm);
    }
    if (!is_func && !stmt) {
        error_at(c, n, "%s is a procedure and has no value", nm);
    }
    switch (o->stdid) {
    case S_FLOOR:
        arity(c, n, nm, 1, 1);
        expr(c, a1);
        need_real(c, a1, "the argument");
        n->type = &ob_ty_int;
        n->is_const = a1->is_const;
        if (a1->is_const) {
            double f = floor(real_of(a1->cval));

            if (!(f >= -9223372036854775808.0 && f < 9223372036854775808.0)) {
                error_at(c, a1, "FLOOR of this constant does not fit an INTEGER");
            }
            n->cval = (int64_t)f;
        }
        break;
    case S_FLT:
        arity(c, n, nm, 1, 1);
        expr(c, a1);
        need_int(c, a1, "the argument");
        n->type = &ob_ty_real;
        n->is_const = a1->is_const;
        if (a1->is_const) {
            n->cval = bits_of((double)a1->cval);
        }
        break;
    case S_PACK:
        arity(c, n, nm, 2, 2);
        expr(c, a1);
        need_var(c, a1);
        if (!is_real(a1->type)) {
            error_at(c, a1, "PACK needs a REAL variable, found %s", tn(a1->type));
        }
        expr(c, a2);
        need_int(c, a2, "the exponent");
        break;
    case S_UNPK:
        arity(c, n, nm, 2, 2);
        expr(c, a1);
        need_var(c, a1);
        if (!is_real(a1->type)) {
            error_at(c, a1, "UNPK needs a REAL variable, found %s", tn(a1->type));
        }
        expr(c, a2);
        need_var(c, a2);
        if (a2->type->kind != TY_INT) {
            error_at(c, a2, "UNPK needs an INTEGER variable for the exponent, found %s", tn(a2->type));
        }
        break;
    case S_ABS:
    case S_ODD:
        arity(c, n, nm, 1, 1);
        expr(c, a1);
        if (o->stdid == S_ABS && is_real(a1->type)) {
            n->type = &ob_ty_real;
            n->is_const = a1->is_const;
            n->cval = bits_of(fabs(real_of(a1->cval)));
            break;
        }
        need_int(c, a1, "the argument");
        if (o->stdid == S_ABS) {
            n->type = &ob_ty_int;
            n->cval = a1->cval < 0 ? sub64(0, a1->cval) : a1->cval;
        } else {
            n->type = &ob_ty_bool;
            n->cval = a1->cval & 1;
        }
        n->is_const = a1->is_const;
        break;
    case S_LEN: {
        struct ob_type *t;

        arity(c, n, nm, 1, 2);
        expr(c, a1);
        t = a1->type;
        if (t->kind != TY_ARRAY) {
            error_at(c, a1, "LEN needs an array, found %s", tn(t));
        }
        if (a2 != NULL) {
            int64_t d = const_int(c, a2);

            if (d < 0) {
                error_at(c, a2, "the dimension must not be negative");
            }
            for (int64_t i = 0; i < d; i++) {
                t = t->base;
                if (t->kind != TY_ARRAY) {
                    error_at(c, a2, "the array has no dimension %lld", (long long)d);
                }
            }
        }
        n->type = &ob_ty_int;
        if (!is_open(t)) {
            n->is_const = 1;
            n->cval = t->len;
        }
        break;
    }
    case S_LSL:
    case S_ASR:
    case S_ROR:
        arity(c, n, nm, 2, 2);
        expr(c, a1);
        expr(c, a2);
        need_int(c, a1, "the first argument");
        need_int(c, a2, "the shift count");
        n->type = &ob_ty_int;
        n->is_const = a1->is_const && a2->is_const;
        if (n->is_const) {
            n->cval = o->stdid == S_LSL ? lsl64(a1->cval, a2->cval)
                    : o->stdid == S_ASR ? asr64(a1->cval, a2->cval) : ror64(a1->cval, a2->cval);
        }
        break;
    case S_ORD:
        arity(c, n, nm, 1, 1);
        expr(c, a1);
        if (is_str1(a1)) {
            to_char(a1);
        }
        if (a1->type->kind != TY_CHAR && a1->type->kind != TY_BOOL && a1->type->kind != TY_SET) {
            error_at(c, a1, "ORD needs a CHAR, BOOLEAN or SET, found %s", tn(a1->type));
        }
        n->type = &ob_ty_int;
        n->is_const = a1->is_const;
        n->cval = a1->cval;
        break;
    case S_CHR:
        arity(c, n, nm, 1, 1);
        expr(c, a1);
        need_int(c, a1, "the argument");
        if (a1->is_const && (a1->cval < 0 || a1->cval > 255)) {
            error_at(c, a1, "CHR argument %lld is out of range 0..255", (long long)a1->cval);
        }
        n->type = &ob_ty_char;
        n->is_const = a1->is_const;
        n->cval = a1->cval;
        break;
    case S_INC:
    case S_DEC:
        arity(c, n, nm, 1, 2);
        expr(c, a1);
        need_var(c, a1);
        if (a1->type->kind != TY_INT) {
            error_at(c, a1, "%s needs an INTEGER variable, found %s", nm, tn(a1->type));
        }
        if (a2 != NULL) {
            expr(c, a2);
            need_int(c, a2, "the step");
        }
        break;
    case S_INCL:
    case S_EXCL:
        arity(c, n, nm, 2, 2);
        expr(c, a1);
        need_var(c, a1);
        if (a1->type->kind != TY_SET) {
            error_at(c, a1, "%s needs a SET variable, found %s", nm, tn(a1->type));
        }
        expr(c, a2);
        need_int(c, a2, "the element");
        if (a2->is_const && (a2->cval < 0 || a2->cval > 63)) {
            error_at(c, a2, "the set element %lld is out of range 0..63", (long long)a2->cval);
        }
        break;
    case S_NEW:
        arity(c, n, nm, 1, 1);
        expr(c, a1);
        need_var(c, a1);
        if (a1->type->kind != TY_POINTER) {
            error_at(c, a1, "NEW needs a pointer variable, found %s", tn(a1->type));
        }
        break;
    case S_ASSERT:
        arity(c, n, nm, 1, 2);
        expr(c, a1);
        need_bool(c, a1, "the condition");
        if (a2 != NULL) {
            (void)const_int(c, a2);
        }
        break;
    case S_COPY:
        arity(c, n, nm, 2, 2);
        expr(c, a1);
        expr(c, a2);
        if (a1->type->kind != TY_STRING && !is_char_array(a1->type)) {
            error_at(c, a1, "COPY needs a string or an array of CHAR, found %s", tn(a1->type));
        }
        need_var(c, a2);
        if (!is_char_array(a2->type)) {
            error_at(c, a2, "COPY needs an array of CHAR to copy into, found %s", tn(a2->type));
        }
        break;
    default:
        error_at(c, n, "%s is not available", nm);
    }
}

static void call_expr(struct checker *c, struct ob_node *n)
{
    struct ob_type *t;

    if (n->a->kind == N_IDENT && n->a->name2 == NULL) {
        struct ob_obj *o = lookup(c, n->a->name);

        if (o != NULL && o->kind == O_STD) {
            std_call(c, n, o, 0);
            return;
        }
    }
    expr(c, n->a);
    t = n->a->type;
    if (t->kind == TY_POINTER || t->kind == TY_RECORD) { /* p(T) is a guard */
        if (n->b == NULL || n->b->next != NULL) {
            error_at(c, n, "a type guard names exactly one type");
        }
        n->kind = N_GUARD;
        n->b = as_typename(c, n->b);
        guard(c, n);
        return;
    }
    if (t->kind != TY_PROC) {
        error_at(c, n, "%s is not a procedure", tn(t));
    }
    if (t->base == NULL) {
        error_at(c, n, "a procedure with no result cannot be used in an expression");
    }
    check_args(c, n, t);
    n->type = t->base;
}

static int is_charseq(const struct ob_type *t)
{
    return t->kind == TY_STRING || is_char_array(t);
}

static void relation(struct checker *c, struct ob_node *n)
{
    struct ob_node *a = n->a, *b = n->b;
    int op = n->op, ok = 0, ordered = op != T_EQ && op != T_HASH;
    const struct ob_type *ta, *tb;

    if (a->type->kind == TY_CHAR && is_str1(b)) {
        to_char(b);
    } else if (b->type->kind == TY_CHAR && is_str1(a)) {
        to_char(a);
    }
    ta = a->type;
    tb = b->type;
    n->type = &ob_ty_bool;
    if (is_int(ta) && is_int(tb)) {
        ok = 1;
    } else if (is_real(ta) && is_real(tb)) {
        ok = 1;
    } else if (ta->kind == TY_CHAR && tb->kind == TY_CHAR) {
        ok = 1;
    } else if (ta->kind == TY_BOOL && tb->kind == TY_BOOL) {
        ok = !ordered;
    } else if (ta->kind == TY_SET && tb->kind == TY_SET) {
        ok = !ordered || op == T_LE || op == T_GE;
    } else if (is_charseq(ta) && is_charseq(tb)) {
        ok = 1;
    } else if (!ordered) {
        if (ta->kind == TY_POINTER && tb->kind == TY_POINTER) {
            ok = type_extends(ta, tb) || type_extends(tb, ta);
        } else if (ta->kind == TY_PROC && tb->kind == TY_PROC) {
            ok = proc_equal(ta, tb);
        } else if (ta->kind == TY_NIL) {
            ok = tb->kind == TY_POINTER || tb->kind == TY_PROC || tb->kind == TY_NIL;
        } else if (tb->kind == TY_NIL) {
            ok = ta->kind == TY_POINTER || ta->kind == TY_PROC;
        }
    }
    if (!ok) {
        error_at(c, n, "cannot compare %s %s %s", tn(ta), ob_op_text(op), tn(tb));
    }
    if (a->is_const && b->is_const && !is_charseq(ta) && !is_charseq(tb)) {
        int64_t x = a->cval, y = b->cval;
        int r;

        n->is_const = 1;
        if (is_real(ta)) {
            double dx = real_of(x), dy = real_of(y);

            r = op == T_EQ ? dx == dy : op == T_HASH ? dx != dy : op == T_LT ? dx < dy
              : op == T_LE ? dx <= dy : op == T_GT ? dx > dy : dx >= dy;
        } else if (ta->kind == TY_SET) {
            r = op == T_EQ ? x == y : op == T_HASH ? x != y
              : op == T_LE ? (x & ~y) == 0 : (y & ~x) == 0;
        } else {
            r = op == T_EQ ? x == y : op == T_HASH ? x != y : op == T_LT ? x < y
              : op == T_LE ? x <= y : op == T_GT ? x > y : x >= y;
        }
        n->cval = r;
    }
}

static void binary(struct checker *c, struct ob_node *n)
{
    struct ob_node *a = n->a, *b = n->b;
    int op = n->op;
    const struct ob_type *ta, *tb;

    expr(c, a);
    if (op == T_IS) {
        n->type = &ob_ty_bool;
        (void)type_test_target(c, a, b);
        return;
    }
    expr(c, b);
    ta = a->type;
    tb = b->type;
    n->is_const = a->is_const && b->is_const;
    switch (op) {
    case T_PLUS:
    case T_MINUS:
    case T_STAR:
        if (is_int(ta) && is_int(tb)) {
            n->type = &ob_ty_int;
            n->cval = op == T_PLUS ? add64(a->cval, b->cval)
                    : op == T_MINUS ? sub64(a->cval, b->cval) : mul64(a->cval, b->cval);
        } else if (ta->kind == TY_SET && tb->kind == TY_SET) {
            n->type = &ob_ty_set;
            n->cval = op == T_PLUS ? (a->cval | b->cval)
                    : op == T_MINUS ? (a->cval & ~b->cval) : (a->cval & b->cval);
        } else if (is_real(ta) && is_real(tb)) {
            n->type = &ob_ty_real;
            if (n->is_const) {
                double x = real_of(a->cval), y = real_of(b->cval);
                double r = op == T_PLUS ? x + y : op == T_MINUS ? x - y : x * y;

                if (isinf(r)) {
                    error_at(c, n, "this constant expression is too large for REAL");
                }
                n->cval = bits_of(r);
            }
        } else {
            goto bad;
        }
        return;
    case T_SLASH:
        if (is_real(ta) && is_real(tb)) {
            n->type = &ob_ty_real;
            if (b->is_const && real_of(b->cval) == 0) {
                error_at(c, b, "division by zero in a constant divisor");
            }
            if (n->is_const) {
                double r = real_of(a->cval) / real_of(b->cval);

                if (isinf(r)) {
                    error_at(c, n, "this constant expression is too large for REAL");
                }
                n->cval = bits_of(r);
            }
            return;
        }
        if (ta->kind == TY_SET && tb->kind == TY_SET) {
            n->type = &ob_ty_set;
            n->cval = a->cval ^ b->cval;
            return;
        }
        if (is_int(ta) && is_int(tb)) {
            error_at(c, n, "'/' needs REAL operands: use DIV for integers, or FLT for real division");
        }
        goto bad;
    case T_DIV:
    case T_MOD:
        if (!is_int(ta) || !is_int(tb)) {
            goto bad;
        }
        n->type = &ob_ty_int;
        if (b->is_const && b->cval <= 0) {
            error_at(c, b, "the divisor must be positive");
        }
        if (n->is_const) {
            n->cval = op == T_DIV ? div64(a->cval, b->cval) : mod64(a->cval, b->cval);
        }
        return;
    case T_AMP:
    case T_OR:
        if (ta->kind != TY_BOOL || tb->kind != TY_BOOL) {
            goto bad;
        }
        n->type = &ob_ty_bool;
        n->cval = op == T_AMP ? (a->cval && b->cval) : (a->cval || b->cval);
        return;
    case T_IN:
        if (!is_int(ta) || tb->kind != TY_SET) {
            goto bad;
        }
        n->type = &ob_ty_bool;
        n->cval = (a->cval >= 0 && a->cval <= 63) ? ((b->cval >> a->cval) & 1) : 0;
        return;
    default:
        n->is_const = 0;
        relation(c, n);
        return;
    }
bad:
    if ((is_real(ta) && is_int(tb)) || (is_int(ta) && is_real(tb))) {
        error_at(c, n, "INTEGER and REAL cannot be mixed with %s: use FLT or FLOOR", ob_op_text(op));
    }
    error_at(c, n, "operator %s cannot be applied to %s and %s", ob_op_text(op), tn(ta), tn(tb));
}

static void unary(struct checker *c, struct ob_node *n)
{
    struct ob_node *a = n->a;

    expr(c, a);
    n->is_const = a->is_const;
    if (n->op == T_TILDE) {
        need_bool(c, a, "the operand of ~");
        n->type = &ob_ty_bool;
        n->cval = !a->cval;
    } else if (is_int(a->type)) {
        n->type = &ob_ty_int;
        n->cval = n->op == T_MINUS ? sub64(0, a->cval) : a->cval;
    } else if (is_real(a->type)) {
        n->type = &ob_ty_real;
        n->cval = n->op == T_MINUS ? bits_of(-real_of(a->cval)) : a->cval;
    } else if (a->type->kind == TY_SET && n->op == T_MINUS) {
        n->type = &ob_ty_set;
        n->cval = ~a->cval;
    } else {
        error_at(c, n, "operator %s cannot be applied to %s", ob_op_text(n->op), tn(a->type));
    }
}

static void set_expr(struct checker *c, struct ob_node *n)
{
    uint64_t mask = 0;

    n->type = &ob_ty_set;
    n->is_const = 1;
    for (struct ob_node *e = n->a; e != NULL; e = e->next) {
        struct ob_node *lo = e->a, *hi = e->b;

        expr(c, lo);
        need_int(c, lo, "a set element");
        if (hi != NULL) {
            expr(c, hi);
            need_int(c, hi, "a set element");
        }
        for (struct ob_node *x = lo; x != NULL; x = (x == lo ? hi : NULL)) {
            if (x->is_const && (x->cval < 0 || x->cval > 63)) {
                error_at(c, x, "the set element %lld is out of range 0..63", (long long)x->cval);
            }
        }
        if (!lo->is_const || (hi != NULL && !hi->is_const)) {
            n->is_const = 0;
        } else {
            int64_t h = hi != NULL ? hi->cval : lo->cval;

            for (int64_t k = lo->cval; k <= h; k++) {
                mask |= (uint64_t)1 << k;
            }
        }
    }
    n->cval = (int64_t)mask;
}

static void expr(struct checker *c, struct ob_node *n)
{
    struct ob_type *st;

    switch (n->kind) {
    case N_INT:
        n->type = &ob_ty_int;
        n->is_const = 1;
        n->cval = n->ival;
        break;
    case N_CHAR:
        n->type = &ob_ty_char;
        n->is_const = 1;
        n->cval = n->ival;
        break;
    case N_REAL: {
        double d = strtod(n->name, NULL);
        int nonzero = 0;

        for (const char *q = n->name; *q != '\0' && *q != 'E'; q++) {
            if (*q >= '1' && *q <= '9') {
                nonzero = 1;
            }
        }
        if (isinf(d)) {
            error_at(c, n, "the real constant is too large");
        }
        if (d == 0 && nonzero) {
            error_at(c, n, "the real constant is too small");
        }
        n->type = &ob_ty_real;
        n->is_const = 1;
        n->cval = bits_of(d);
        break;
    }
    case N_STRING:
        st = new_type(c, TY_STRING);
        st->len = (int64_t)n->len;
        n->type = st;
        n->is_const = 1;
        break;
    case N_NIL:
        n->type = &ob_ty_nil;
        break;
    case N_TRUE:
    case N_FALSE:
        n->type = &ob_ty_bool;
        n->is_const = 1;
        n->cval = n->kind == N_TRUE;
        break;
    case N_SET:
        set_expr(c, n);
        break;
    case N_IDENT: {
        struct ob_obj *o = lookup(c, n->name);

        if (o == NULL) {
            error_at(c, n, "undefined identifier %s", n->name);
        }
        bind(c, n, o);
        break;
    }
    case N_SELECT:
        select_field(c, n);
        break;
    case N_INDEX:
        index_expr(c, n);
        break;
    case N_DEREF:
        expr(c, n->a);
        if (n->a->type->kind != TY_POINTER) {
            error_at(c, n, "%s cannot be dereferenced", tn(n->a->type));
        }
        n->type = n->a->type->base;
        n->lv = 1;
        break;
    case N_GUARD:
        expr(c, n->a);
        guard(c, n);
        break;
    case N_CALL:
        call_expr(c, n);
        break;
    case N_UNARY:
        unary(c, n);
        break;
    case N_BINARY:
        binary(c, n);
        break;
    default:
        error_at(c, n, "an expression is expected");
    }
}

/* ---- statements ---- */

static void condition(struct checker *c, struct ob_node *e, const char *what)
{
    expr(c, e);
    need_bool(c, e, what);
}

static void assign(struct checker *c, struct ob_node *n)
{
    expr(c, n->a);
    need_var(c, n->a);
    expr(c, n->b);
    if (!compat(c, n->a->type, n->b)) {
        error_at(c, n->b, "cannot assign %s to %s", tn(n->b->type), tn(n->a->type));
    }
}

static void call_stmt(struct checker *c, struct ob_node *n)
{
    struct ob_type *t;

    if (n->a->kind == N_IDENT && n->a->name2 == NULL) {
        struct ob_obj *o = lookup(c, n->a->name);

        if (o != NULL && o->kind == O_STD) {
            std_call(c, n, o, 1);
            return;
        }
    }
    expr(c, n->a);
    t = n->a->type;
    if (t->kind != TY_PROC) {
        error_at(c, n->a, "%s is not a procedure", tn(t));
    }
    if (t->base != NULL) {
        error_at(c, n, "a function's value cannot be discarded");
    }
    check_args(c, n, t);
}

static int64_t case_label(struct checker *c, struct ob_node *e, const struct ob_type *want)
{
    expr(c, e);
    if (want->kind == TY_CHAR && is_str1(e)) {
        to_char(e);
    }
    if (!e->is_const || (want->kind == TY_CHAR ? e->type->kind != TY_CHAR : !is_int(e->type))) {
        error_at(c, e, "a case label must be a constant %s",
                 want->kind == TY_CHAR ? "CHAR" : "INTEGER");
    }
    return e->cval;
}

static void case_values(struct checker *c, struct ob_node *n, struct ob_type *want)
{
    for (struct ob_node *arm = n->b; arm != NULL; arm = arm->next) {
        for (struct ob_node *l = arm->a; l != NULL; l = l->next) {
            int64_t lo = case_label(c, l->a, want), hi = lo;

            if (l->b != NULL) {
                hi = case_label(c, l->b, want);
            }
            if (hi < lo) {
                error_at(c, l, "the case range is empty");
            }
            for (struct ob_node *x = n->b; x != NULL; x = x->next) {
                for (struct ob_node *y = x->a; y != NULL; y = y->next) {
                    if (y != l && y->type != NULL && lo <= y->ival && y->cval <= hi) {
                        error_at(c, l, "this case label is already used");
                    }
                }
            }
            l->cval = lo;
            l->ival = hi;
            l->type = want;
        }
        statements(c, arm->b);
    }
}

/* CASE on a pointer or a VAR record parameter: the labels are extension types, and
 * inside an arm the variable has the label's type. */
static void case_types(struct checker *c, struct ob_node *n)
{
    struct ob_node *v = n->a;
    struct ob_obj *o = v->obj;
    struct ob_type *vt = v->type;

    if (v->kind != N_IDENT || o == NULL || (o->kind != O_VAR && o->kind != O_PARAM)) {
        error_at(c, v, "the selector of a type case must be a variable name");
    }
    n->ival = 1;
    for (struct ob_node *arm = n->b; arm != NULL; arm = arm->next) {
        struct ob_node *l = arm->a;
        struct ob_type *t, *saved;

        if (l->next != NULL || l->b != NULL) {
            error_at(c, l->next != NULL ? l->next : l->b, "a type case arm has one type");
        }
        if (vt->kind == TY_RECORD && !(o->kind == O_PARAM && o->is_var)) {
            error_at(c, v, "a record can be tested only through a VAR parameter");
        }
        t = resolve_type(c, as_typename(c, l->a));
        if (!type_extends(t, vt)) {
            error_at(c, l->a, "%s is not an extension of %s", tn(t), tn(vt));
        }
        l->type = t;
        arm->type = t;
        saved = o->type;
        o->type = t;
        statements(c, arm->b);
        o->type = saved;
    }
}

static void statement(struct checker *c, struct ob_node *n)
{
    switch (n->kind) {
    case N_ASSIGN:
        assign(c, n);
        break;
    case N_CALLSTMT:
        call_stmt(c, n);
        break;
    case N_IF:
        for (struct ob_node *arm = n->a; arm != NULL; arm = arm->next) {
            condition(c, arm->a, "the condition");
            statements(c, arm->b);
        }
        statements(c, n->b);
        break;
    case N_WHILE:
        for (struct ob_node *arm = n->a; arm != NULL; arm = arm->next) {
            condition(c, arm->a, "the condition");
            statements(c, arm->b);
        }
        break;
    case N_REPEAT:
        statements(c, n->a);
        condition(c, n->b, "the condition");
        break;
    case N_FOR: {
        struct ob_obj *o = lookup(c, n->name);

        if (o == NULL) {
            error_at(c, n, "undefined identifier %s", n->name);
        }
        if ((o->kind != O_VAR && o->kind != O_PARAM) || o->type->kind != TY_INT) {
            error_at(c, n, "the FOR control variable %s must be an INTEGER variable", n->name);
        }
        n->obj = o;
        expr(c, n->a);
        need_int(c, n->a, "the start value");
        expr(c, n->b);
        need_int(c, n->b, "the end value");
        if (n->c != NULL && const_int(c, n->c) == 0) {
            error_at(c, n->c, "the step must not be zero");
        }
        statements(c, n->d);
        break;
    }
    case N_CASE: {
        struct ob_type *t;

        expr(c, n->a);
        t = n->a->type;
        if (is_int(t)) {
            case_values(c, n, &ob_ty_int);
        } else if (t->kind == TY_CHAR) {
            case_values(c, n, &ob_ty_char);
        } else if (t->kind == TY_POINTER || t->kind == TY_RECORD) {
            case_types(c, n);
        } else {
            error_at(c, n->a, "CASE needs an INTEGER, CHAR, pointer or record, found %s", tn(t));
        }
        break;
    }
    default:
        error_at(c, n, "a statement is expected");
    }
}

static void statements(struct checker *c, struct ob_node *list)
{
    for (; list != NULL; list = list->next) {
        statement(c, list);
    }
}

/* ---- declarations, procedures, modules ---- */

static void procedure(struct checker *c, struct ob_node *n)
{
    struct scope body_scope;
    struct ob_type *t = new_type(c, TY_PROC);
    struct ob_obj *o;
    struct ob_type *saved_result = c->result;
    struct ob_node *body = n->c;
    struct ob_node *f;
    struct ob_obj *p;

    t->fields = build_params(c, n->a);
    t->base = result_type(c, n->b);
    o = new_obj(c, O_PROC, n->name, t);
    o->exported = n->exported;
    o->decl = n;
    declare(c, o, n);
    n->obj = o;
    n->type = t;
    if (body == NULL) { /* a heading in a symbol file: there is no body to check */
        return;
    }

    memset(&body_scope, 0, sizeof body_scope);
    body_scope.outer = c->scope;
    body_scope.level = c->scope->level + 1;
    c->scope = &body_scope;
    c->result = t->base;
    for (f = n->a, p = t->fields; f != NULL; f = f->next, p = p->next) {
        declare(c, p, f);
    }
    declarations(c, body->a);
    statements(c, body->b);
    if (t->base != NULL) {
        if (body->c == NULL) {
            error_at(c, n, "function %s must end with RETURN", n->name);
        }
        expr(c, body->c);
        if (!compat(c, t->base, body->c)) {
            error_at(c, body->c, "cannot return %s from a function of type %s",
                     tn(body->c->type), tn(t->base));
        }
    } else if (body->c != NULL) {
        error_at(c, body->c, "a procedure with no result cannot return a value");
    }
    c->scope = body_scope.outer;
    c->result = saved_result;
}

static void declarations(struct checker *c, struct ob_node *list)
{
    for (struct ob_node *d = list; d != NULL; d = d->next) {
        struct ob_obj *o;
        struct ob_type *t;

        if ((d->kind == N_VAR || d->kind == N_PROC) && c->fwd != NULL) {
            resolve_pending(c);
        }
        switch (d->kind) {
        case N_CONST:
            expr(c, d->a);
            if (!d->a->is_const) {
                error_at(c, d->a, "a constant expression is expected");
            }
            o = new_obj(c, O_CONST, d->name, d->a->type);
            o->val = d->a->cval;
            if (d->a->type->kind == TY_STRING) {
                o->cnode = d->a;
            }
            o->exported = d->exported;
            o->decl = d;
            declare(c, o, d);
            d->obj = o;
            break;
        case N_TYPE:
            t = resolve_type(c, d->a);
            if (t->name == NULL) {
                t->name = d->name;
            }
            o = new_obj(c, O_TYPE, d->name, t);
            o->exported = d->exported;
            o->decl = d;
            declare(c, o, d);
            d->obj = o;
            d->type = t;
            break;
        case N_VAR:
            t = resolve_type(c, d->a);
            o = new_obj(c, O_VAR, d->name, t);
            o->exported = d->exported;
            o->decl = d;
            declare(c, o, d);
            d->obj = o;
            d->type = t;
            break;
        case N_PROC:
            procedure(c, d);
            break;
        default:
            error_at(c, d, "a declaration is expected");
        }
    }
    if (c->fwd != NULL) {
        resolve_pending(c);
    }
}

static void module(struct checker *c, struct ob_node *m)
{
    struct scope ms;
    struct ob_obj *mo;

    memset(&ms, 0, sizeof ms);
    c->scope = &ms;
    c->module = m;
    for (struct ob_node *n = m->a; n != NULL; n = n->next) {
        struct ob_obj *found, *o;

        if (strcmp(n->name, "SYSTEM") == 0) {
            error_at(c, n, "SYSTEM is not available: this system is memory-safe");
        }
        if (strcmp(n->name, m->name) == 0) {
            error_at(c, n, "a module cannot import itself");
        }
        found = c->find != NULL ? c->find(c->ctx, n->name) : NULL;
        if (found == NULL) {
            error_at(c, n, "module %s not found", n->name);
        }
        o = new_obj(c, O_MODULE, n->name2 != NULL ? n->name2 : n->name, NULL);
        o->members = found->members;
        o->decl = n;
        declare(c, o, n);
        n->obj = o;
    }
    declarations(c, m->b);
    statements(c, m->c);
    mo = new_obj(c, O_MODULE, m->name, NULL);
    mo->members = ms.first;
    mo->decl = m;
    m->obj = mo;
}

int ob_check(struct ob_unit *u, ob_find_module_fn find, void *ctx, struct ob_error *err)
{
    struct checker c;

    memset(&c, 0, sizeof c);
    memset(err, 0, sizeof *err);
    c.arena = &u->arena;
    c.err = err;
    c.find = find;
    c.ctx = ctx;
    if (setjmp(c.jb) != 0) {
        return -1;
    }
    module(&c, u->module);
    return 0;
}
