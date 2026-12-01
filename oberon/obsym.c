/* Symbol files and signature texts (see DESIGN.md, "Mapping a module to a code file").
 *
 * The symbol file of a module is Oberon-like text, read back with ob_parse_symbols and the
 * checker: the imports, the exported constants and procedure headings, the exported
 * variables, and every type of the module (an exported type may be built from one that is
 * not, and the layout of all of them matters). Fields and parameters are written in full.
 *
 * A signature is the canonical text of an exported entity with every type it mentions
 * expanded, so that a change of layout changes the text even when no name changes. Named
 * types are written as Module.Name=<definition> the first time and as Module.Name after
 * that, which also ends the expansion of recursive types. The binder compares the hashes. */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ob.h"

struct sb {
    char *s;
    size_t n, cap;
    int bad;
};

static void put(struct sb *b, const char *s)
{
    size_t k = strlen(s);

    if (b->n + k + 1 > b->cap) {
        size_t cap = b->cap == 0 ? 256 : b->cap * 2;
        char *q;

        while (cap < b->n + k + 1) {
            cap *= 2;
        }
        q = realloc(b->s, cap);
        if (q == NULL) {
            b->bad = 1;
            return;
        }
        b->s = q;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, k + 1);
    b->n += k;
}

static void putf(struct sb *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void putf(struct sb *b, const char *fmt, ...)
{
    char tmp[128];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    put(b, tmp);
}

#define MAX_SEEN 256

struct ctx {
    struct sb out;
    const struct ob_node *mod; /* the module being written (symbol mode), NULL for signatures */
    const struct ob_type *seen[MAX_SEEN];
    int nseen;
};

static int is_user_type(const struct ob_type *t)
{
    return t->kind == TY_ARRAY || t->kind == TY_RECORD || t->kind == TY_POINTER ||
           t->kind == TY_PROC;
}

static void type_text(struct ctx *c, const struct ob_type *t, int is_decl);

static void params_text(struct ctx *c, const struct ob_obj *f)
{
    for (; f != NULL; f = f->next) {
        if (c->mod != NULL) {
            putf(&c->out, "%s%s: ", f->is_var ? "VAR " : "", f->name);
        } else if (f->is_var) {
            put(&c->out, "VAR ");
        }
        type_text(c, f->type, 0);
        if (f->next != NULL) {
            put(&c->out, c->mod != NULL ? "; " : ",");
        }
    }
}

static void structural(struct ctx *c, const struct ob_type *t)
{
    switch (t->kind) {
    case TY_ARRAY:
        if (t->len < 0) {
            put(&c->out, "ARRAY OF ");
        } else {
            putf(&c->out, "ARRAY %lld OF ", (long long)t->len);
        }
        type_text(c, t->base, 0);
        break;
    case TY_POINTER:
        put(&c->out, "POINTER TO ");
        type_text(c, t->base, 0);
        break;
    case TY_RECORD:
        put(&c->out, "RECORD");
        if (t->base != NULL) {
            put(&c->out, "(");
            type_text(c, t->base, 0);
            put(&c->out, ")");
        }
        for (const struct ob_obj *f = t->fields; f != NULL; f = f->next) {
            put(&c->out, " ");
            put(&c->out, f->name);
            if (c->mod != NULL) { /* consecutive fields of one type are one list */
                for (; f->next != NULL && f->next->type == f->type; f = f->next) {
                    putf(&c->out, "%s, %s", f->exported ? "*" : "", f->next->name);
                }
                put(&c->out, f->exported ? "*: " : ": ");
            } else {
                put(&c->out, ":");
            }
            type_text(c, f->type, 0);
            put(&c->out, ";");
        }
        put(&c->out, " END");
        break;
    case TY_PROC:
        put(&c->out, "PROCEDURE(");
        params_text(c, t->fields);
        put(&c->out, ")");
        if (t->base != NULL) {
            put(&c->out, c->mod != NULL ? ": " : ":");
            type_text(c, t->base, 0);
        }
        break;
    default:
        put(&c->out, "?");
    }
}

static void type_text(struct ctx *c, const struct ob_type *t, int is_decl)
{
    if (!is_user_type(t)) {
        put(&c->out, t->name != NULL ? t->name : "?");
        return;
    }
    if (t->name == NULL || is_decl) {
        structural(c, t);
        return;
    }
    if (c->mod != NULL) { /* a name, qualified if it comes from another module */
        if (t->home != c->mod && t->home != NULL) {
            putf(&c->out, "%s.", t->home->name);
        }
        put(&c->out, t->name);
        return;
    }
    putf(&c->out, "%s.%s", t->home != NULL ? t->home->name : "?", t->name);
    for (int i = 0; i < c->nseen; i++) {
        if (c->seen[i] == t) {
            return;
        }
    }
    if (c->nseen < MAX_SEEN) {
        c->seen[c->nseen++] = t;
    }
    put(&c->out, "=");
    structural(c, t);
}

static void const_text(struct sb *b, const struct ob_obj *o)
{
    const struct ob_type *t = o->type;

    if (t->kind == TY_BOOL) {
        put(b, o->val != 0 ? "TRUE" : "FALSE");
    } else if (t->kind == TY_CHAR) {
        putf(b, "%03XX", (unsigned)(o->val & 0xff)); /* a hex literal starts with a digit */
    } else if (t->kind == TY_SET) {
        int first = 1;

        put(b, "{");
        for (int i = 0; i < 64; i++) {
            if (((uint64_t)o->val >> i) & 1u) {
                putf(b, "%s%d", first ? "" : ", ", i);
                first = 0;
            }
        }
        put(b, "}");
    } else if (t->kind == TY_REAL) {
        double d;
        int64_t v = o->val;

        memcpy(&d, &v, sizeof d);
        /* 17 significant digits read back as the same double; the sign is written as a
         * unary minus, which also keeps -0.0 */
        putf(b, "%s%.17E", signbit(d) ? "-" : "", fabs(d));
    } else if (t->kind == TY_STRING && o->cnode != NULL) {
        const char *q = strchr(o->cnode->name, '"') != NULL ? "'" : "\"";

        putf(b, "%s%s%s", q, o->cnode->name, q);
    } else {
        putf(b, "%lld", (long long)o->val);
    }
}

static char *finish(struct ctx *c)
{
    if (c->out.bad) {
        free(c->out.s);
        return NULL;
    }
    if (c->out.s == NULL) {
        c->out.s = calloc(1, 1);
    }
    return c->out.s;
}

char *ob_symbol_text(const struct ob_unit *u)
{
    struct ctx c;
    const struct ob_node *m = u->module;
    int any;

    memset(&c, 0, sizeof c);
    c.mod = m;
    putf(&c.out, "MODULE %s;\n", m->name);
    any = 0;
    for (const struct ob_node *n = m->a; n != NULL; n = n->next) {
        put(&c.out, any ? ", " : "IMPORT ");
        put(&c.out, n->name);
        any = 1;
    }
    if (any) {
        put(&c.out, ";\n");
    }
    any = 0;
    for (const struct ob_node *d = m->b; d != NULL; d = d->next) {
        if (d->kind == N_CONST && d->exported) {
            put(&c.out, any ? "" : "CONST\n");
            any = 1;
            putf(&c.out, "  %s* = ", d->name);
            const_text(&c.out, d->obj);
            put(&c.out, ";\n");
        }
    }
    any = 0;
    for (const struct ob_node *d = m->b; d != NULL; d = d->next) {
        if (d->kind == N_TYPE) {
            const struct ob_type *t = d->obj->type;
            int alias = t->name != NULL && (strcmp(t->name, d->name) != 0 || t->home != m);

            put(&c.out, any ? "" : "TYPE\n");
            any = 1;
            putf(&c.out, "  %s%s = ", d->name, d->exported ? "*" : "");
            type_text(&c, t, !alias);
            put(&c.out, ";\n");
        }
    }
    any = 0;
    for (const struct ob_node *d = m->b; d != NULL; d = d->next) {
        if (d->kind == N_VAR && d->exported) {
            const struct ob_node *e = d;

            put(&c.out, any ? "" : "VAR\n");
            any = 1;
            putf(&c.out, "  %s*", d->name);
            while (e->next != NULL && e->next->kind == N_VAR && e->next->exported &&
                   e->next->obj->type == d->obj->type) {
                e = e->next;
                putf(&c.out, ", %s*", e->name);
            }
            put(&c.out, ": ");
            type_text(&c, d->obj->type, 0);
            put(&c.out, ";\n");
            d = e;
        }
    }
    for (const struct ob_node *d = m->b; d != NULL; d = d->next) {
        if (d->kind == N_PROC && d->exported) {
            putf(&c.out, "PROCEDURE %s*(", d->name);
            params_text(&c, d->obj->type->fields);
            put(&c.out, ")");
            if (d->obj->type->base != NULL) {
                put(&c.out, ": ");
                type_text(&c, d->obj->type->base, 0);
            }
            put(&c.out, ";\n");
        }
    }
    putf(&c.out, "END %s.\n", m->name);
    return finish(&c);
}

char *ob_signature(const struct ob_obj *o)
{
    struct ctx c;

    memset(&c, 0, sizeof c);
    putf(&c.out, "%s%s.%s", o->kind == O_VAR ? "VAR " : "", o->home != NULL ? o->home->name : "?",
         o->name);
    if (o->kind == O_PROC) {
        put(&c.out, "(");
        params_text(&c, o->type->fields);
        put(&c.out, ")");
        if (o->type->base != NULL) {
            put(&c.out, ":");
            type_text(&c, o->type->base, 0);
        }
    } else {
        put(&c.out, ":");
        type_text(&c, o->type, 0);
    }
    return finish(&c);
}

char *ob_signature_types(const struct ob_obj *members)
{
    struct ctx c;
    int any = 0;

    memset(&c, 0, sizeof c);
    for (const struct ob_obj *o = members; o != NULL; o = o->snext) {
        if (!o->exported) {
            continue;
        }
        if (o->kind == O_CONST) {
            putf(&c.out, "CONST %s=", o->name);
            const_text(&c.out, o);
            put(&c.out, ";");
            any = 1;
        } else if (o->kind == O_TYPE) {
            put(&c.out, "TYPE ");
            type_text(&c, o->type, 0);
            put(&c.out, ";");
            any = 1;
        }
    }
    if (!any) {
        free(c.out.s);
        return calloc(1, 1);
    }
    return finish(&c);
}
