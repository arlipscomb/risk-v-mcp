#ifndef OB_H
#define OB_H

/* The Oberon-07 compiler: tokens, the syntax tree and the front-end interface.
 * See DESIGN.md. Host code only (not part of the kernel). */

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---- memory: everything the front end builds lives in an arena ---- */

struct ob_block;

struct ob_arena {
    struct ob_block *blocks;
};

void *ob_alloc(struct ob_arena *a, size_t n); /* zeroed; aborts if out of memory */
char *ob_strndup(struct ob_arena *a, const char *s, size_t n);
void ob_arena_free(struct ob_arena *a);

/* ---- tokens ---- */

enum ob_tok {
    T_EOF, T_ERROR, T_IDENT, T_INT, T_CHAR, T_REAL, T_STRING,
    /* symbols */
    T_PLUS, T_MINUS, T_STAR, T_SLASH, T_TILDE, T_AMP, T_DOT, T_COMMA, T_SEMI, T_BAR,
    T_LPAREN, T_LBRACK, T_LBRACE, T_ASSIGN, T_CARET, T_EQ, T_HASH, T_LT, T_GT, T_LE,
    T_GE, T_DOTDOT, T_COLON, T_RPAREN, T_RBRACK, T_RBRACE,
    /* keywords */
    T_ARRAY, T_BEGIN, T_BY, T_CASE, T_CONST, T_DIV, T_DO, T_ELSE, T_ELSIF, T_END,
    T_FALSE, T_FOR, T_IF, T_IMPORT, T_IN, T_IS, T_MOD, T_MODULE, T_NIL, T_OF, T_OR,
    T_POINTER, T_PROCEDURE, T_RECORD, T_REPEAT, T_RETURN, T_THEN, T_TO, T_TRUE, T_TYPE,
    T_UNTIL, T_VAR, T_WHILE
};

/* A name for use in messages: "THEN", "':='", "identifier". */
const char *ob_tok_name(enum ob_tok t);

struct ob_scan {
    const char *p;   /* next character to read */
    int line, col;   /* position of p, from 1 */

    enum ob_tok tok; /* the current token */
    int tline, tcol; /* where it starts */
    const char *text; /* identifier, string contents (without quotes) or real text */
    size_t len;
    int64_t ival;    /* T_INT, T_CHAR */
    char err[96];    /* the message, when tok is T_ERROR */
};

void ob_scan_init(struct ob_scan *s, const char *src);
void ob_scan_next(struct ob_scan *s);

/* ---- the syntax tree ---- */

enum ob_nkind {
    N_MODULE, N_IMPORT,
    N_CONST, N_TYPE, N_VAR, N_PROC, N_PROCBODY, N_FPARAM, N_FIELD,
    /* types */
    N_TYPENAME, N_ARRAY, N_OPENARRAY, N_RECORD, N_POINTER, N_PROCTYPE,
    /* expressions */
    N_INT, N_CHAR, N_REAL, N_STRING, N_NIL, N_TRUE, N_FALSE, N_SET, N_ELEM,
    N_IDENT, N_SELECT, N_INDEX, N_DEREF, N_GUARD, N_CALL, N_UNARY, N_BINARY,
    /* statements */
    N_ASSIGN, N_CALLSTMT, N_IF, N_ARM, N_CASE, N_CASEARM, N_LABEL, N_WHILE,
    N_REPEAT, N_FOR
};

/* One node type for everything keeps the parser and the tree walkers short. What
 * the children mean depends on the kind; the table in obdump.c is the reference
 * (every kind's printed form shows its fields in order). Lists are linked by next. */
struct ob_node {
    enum ob_nkind kind;
    int line, col;
    struct ob_node *a, *b, *c, *d;
    struct ob_node *next;
    const char *name;  /* identifier, or the module name for a module */
    const char *name2; /* a qualifier (M in M.x), or an import alias */
    size_t len;        /* length of a string literal's contents */
    int64_t ival;      /* integer or character value; for a call, 1 if it had parentheses */
    int op;            /* operator token for N_UNARY and N_BINARY */
    int exported;      /* the identifier was marked with * */
    int is_var;        /* a VAR parameter */
    /* filled in by ob_check */
    struct ob_type *type; /* of an expression, or the type a declaration denotes */
    struct ob_obj *obj;   /* the object a name refers to, or a declaration creates */
    int64_t cval;         /* value of a constant expression; a case label's low end */
    unsigned char is_const;
    unsigned char lv;     /* 0 not a variable, 1 variable, 2 read-only variable */
};

/* ---- what the checker adds (see obcheck.c) ---- */

enum ob_tkind {
    TY_BOOL, TY_CHAR, TY_BYTE, TY_INT, TY_SET, TY_REAL, TY_NIL, TY_STRING,
    TY_ARRAY, TY_RECORD, TY_POINTER, TY_PROC
};

struct ob_type {
    enum ob_tkind kind;
    const char *name;        /* the first name it was declared with, or NULL */
    struct ob_type *base;    /* array: element; pointer: target; record: base record;
                                procedure: result type (NULL for a proper procedure) */
    int64_t len;             /* array: length (-1 for an open array); string: characters */
    int64_t size, align;     /* in bytes; an open array has size 0 */
    struct ob_obj *fields;   /* record: fields; procedure: parameters */
    struct ob_node *home;    /* the module that declared it */
    const char *fwd_name;    /* pointer whose target is declared further down */
};

enum ob_okind { O_CONST, O_TYPE, O_VAR, O_PARAM, O_FIELD, O_PROC, O_MODULE, O_STD };

enum ob_std {
    S_ABS = 1, S_ODD, S_LEN, S_LSL, S_ASR, S_ROR, S_FLOOR, S_FLT, S_ORD, S_CHR,
    S_INC, S_DEC, S_INCL, S_EXCL, S_NEW, S_ASSERT, S_PACK, S_UNPK, S_COPY
};

struct ob_obj {
    enum ob_okind kind;
    const char *name;
    struct ob_type *type;
    struct ob_obj *next;     /* in a record's field list or a procedure's parameter list */
    struct ob_obj *snext;    /* in its scope (a module's members are chained this way) */
    int exported;
    int level;               /* 0 = module level; a procedure's body is one deeper */
    int is_var;              /* O_PARAM: a VAR parameter */
    int64_t val;             /* O_CONST: the value; O_FIELD: byte offset */
    struct ob_node *cnode;   /* O_CONST of string type: the literal */
    struct ob_node *decl;    /* the declaring node */
    struct ob_obj *members;  /* O_MODULE: the module's top-level objects */
    struct ob_node *home;    /* the module that declared it */
    int stdid;               /* O_STD: enum ob_std */
    /* the code generator (obgen.c) */
    int64_t addr;            /* O_VAR: data offset or frame offset; O_PARAM: frame offset */
    int ind;                 /* the slot holds the address of the storage, not the storage */
    int label;               /* O_PROC: the label of its entry point */
};

extern struct ob_type ob_ty_bool, ob_ty_char, ob_ty_byte, ob_ty_int, ob_ty_set, ob_ty_real,
    ob_ty_nil;

struct ob_error {
    int line, col;
    char msg[96];
};

struct ob_unit {
    struct ob_arena arena;
    struct ob_node *module;
};

/* Parse a whole module. Returns 0 and fills in u (free it with ob_unit_free), or
 * -1 and fills in *err with the first error. Stops at the first error. */
int ob_parse(const char *src, struct ob_unit *u, struct ob_error *err);
/* The same for a symbol file (see obsym.c): an ordinary module whose procedures are
 * headings with no body. */
int ob_parse_symbols(const char *src, struct ob_unit *u, struct ob_error *err);
void ob_unit_free(struct ob_unit *u);

/* Check a parsed module: names, types, constants, procedure calls. Fills in the
 * type/obj/cval/is_const/lv fields of the tree and rewrites a few nodes in place
 * (see obcheck.c). find returns the O_MODULE object (with members) of a module
 * already checked, or NULL; the imported units must outlive u. Returns 0, or -1
 * with the first error. On success u->module->obj is the module's object. */
typedef struct ob_obj *(*ob_find_module_fn)(void *ctx, const char *name);
int ob_check(struct ob_unit *u, ob_find_module_fn find, void *ctx, struct ob_error *err);

/* A type as it appears in messages: "INTEGER", "ARRAY 3 OF BYTE", "POINTER TO R". */
void ob_type_text(const struct ob_type *t, char *buf, size_t n);
const char *ob_op_text(int op);

/* Print the tree as one S-expression (see obdump.c). */
void ob_dump(FILE *f, const struct ob_node *n);

/* ---- symbol files and signatures (obsym.c) ---- */

/* The symbol file of a checked module, as Oberon-like text (read it back with
 * ob_parse_symbols). The result is malloc'd; NULL if out of memory. */
char *ob_symbol_text(const struct ob_unit *u);

/* The canonical text of an exported procedure or variable, with its types expanded, for
 * rvcf_hash: "Lib.F(INTEGER,VAR ARRAY OF CHAR):INTEGER" or "VAR Lib.v:INTEGER". malloc'd. */
char *ob_signature(const struct ob_obj *o);

/* The same for the compile-time part of a module's interface: its exported constants and
 * types (this is what an importer's code may have been built against without calling
 * anything). members is the module object's list. malloc'd; the empty string if the module
 * exports no constants and no types. */
char *ob_signature_types(const struct ob_obj *members);

/* ---- the code generator (obgen.c) ---- */

/* Code for one module. The instructions are position independent. Module variables
 * live in a data block that the loader places data_off bytes after the start of the
 * code (see ob_code_link). */
struct ob_sym {
    const char *name;
    int is_proc;      /* procedure: offset in the code; variable: offset in the data block */
    uint64_t off;
};

/* What the module offers to other code files (an RVCF export). */
struct ob_export {
    char *name;
    char *sig;             /* the signature text; rvcf_hash of it goes in the file */
    int is_data;           /* a variable: off is in the data block (RVCF_EXP_DATA) */
    uint64_t off;          /* in the code, or in the data block */
};

/* What the module needs from other code files (an RVCF import). */
struct ob_import {
    char *lib, *name, *sig;
    uint64_t slot;         /* the 8-byte slot in the data block that the binder fills in */
};

struct ob_code {
    uint8_t *code;
    size_t size;           /* bytes, a multiple of 4 */
    uint64_t data_size;    /* bytes of module variables, flag and import slots (a multiple of 16) */
    struct ob_sym *syms;   /* top-level procedures and variables */
    int nsyms;
    size_t init_off;       /* the module body, a procedure with no parameters */
    struct ob_export *exports;
    int nexports;
    struct ob_import *imports;
    int nimports;
    void *priv;            /* what ob_code_link needs */
};

/* Make an RVCF code file of generated code (obrvcf.c). The code is linked (see ob_code_link)
 * as part of this, so do it once. A program (program != 0) gets an entry point that runs the
 * module body and exits with 0; a library has none. Returns 0 and a malloc'd file, or -1
 * with a message in why. */
int ob_rvcf(struct ob_code *c, int program, uint8_t **file, size_t *size, char *why, size_t whycap);

/* The Kernel library (obkernel.c): the system calls as procedures, built without an
 * assembler. Fills in out (free it with ob_code_free; make the file with ob_rvcf, as a
 * library) and returns the module's symbol text in *symtext (malloc'd) for importers.
 * Returns 0, or -1 with a message in why. */
int ob_kernel(struct ob_code *out, char **symtext, char *why, size_t whycap);

/* Generate code for a checked module. Returns 0 or -1 with the first error (a
 * construct the generator does not support yet is reported like any other error).
 * The module may import others: it calls their procedures and reaches their variables
 * through import slots, and its body (the `$init` export) first runs the `$init` of every
 * module it imports. The imported modules (checked, or read from symbol files) need not
 * outlive the result. */
int ob_gen(const struct ob_unit *u, struct ob_code *out, struct ob_error *err);

/* Fix the references from the code to the data block, which will sit data_off bytes
 * after the start of the code. May be called again with another offset. */
int ob_code_link(struct ob_code *c, uint64_t data_off);
void ob_code_free(struct ob_code *c);

#endif /* OB_H */
