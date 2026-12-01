/* Print a syntax tree as one S-expression. The tests compare against this, and
 * it is the reference for what each node's fields mean:
 *
 *   (MODULE name import... decl... [(BEGIN stmt...)])
 *   (IMPORT module) (IMPORT module AS alias)
 *   (CONST name expr) (TYPE name type) (VAR name type)       name has a * if exported
 *   (PROC name (params p...) result|- (BODY decl... [(BEGIN stmt...)] [(RETURN expr)]))
 *   (param [VAR] name type)    (field name type)
 *   types: name | M.name | (ARRAY (len...) elem) | (OPENARRAY elem)
 *          (RECORD base|- field...) | (POINTER t) | (PROCEDURE (params p...) result|-)
 *   expressions: 12  chr(65)  real(1.5)  "text"  NIL TRUE FALSE  (set elem...)
 *          name  (. base field)  ([] base index...)  (^ base)  (guard base T)
 *          (call callee arg...)  (- x) (+ x) (~ x)  (op left right)
 *   statements: (:= d e)  (call! callee arg...)  (call! callee) for a call without
 *          parentheses  (IF (arm cond stmt...)... [(ELSE stmt...)])
 *          (CASE e (arm (label...) stmt...)...)  label = l | (.. lo hi)
 *          (WHILE (arm cond stmt...)...)  (REPEAT (stmt...) cond)
 *          (FOR i from to by|- (stmt...))
 */

#include "ob.h"

static void node(FILE *f, const struct ob_node *n);

static void list(FILE *f, const struct ob_node *n)
{
    for (; n != NULL; n = n->next) {
        fputc(' ', f);
        node(f, n);
    }
}

const char *ob_op_text(int op)
{
    switch (op) {
    case T_PLUS: return "+";
    case T_MINUS: return "-";
    case T_STAR: return "*";
    case T_SLASH: return "/";
    case T_TILDE: return "~";
    case T_AMP: return "&";
    case T_EQ: return "=";
    case T_HASH: return "#";
    case T_LT: return "<";
    case T_LE: return "<=";
    case T_GT: return ">";
    case T_GE: return ">=";
    case T_DIV: return "DIV";
    case T_MOD: return "MOD";
    case T_OR: return "OR";
    case T_IN: return "IN";
    case T_IS: return "IS";
    default: return "?";
    }
}

static void opt(FILE *f, const struct ob_node *n)
{
    if (n == NULL) {
        fputc('-', f);
    } else {
        node(f, n);
    }
}

static void name_mark(FILE *f, const struct ob_node *n)
{
    fprintf(f, "%s%s", n->name, n->exported ? "*" : "");
}

static void params(FILE *f, const struct ob_node *n)
{
    fputs("(params", f);
    list(f, n);
    fputc(')', f);
}

static void node(FILE *f, const struct ob_node *n)
{
    switch (n->kind) {
    case N_MODULE:
        fprintf(f, "(MODULE %s", n->name);
        list(f, n->a);
        list(f, n->b);
        if (n->ival) {
            fputs(" (BEGIN", f);
            list(f, n->c);
            fputc(')', f);
        }
        fputc(')', f);
        break;
    case N_IMPORT:
        if (n->name2 != NULL) {
            fprintf(f, "(IMPORT %s AS %s)", n->name, n->name2);
        } else {
            fprintf(f, "(IMPORT %s)", n->name);
        }
        break;
    case N_CONST:
    case N_TYPE:
    case N_VAR:
    case N_FIELD:
        fprintf(f, "(%s ", n->kind == N_CONST ? "CONST" : n->kind == N_TYPE ? "TYPE"
                         : n->kind == N_VAR ? "VAR" : "field");
        name_mark(f, n);
        fputc(' ', f);
        node(f, n->a);
        fputc(')', f);
        break;
    case N_PROC:
        fputs("(PROC ", f);
        name_mark(f, n);
        fputc(' ', f);
        params(f, n->a);
        fputc(' ', f);
        opt(f, n->b);
        fputc(' ', f);
        node(f, n->c);
        fputc(')', f);
        break;
    case N_PROCBODY:
        fputs("(BODY", f);
        list(f, n->a);
        if (n->ival) {
            fputs(" (BEGIN", f);
            list(f, n->b);
            fputc(')', f);
        }
        if (n->c != NULL) {
            fputs(" (RETURN ", f);
            node(f, n->c);
            fputc(')', f);
        }
        fputc(')', f);
        break;
    case N_FPARAM:
        fprintf(f, "(param %s%s ", n->is_var ? "VAR " : "", n->name);
        node(f, n->a);
        fputc(')', f);
        break;
    case N_TYPENAME:
        if (n->name2 != NULL) {
            fprintf(f, "%s.%s", n->name2, n->name);
        } else {
            fputs(n->name, f);
        }
        break;
    case N_ARRAY:
        fputs("(ARRAY (", f);
        for (const struct ob_node *l = n->a; l != NULL; l = l->next) {
            if (l != n->a) {
                fputc(' ', f);
            }
            node(f, l);
        }
        fputs(") ", f);
        node(f, n->b);
        fputc(')', f);
        break;
    case N_OPENARRAY:
        fputs("(OPENARRAY ", f);
        node(f, n->a);
        fputc(')', f);
        break;
    case N_RECORD:
        fputs("(RECORD ", f);
        opt(f, n->a);
        list(f, n->b);
        fputc(')', f);
        break;
    case N_POINTER:
        fputs("(POINTER ", f);
        node(f, n->a);
        fputc(')', f);
        break;
    case N_PROCTYPE:
        fputs("(PROCEDURE ", f);
        params(f, n->a);
        fputc(' ', f);
        opt(f, n->b);
        fputc(')', f);
        break;
    case N_INT:
        fprintf(f, "%lld", (long long)n->ival);
        break;
    case N_CHAR:
        fprintf(f, "chr(%lld)", (long long)n->ival);
        break;
    case N_REAL:
        fprintf(f, "real(%s)", n->name);
        break;
    case N_STRING:
        fprintf(f, "\"%s\"", n->name);
        break;
    case N_NIL:
        fputs("NIL", f);
        break;
    case N_TRUE:
        fputs("TRUE", f);
        break;
    case N_FALSE:
        fputs("FALSE", f);
        break;
    case N_SET:
        fputs("(set", f);
        list(f, n->a);
        fputc(')', f);
        break;
    case N_ELEM:
        if (n->b != NULL) {
            fputs("(.. ", f);
            node(f, n->a);
            fputc(' ', f);
            node(f, n->b);
            fputc(')', f);
        } else {
            node(f, n->a);
        }
        break;
    case N_IDENT:
        fputs(n->name, f);
        break;
    case N_SELECT:
        fputs("(. ", f);
        node(f, n->a);
        fprintf(f, " %s)", n->name);
        break;
    case N_INDEX:
        fputs("([] ", f);
        node(f, n->a);
        list(f, n->b);
        fputc(')', f);
        break;
    case N_DEREF:
        fputs("(^ ", f);
        node(f, n->a);
        fputc(')', f);
        break;
    case N_GUARD:
        fputs("(guard ", f);
        node(f, n->a);
        fputc(' ', f);
        node(f, n->b);
        fputc(')', f);
        break;
    case N_CALL:
    case N_CALLSTMT:
        fprintf(f, "(%s ", n->kind == N_CALL ? "call" : "call!");
        node(f, n->a);
        list(f, n->b);
        fputc(')', f);
        break;
    case N_UNARY:
        fprintf(f, "(%s ", ob_op_text(n->op));
        node(f, n->a);
        fputc(')', f);
        break;
    case N_BINARY:
        fprintf(f, "(%s ", ob_op_text(n->op));
        node(f, n->a);
        fputc(' ', f);
        node(f, n->b);
        fputc(')', f);
        break;
    case N_ASSIGN:
        fputs("(:= ", f);
        node(f, n->a);
        fputc(' ', f);
        node(f, n->b);
        fputc(')', f);
        break;
    case N_IF:
        fputs("(IF", f);
        list(f, n->a);
        if (n->ival) {
            fputs(" (ELSE", f);
            list(f, n->b);
            fputc(')', f);
        }
        fputc(')', f);
        break;
    case N_ARM:
        fputs("(arm ", f);
        node(f, n->a);
        list(f, n->b);
        fputc(')', f);
        break;
    case N_CASE:
        fputs("(CASE ", f);
        node(f, n->a);
        list(f, n->b);
        fputc(')', f);
        break;
    case N_CASEARM:
        fputs("(arm (", f);
        for (const struct ob_node *l = n->a; l != NULL; l = l->next) {
            if (l != n->a) {
                fputc(' ', f);
            }
            node(f, l);
        }
        fputc(')', f);
        list(f, n->b);
        fputc(')', f);
        break;
    case N_LABEL:
        if (n->b != NULL) {
            fputs("(.. ", f);
            node(f, n->a);
            fputc(' ', f);
            node(f, n->b);
            fputc(')', f);
        } else {
            node(f, n->a);
        }
        break;
    case N_WHILE:
        fputs("(WHILE", f);
        list(f, n->a);
        fputc(')', f);
        break;
    case N_REPEAT:
        fputs("(REPEAT (", f);
        for (const struct ob_node *s = n->a; s != NULL; s = s->next) {
            if (s != n->a) {
                fputc(' ', f);
            }
            node(f, s);
        }
        fputs(") ", f);
        node(f, n->b);
        fputc(')', f);
        break;
    case N_FOR:
        fprintf(f, "(FOR %s ", n->name);
        node(f, n->a);
        fputc(' ', f);
        node(f, n->b);
        fputc(' ', f);
        opt(f, n->c);
        fputs(" (", f);
        for (const struct ob_node *s = n->d; s != NULL; s = s->next) {
            if (s != n->d) {
                fputc(' ', f);
            }
            node(f, s);
        }
        fputs("))", f);
        break;
    }
}

void ob_dump(FILE *f, const struct ob_node *n)
{
    node(f, n);
    fputc('\n', f);
}
