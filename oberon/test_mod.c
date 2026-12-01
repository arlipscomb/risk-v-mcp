/* Separate compilation tests: compile modules one by one to RVCF files and symbol files,
 * bind them the way the kernel's binder does (libraries at their own bases, import slots
 * filled in after matching names and signature hashes), and run the result in the RV64
 * simulator. Rejections (changed signatures, changed exported types) are tested too. */

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codefile.h"
#include "ob.h"
#include "rvsim.h"

#define BASE   ((uint64_t)0x100000000ull)
#define SPAN   ((uint64_t)0x80000)
#define LIBS   ((uint64_t)0x200000) /* the first library, like BIND_LIB_BASE */
#define HEAP   ((uint64_t)0x1000000)
#define MEMSZ  ((uint64_t)0x2000000)
#define STOP   ((uint64_t)0xdead0000ull)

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

/* ---- compiling ---- */

struct built {
    char name[32];
    struct ob_unit sym; /* what an importer sees: the module read back from its symbol file */
    char *symtext;
    uint8_t *file;
    size_t size;
};

struct world {
    struct built mods[8];
    int n;
};

static struct ob_obj *find_built(void *ctx, const char *name)
{
    struct world *w = ctx;

    for (int i = 0; i < w->n; i++) {
        if (strcmp(w->mods[i].name, name) == 0) {
            return w->mods[i].sym.module->obj;
        }
    }
    return NULL;
}

static void free_world(struct world *w)
{
    for (int i = 0; i < w->n; i++) {
        ob_unit_free(&w->mods[i].sym);
        free(w->mods[i].symtext);
        free(w->mods[i].file);
    }
    w->n = 0;
}

/* Compile src; on success it is added to the world (replacing any module of that name
 * is not supported: use a fresh world). Returns the new module or NULL (with `why`). */
static struct built *compile(struct world *w, const char *src, int program, char *why, size_t cap)
{
    struct ob_unit u, s;
    struct ob_error err;
    struct ob_code code;
    struct built *b = &w->mods[w->n];
    char *again;

    why[0] = '\0';
    if (ob_parse(src, &u, &err) != 0) {
        snprintf(why, cap, "%d:%d: %s", err.line, err.col, err.msg);
        return NULL;
    }
    if (ob_check(&u, find_built, w, &err) != 0) {
        snprintf(why, cap, "%d:%d: %s", err.line, err.col, err.msg);
        ob_unit_free(&u);
        return NULL;
    }
    snprintf(b->name, sizeof b->name, "%s", u.module->name);
    if (ob_gen(&u, &code, &err) != 0) {
        snprintf(why, cap, "gen %d:%d: %s", err.line, err.col, err.msg);
        ob_unit_free(&u);
        return NULL;
    }
    if (ob_rvcf(&code, program, &b->file, &b->size, why, cap) != 0) {
        ob_code_free(&code);
        ob_unit_free(&u);
        return NULL;
    }
    ob_code_free(&code);
    b->symtext = ob_symbol_text(&u);
    ob_unit_free(&u);
    if (b->symtext == NULL) {
        return NULL;
    }
    /* what an importer reads is the symbol file, so check that it is a module of its own */
    if (ob_parse_symbols(b->symtext, &s, &err) != 0 || ob_check(&s, find_built, w, &err) != 0) {
        snprintf(why, cap, "symbol file %d:%d: %s\n%s", err.line, err.col, err.msg, b->symtext);
        return NULL;
    }
    again = ob_symbol_text(&s);
    check(again != NULL && strcmp(again, b->symtext) == 0, "symbol file of %s is not stable:\n%s\n--\n%s",
          b->name, b->symtext, again != NULL ? again : "(null)");
    free(again);
    b->sym = s;
    w->n++;
    return b;
}

/* Kernel is made by ob_kernel, not compiled from text. */
static struct built *add_kernel(struct world *w, char *why, size_t cap)
{
    struct ob_code code;
    struct ob_unit s;
    struct ob_error err;
    struct built *b = &w->mods[w->n];
    char *sym;

    if (ob_kernel(&code, &sym, why, cap) != 0) {
        return NULL;
    }
    if (ob_rvcf(&code, 0, &b->file, &b->size, why, cap) != 0) {
        ob_code_free(&code);
        free(sym);
        return NULL;
    }
    ob_code_free(&code);
    if (ob_parse_symbols(sym, &s, &err) != 0 || ob_check(&s, find_built, w, &err) != 0) {
        snprintf(why, cap, "Kernel.sym %d:%d: %s", err.line, err.col, err.msg);
        free(sym);
        return NULL;
    }
    snprintf(b->name, sizeof b->name, "Kernel");
    b->symtext = sym;
    b->sym = s;
    w->n++;
    return b;
}

/* ---- binding and running ---- */

struct image {
    const struct built *b;
    struct rvcf_file f;
    uint64_t base;
};

static uint8_t *memory;
static struct rvsim sim;
static int64_t exit_code;
static uint64_t heap_next;

/* what the fake kernel was asked, one record per system call (other than NEW) */
struct sysrec {
    int64_t sys, a[6];
    char name[64]; /* the name argument of the calls that take one, if (a0, a1) is readable */
    int has_name;
};
static struct sysrec calls[64];
static int ncalls;
static char wrote[4096];
static size_t nwrote;
static int short_write;         /* if > 0, WRITE takes at most this many bytes */
static const char *read_data = ""; /* what READ returns, and how far it has been read */
static size_t read_pos;

static int on_ecall(struct rvsim *s, void *user)
{
    (void)user;
    if (s->x[17] == 2) {
        exit_code = (int64_t)s->x[10];
        return 1;
    }
    if (s->x[17] == 17) {
        uint64_t size = (s->x[10] + 15) & ~(uint64_t)15;

        s->x[10] = heap_next;
        heap_next += size;
        return 0;
    }
    if (ncalls < 64) {
        struct sysrec *r = &calls[ncalls++];

        memset(r, 0, sizeof *r);
        r->sys = (int64_t)s->x[17];
        for (int i = 0; i < 6; i++) {
            r->a[i] = (int64_t)s->x[10 + i];
        }
        if ((r->sys == 6 || r->sys == 9 || r->sys == 11 || r->sys == 12 || r->sys == 13 || r->sys == 15 || r->sys == 18) &&
            r->a[1] >= 0 && r->a[1] < 64) {
            r->has_name = rv_read(s, (uint64_t)r->a[0], r->name, (size_t)r->a[1]) == 0;
        }
    }
    switch (s->x[17]) {
    case 1: /* PUTCHAR */
        if (nwrote < sizeof wrote) {
            wrote[nwrote++] = (char)s->x[10];
        }
        s->x[10] = 0;
        break;
    case 4: { /* WRITE: remember the bytes, say all (or at most short_write) were written */
        uint64_t n = s->x[12];

        if (short_write > 0 && n > (uint64_t)short_write) {
            n = (uint64_t)short_write;
        }
        for (uint64_t i = 0; i < n && nwrote < sizeof wrote; i++) {
            rv_read(s, s->x[11] + i, &wrote[nwrote++], 1);
        }
        s->x[10] = n;
        break;
    }
    case 5: { /* READ: from read_data; the console gives one line at a time */
        size_t avail = strlen(read_data) - read_pos, n = avail;

        if (n > s->x[12]) {
            n = (size_t)s->x[12];
        }
        if (s->x[10] == 0) {
            for (size_t i = 0; i < n; i++) {
                if (read_data[read_pos + i] == '\n') {
                    n = i + 1;
                    break;
                }
            }
        }
        rv_write(s, s->x[11], read_data + read_pos, n);
        read_pos += n;
        s->x[10] = n;
        break;
    }
    case 6: /* OPEN: not "nofile" */
        s->x[10] = ncalls > 0 && calls[ncalls - 1].has_name && strcmp(calls[ncalls - 1].name, "nofile") == 0
                       ? (uint64_t)(int64_t)-4
                       : 5;
        break;
    case 9: { /* STAT: "nofile" is not there; the rest are 1234 bytes of code, stamped */
        int none = calls[ncalls - 1].has_name && strcmp(calls[ncalls - 1].name, "nofile") == 0;

        if (none) {
            s->x[10] = (uint64_t)(int64_t)-4;
        } else {
            uint64_t info[3] = {1234, 2u | 1ull << 32, 0};

            rv_write(s, s->x[12], info, sizeof info);
            s->x[10] = 0;
        }
        break;
    }
    case 16: /* WAIT: child 99 is not ours; any other has exited with 42 */
        if (s->x[10] == 99) {
            s->x[10] = (uint64_t)(int64_t)-11;
        } else {
            s->x[10] = 0;
            s->x[11] = 42;
        }
        break;
    default:
        s->x[10] = 0;
        break;
    }
    return 0;
}

/* Place the program and the libraries it needs, fill in import slots. Returns NULL or why not.
 * images[0] is the program; the others are placed in the order found. */
static const char *bind(struct world *w, const struct built *prog, struct image *im, int *nim)
{
    int n = 1, done = 0;
    const char *why;

    memset(memory, 0, MEMSZ);
    im[0].b = prog;
    im[0].base = BASE;
    while (done < n) {
        struct image *c = &im[done++];

        why = rvcf_open(c->b->file, c->b->size, &c->f);
        if (why != NULL) {
            return why;
        }
        for (uint32_t i = 0; i < c->f.hdr->seg_count; i++) {
            const struct rvcf_segment *sg = &c->f.segs[i];

            memcpy(memory + (c->base - BASE) + sg->vaddr, c->b->file + sg->file_off, sg->filesz);
        }
        for (uint32_t i = 0; i < c->f.hdr->imp_count; i++) {
            const char *lib = rvcf_name(&c->f, c->f.imps[i].lib_off);
            int j;

            for (j = 0; j < n && strcmp(im[j].b->name, lib) != 0; j++) {
            }
            if (j == n) {
                const struct built *lb = NULL;

                for (int k = 0; k < w->n; k++) {
                    if (strcmp(w->mods[k].name, lib) == 0) {
                        lb = &w->mods[k];
                    }
                }
                if (lb == NULL) {
                    return "library not found";
                }
                if (n == 8) {
                    return "too many libraries";
                }
                im[n].b = lb;
                im[n].base = BASE + LIBS + (uint64_t)(n - 1) * SPAN;
                n++;
            }
        }
    }
    *nim = n;
    for (int k = 0; k < n; k++) {
        struct image *c = &im[k];

        if (k > 0 && (why = rvcf_open(c->b->file, c->b->size, &c->f)) != NULL) {
            return why;
        }
    }
    /* the images are placed (their segments were copied while discovering); now the slots */
    for (int k = 0; k < n; k++) {
        struct image *c = &im[k];

        for (uint32_t i = 0; i < c->f.hdr->imp_count; i++) {
            const struct rvcf_import *ip = &c->f.imps[i];
            const char *lib = rvcf_name(&c->f, ip->lib_off), *name = rvcf_name(&c->f, ip->name_off);
            const struct rvcf_export *ex = NULL;
            uint64_t addr;
            int j;

            for (j = 0; strcmp(im[j].b->name, lib) != 0; j++) {
            }
            ex = rvcf_find_export(&im[j].f, name);
            if (ex == NULL) {
                return "no such export";
            }
            if (ex->sig_hash != ip->sig_hash) {
                return "signature mismatch";
            }
            addr = im[j].base + ex->offset;
            memcpy(memory + (c->base - BASE) + ip->slot, &addr, 8);
        }
    }
    return NULL;
}

static int run(const struct image *im, uint64_t off, int64_t *result)
{
    enum rv_stop st;

    memset(sim.x, 0, sizeof sim.x);
    sim.pc = im->base + off;
    sim.x[1] = STOP;
    sim.x[2] = BASE + MEMSZ - 64;
    sim.steps = 0;
    st = rv_run(&sim);
    if (st == RV_EXITED) {
        *result = exit_code;
        return 1;
    }
    if (st == RV_RETURNED) {
        *result = (int64_t)sim.x[10];
        return 0;
    }
    return 2;
}

static int64_t read_var(const struct image *im, const char *name)
{
    const struct rvcf_export *e = rvcf_find_export(&im->f, name);
    int64_t v = -999999;

    if (e == NULL || (e->flags & RVCF_EXP_DATA) == 0) {
        return v;
    }
    rv_read(&sim, im->base + e->offset, &v, 8);
    return v;
}

/* element i of an exported array of INTEGER */
static int64_t read_elem(const struct image *im, const char *name, int i)
{
    const struct rvcf_export *e = rvcf_find_export(&im->f, name);
    int64_t v = -999999;

    if (e != NULL) {
        rv_read(&sim, im->base + e->offset + 8u * (uint32_t)i, &v, 8);
    }
    return v;
}

/* Bind prog, run its body, and return exit status 0 for a clean exit. */
static int start(struct world *w, const struct built *prog, struct image *im, const char **why)
{
    int n, rc;
    int64_t r = 0;

    *why = bind(w, prog, im, &n);
    if (*why != NULL) {
        return -1;
    }
    heap_next = BASE + HEAP;
    rc = run(&im[0], im[0].f.hdr->entry, &r);
    return rc == 1 ? (int)r : 100 + rc;
}

static void setup(void)
{
    memory = calloc(1, MEMSZ);
    if (memory == NULL) {
        exit(2);
    }
    rv_init(&sim, memory, BASE, MEMSZ);
    sim.stop_pc = STOP;
    sim.max_steps = 50000000;
    sim.ecall = on_ecall;
}

/* ---- the programs ---- */

static const char *LIB =
    "MODULE Lib;\n"
    "CONST K* = 7;\n"
    "TYPE Shape* = RECORD id*: INTEGER END;\n"
    "     Ptr* = POINTER TO Shape;\n"
    "     Sq* = RECORD (Shape) side*: INTEGER END;\n"
    "     SqPtr* = POINTER TO Sq;\n"
    "VAR counter*: INTEGER; inits*: INTEGER;\n"
    "PROCEDURE Add*(a, b: INTEGER): INTEGER;\n"
    "BEGIN INC(counter); RETURN a + b END Add;\n"
    "PROCEDURE Make*(side: INTEGER): Ptr;\n"
    "VAR s: SqPtr;\n"
    "BEGIN NEW(s); s.id := 1; s.side := side; RETURN s END Make;\n"
    "PROCEDURE Kind*(p: Ptr): INTEGER;\n"
    "VAR k: INTEGER;\n"
    "BEGIN\n"
    "  IF p IS SqPtr THEN k := 10 + p(SqPtr).side ELSE k := 0 END;\n"
    "  RETURN k\n"
    "END Kind;\n"
    "BEGIN counter := 100; inits := inits + 1\n"
    "END Lib.\n";

static const char *MAIN =
    "MODULE Main;\n"
    "IMPORT Lib;\n"
    "TYPE Tri = RECORD (Lib.Shape) base: INTEGER END;\n"
    "     TriPtr = POINTER TO Tri;\n"
    "VAR r*, kind1*, kind2*, kind3*, isTri*, cnt*: INTEGER; p: Lib.Ptr; t: TriPtr;\n"
    "BEGIN\n"
    "  r := Lib.Add(Lib.K, 5);\n"
    "  cnt := Lib.counter;\n"
    "  p := Lib.Make(4); kind1 := Lib.Kind(p);\n"
    "  IF p IS TriPtr THEN isTri := 1 ELSE isTri := 0 END;\n"
    "  NEW(t); t.id := 5; t.base := 9; p := t;\n"
    "  kind2 := Lib.Kind(p);\n"
    "  IF p IS TriPtr THEN isTri := isTri + 2 END;\n"
    "  kind3 := p(TriPtr).base\n"
    "END Main.\n";

static void test_basic(void)
{
    struct world w = {0};
    struct image im[8];
    char why[400];
    const char *bw;
    struct built *lib, *prog;
    int rc;

    lib = compile(&w, LIB, 0, why, sizeof why);
    check(lib != NULL, "Lib: %s", why);
    if (lib == NULL) {
        free_world(&w);
        return;
    }
    prog = compile(&w, MAIN, 1, why, sizeof why);
    check(prog != NULL, "Main: %s", why);
    if (prog != NULL) {
        rc = start(&w, prog, im, &bw);
        check(rc == 0, "Main did not run cleanly: status %d, %s", rc, bw != NULL ? bw : "bound");
        if (rc == 0) {
            check(read_var(&im[0], "r") == 12, "r = %lld", (long long)read_var(&im[0], "r"));
            check(read_var(&im[0], "cnt") == 101, "cnt = %lld", (long long)read_var(&im[0], "cnt"));
            check(read_var(&im[0], "kind1") == 14, "kind1 = %lld", (long long)read_var(&im[0], "kind1"));
            check(read_var(&im[0], "isTri") == 2, "isTri = %lld", (long long)read_var(&im[0], "isTri"));
            check(read_var(&im[0], "kind2") == 0, "kind2 = %lld", (long long)read_var(&im[0], "kind2"));
            check(read_var(&im[0], "kind3") == 9, "kind3 = %lld", (long long)read_var(&im[0], "kind3"));
            check(read_var(&im[1], "counter") == 101, "counter = %lld", (long long)read_var(&im[1], "counter"));
            check(read_var(&im[1], "inits") == 1, "inits = %lld", (long long)read_var(&im[1], "inits"));
        }
    }
    free_world(&w);
}

/* a chain: C uses B and A, B uses A. A's body runs once */
static void test_chain(void)
{
    static const char *A = "MODULE A; VAR n*: INTEGER; PROCEDURE Hit*(): INTEGER; BEGIN INC(n); RETURN n END Hit;\n"
                           "BEGIN n := n + 10 END A.\n";
    static const char *B = "MODULE B; IMPORT A; VAR b*: INTEGER; PROCEDURE F*(): INTEGER; BEGIN RETURN A.Hit() END F;\n"
                           "BEGIN b := A.n END B.\n";
    static const char *C = "MODULE C; IMPORT A, B; VAR x*, y*, z*, n*: INTEGER;\n"
                           "BEGIN x := B.F(); y := A.Hit(); z := B.b; n := A.n END C.\n";
    struct world w = {0};
    struct image im[8];
    char why[400];
    const char *bw;
    struct built *p;
    int rc;

    check(compile(&w, A, 0, why, sizeof why) != NULL, "A: %s", why);
    check(compile(&w, B, 0, why, sizeof why) != NULL, "B: %s", why);
    p = compile(&w, C, 1, why, sizeof why);
    check(p != NULL, "C: %s", why);
    if (p != NULL) {
        rc = start(&w, p, im, &bw);
        check(rc == 0, "C: status %d, %s", rc, bw != NULL ? bw : "bound");
        if (rc == 0) {
            check(read_var(&im[0], "x") == 11, "x = %lld", (long long)read_var(&im[0], "x"));
            check(read_var(&im[0], "y") == 12, "y = %lld", (long long)read_var(&im[0], "y"));
            check(read_var(&im[0], "z") == 10, "z = %lld", (long long)read_var(&im[0], "z"));
            check(read_var(&im[0], "n") == 12, "n = %lld", (long long)read_var(&im[0], "n"));
        }
    }
    free_world(&w);
}

/* change a library after Main was compiled: the binder must refuse */
static void test_rebuilt(const char *what, const char *from, const char *to, const char *expect)
{
    struct world w = {0}, w2 = {0};
    struct image im[8];
    char why[400], *lib2;
    const char *bw = NULL;
    struct built *prog, *l2;
    const char *at;

    check(compile(&w, LIB, 0, why, sizeof why) != NULL, "%s: Lib: %s", what, why);
    prog = compile(&w, MAIN, 1, why, sizeof why);
    check(prog != NULL, "%s: Main: %s", what, why);
    at = strstr(LIB, from);
    check(at != NULL, "%s: the text to change is not in Lib", what);
    if (prog != NULL && at != NULL) {
        size_t pre = (size_t)(at - LIB);

        lib2 = malloc(strlen(LIB) + strlen(to) + 1);
        memcpy(lib2, LIB, pre);
        strcpy(lib2 + pre, to);
        strcat(lib2, at + strlen(from));
        l2 = compile(&w2, lib2, 0, why, sizeof why);
        check(l2 != NULL, "%s: new Lib: %s", what, why);
        if (l2 != NULL) {
            /* bind Main's file against the rebuilt library */
            w2.mods[w2.n] = *prog; /* Main's file, its (unused) symbol unit is not freed twice */
            memset(&w2.mods[w2.n].sym, 0, sizeof w2.mods[w2.n].sym);
            w2.mods[w2.n].symtext = NULL;
            w2.mods[w2.n].file = prog->file;
            w2.mods[w2.n].size = prog->size;
            {
                int rc = start(&w2, &w2.mods[w2.n], im, &bw);

                if (expect == NULL) {
                    check(rc == 0 && bw == NULL, "%s: rc %d, %s", what, rc, bw != NULL ? bw : "bound");
                } else {
                    check(rc == -1 && bw != NULL && strcmp(bw, expect) == 0, "%s: rc %d, %s", what, rc,
                          bw != NULL ? bw : "bound");
                }
            }
            w2.mods[w2.n].file = NULL;
        }
        free(lib2);
    }
    free_world(&w);
    free_world(&w2);
}

/* ---- Kernel ---- */

static const char *KT =
    "MODULE KT;\n"
    "IMPORT Kernel;\n"
    "VAR h*, w1*, w2*, w3*, w4*, w5*, w6*, w7*, w8*, wr*, wr2*, c*, st*, sp*, ex*: INTEGER; info: Kernel.Info; name, buf, full: ARRAY 16 OF CHAR; i: INTEGER;\n"
    "BEGIN\n"
    "  name := \"hello\"; buf := \"abcdefg\";\n"
    "  FOR i := 0 TO 15 DO full[i] := \"x\" END;\n"
    "  h := Kernel.Open(name, Kernel.OpenRead + Kernel.OpenWrite);\n"
    "  w1 := Kernel.Write(h, buf, 0, 3);\n"
    "  w2 := Kernel.Write(h, buf, 0, 100);\n"
    "  w3 := Kernel.Write(h, buf, 0, -1);\n"
    "  w4 := Kernel.Write(h, buf, 2, 3);\n"
    "  w5 := Kernel.Write(h, buf, 20, 1);\n"
    "  w6 := Kernel.Write(h, buf, 16, 5);\n"
    "  w7 := Kernel.Write(h, buf, -1, 1);\n"
    "  w8 := Kernel.Read(h, buf, 14, 9);\n"
    "  c := 7; wr := Kernel.Wait(7, c);\n"
    "  wr2 := Kernel.Wait(99, c);\n"
    "  st := Kernel.Stat(\"data\", info);\n"
    "  sp := Kernel.Spawn(\"prog\", 9, buf);\n"
    "  st := st + Kernel.Open(full, 1) * 0 + Kernel.Create(\"newf\", Kernel.KindText, 0) * 0;\n"
    "  ex := Kernel.List(3, info) + Kernel.Seek(h, -2, Kernel.SeekEnd) * 0 + Kernel.Close(h) * 0\n"
    "END KT.\n";

static void test_kernel(void)
{
    struct world w = {0};
    struct image im[8];
    char why[400];
    const char *bw;
    struct built *k, *p;
    int rc;

    k = add_kernel(&w, why, sizeof why);
    check(k != NULL, "Kernel: %s", why);
    if (k == NULL) {
        free_world(&w);
        return;
    }
    check(strstr(k->symtext, "PROCEDURE Open*(name: ARRAY OF CHAR; flags: INTEGER): INTEGER;") != NULL,
          "Kernel.sym:\n%s", k->symtext);
    p = compile(&w, KT, 1, why, sizeof why);
    check(p != NULL, "KT: %s", why);
    if (p != NULL) {
        ncalls = 0;
        nwrote = 0;
        rc = start(&w, p, im, &bw);
        check(rc == 0, "KT: status %d, %s", rc, bw != NULL ? bw : "bound");
        if (rc == 0) {
            check(read_var(&im[0], "h") == 5, "h = %lld", (long long)read_var(&im[0], "h"));
            check(read_var(&im[0], "w1") == 3, "Write 3: %lld", (long long)read_var(&im[0], "w1"));
            check(read_var(&im[0], "w2") == 16, "Write 100 is cut to the array: %lld", (long long)read_var(&im[0], "w2"));
            check(read_var(&im[0], "w3") == -3, "Write -1 is EInval: %lld", (long long)read_var(&im[0], "w3"));
            check(read_var(&im[0], "w4") == 3, "Write at offset 2: %lld", (long long)read_var(&im[0], "w4"));
            check(read_var(&im[0], "w5") == -3, "an offset past the end is EInval: %lld", (long long)read_var(&im[0], "w5"));
            check(read_var(&im[0], "w6") == 0, "an offset at the end writes nothing: %lld", (long long)read_var(&im[0], "w6"));
            check(read_var(&im[0], "w7") == -3, "a negative offset is EInval: %lld", (long long)read_var(&im[0], "w7"));
            check(read_var(&im[0], "w8") == 0, "Read (the fake returns 0): %lld", (long long)read_var(&im[0], "w8"));
            check(read_var(&im[0], "wr") == 0, "Wait: %lld", (long long)read_var(&im[0], "wr"));
            check(read_var(&im[0], "wr2") == -11, "Wait for a stranger: %lld", (long long)read_var(&im[0], "wr2"));
            check(read_var(&im[0], "c") == 42, "the exit code reached the VAR parameter, and an error left it: c = %lld",
                  (long long)read_var(&im[0], "c"));
            check(ncalls >= 12, "calls made: %d", ncalls);
            if (ncalls >= 12) {
                int64_t buf = calls[1].a[1];

                check(calls[0].sys == 6 && calls[0].has_name && strcmp(calls[0].name, "hello") == 0 && calls[0].a[1] == 5 &&
                          calls[0].a[2] == 3,
                      "Open: sys %lld name '%s' len %lld flags %lld", (long long)calls[0].sys, calls[0].name,
                      (long long)calls[0].a[1], (long long)calls[0].a[2]);
                check(calls[1].sys == 4 && calls[1].a[0] == 5 && calls[1].a[2] == 3, "Write 3: h %lld n %lld",
                      (long long)calls[1].a[0], (long long)calls[1].a[2]);
                check(calls[2].sys == 4 && calls[2].a[1] == buf && calls[2].a[2] == 16, "Write cut: n %lld", (long long)calls[2].a[2]);
                check(calls[3].sys == 4 && calls[3].a[1] == buf + 2 && calls[3].a[2] == 3, "Write at 2: addr %+lld n %lld",
                      (long long)(calls[3].a[1] - buf), (long long)calls[3].a[2]);
                check(calls[4].sys == 4 && calls[4].a[1] == buf + 16 && calls[4].a[2] == 0, "Write at the end: n %lld",
                      (long long)calls[4].a[2]);
                check(calls[5].sys == 5 && calls[5].a[1] == buf + 14 && calls[5].a[2] == 2, "Read cut to what is left: n %lld",
                      (long long)calls[5].a[2]);
                check(calls[6].sys == 16 && calls[6].a[0] == 7, "Wait: id %lld", (long long)calls[6].a[0]);
                check(calls[7].sys == 16 && calls[7].a[0] == 99, "Wait 99");
                check(calls[8].sys == 9 && calls[8].has_name && strcmp(calls[8].name, "data") == 0 && calls[8].a[1] == 4 &&
                          calls[8].a[2] != 0,
                      "Stat: name '%s' len %lld buffer %llx", calls[8].name, (long long)calls[8].a[1],
                      (unsigned long long)calls[8].a[2]);
                check(calls[9].sys == 15 && strcmp(calls[9].name, "prog") == 0 && calls[9].a[1] == 4 && calls[9].a[2] == 9 &&
                          calls[9].a[3] != 0 && calls[9].a[4] == 16,
                      "Spawn: name '%s' len %lld arg %lld msg %llx msglen %lld", calls[9].name, (long long)calls[9].a[1],
                      (long long)calls[9].a[2], (unsigned long long)calls[9].a[3], (long long)calls[9].a[4]);
                check(calls[10].sys == 6 && calls[10].a[1] == 16, "an unterminated name is as long as its array: %lld",
                      (long long)calls[10].a[1]);
                check(calls[11].sys == 11 && strcmp(calls[11].name, "newf") == 0 && calls[11].a[2] == 1 && calls[11].a[3] == 0,
                      "Create: name '%s' kind %lld rec %lld", calls[11].name, (long long)calls[11].a[2], (long long)calls[11].a[3]);
            }
            check(nwrote == 3 + 16 + 3 && memcmp(wrote, "abc", 3) == 0 && memcmp(wrote + 19, "cde", 3) == 0,
                  "bytes written: %zu", nwrote);
        }
    }
    free_world(&w);
}

static const char *KE =
    "MODULE KE;\n"
    "IMPORT Kernel;\n"
    "VAR r1*, r2*, r3*, r4*, r5*, r6*, r7*, r8*, k1*, k2*, k3*, k4*, k5*: INTEGER;\n"
    "BEGIN\n"
    "  k1 := Kernel.EventCreate; k2 := Kernel.EventCounting; k3 := Kernel.EventForever;\n"
    "  k4 := Kernel.ETimeout; k5 := Kernel.EDeadlock;\n"
    "  r1 := Kernel.EventOpen(\"go\", Kernel.EventCreate + Kernel.EventCounting);\n"
    "  r2 := Kernel.EventWait(3, 250);\n"
    "  r3 := Kernel.EventCause(3);\n"
    "  r4 := Kernel.EventReset(4);\n"
    "  r5 := Kernel.EventProbe(5);\n"
    "  r6 := Kernel.EventClose(6) + Kernel.EventWait(3, Kernel.EventForever) * 0;\n"
    "  r7 := Kernel.CpuId();\n"
    "  r8 := Kernel.Ticks()\n"
    "END KE.\n";

static void test_kernel_events(void)
{
    struct world w = {0};
    struct image im[8];
    char why[400];
    const char *bw;
    struct built *k, *p;
    int rc;

    k = add_kernel(&w, why, sizeof why);
    check(k != NULL, "Kernel: %s", why);
    if (k == NULL) {
        free_world(&w);
        return;
    }
    p = compile(&w, KE, 1, why, sizeof why);
    check(p != NULL, "KE: %s", why);
    if (p != NULL) {
        ncalls = 0;
        nwrote = 0;
        rc = start(&w, p, im, &bw);
        check(rc == 0, "KE: status %d, %s", rc, bw != NULL ? bw : "bound");
        if (rc == 0) {
            check(read_var(&im[0], "k1") == 1 && read_var(&im[0], "k2") == 2 && read_var(&im[0], "k3") == -1 &&
                      read_var(&im[0], "k4") == -14 && read_var(&im[0], "k5") == -15,
                  "constants: %lld %lld %lld %lld %lld", (long long)read_var(&im[0], "k1"),
                  (long long)read_var(&im[0], "k2"), (long long)read_var(&im[0], "k3"),
                  (long long)read_var(&im[0], "k4"), (long long)read_var(&im[0], "k5"));
            check(ncalls == 9, "calls made: %d", ncalls);
            if (ncalls == 9) {
                check(calls[0].sys == 18 && calls[0].has_name && strcmp(calls[0].name, "go") == 0 &&
                          calls[0].a[1] == 2 && calls[0].a[2] == 3,
                      "EventOpen: sys %lld name '%s' len %lld flags %lld", (long long)calls[0].sys, calls[0].name,
                      (long long)calls[0].a[1], (long long)calls[0].a[2]);
                check(calls[1].sys == 21 && calls[1].a[0] == 3 && calls[1].a[1] == 250, "EventWait: %lld %lld",
                      (long long)calls[1].a[0], (long long)calls[1].a[1]);
                check(calls[2].sys == 20 && calls[2].a[0] == 3, "EventCause");
                check(calls[3].sys == 22 && calls[3].a[0] == 4, "EventReset");
                check(calls[4].sys == 23 && calls[4].a[0] == 5, "EventProbe");
                check(calls[5].sys == 19 && calls[5].a[0] == 6, "EventClose");
                check(calls[6].sys == 21 && calls[6].a[0] == 3 && calls[6].a[1] == -1, "EventWait forever: %lld",
                      (long long)calls[6].a[1]);
                check(calls[7].sys == 24, "CpuId: sys %lld", (long long)calls[7].sys);
                check(calls[8].sys == 25, "Ticks: sys %lld", (long long)calls[8].sys);
            }
        }
    }
    free_world(&w);
}

/* ---- the standard library, from oberon/lib ---- */

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;

    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n + 1);
    if (buf != NULL) {
        buf[fread(buf, 1, (size_t)n, f)] = '\0';
    }
    fclose(f);
    return buf;
}

/* Kernel and the library modules named, in the order given (each may use the ones before). */
static int load_stdlib(struct world *w, const char *const *names, char *why, size_t cap)
{
    if (add_kernel(w, why, cap) == NULL) {
        return -1;
    }
    for (int i = 0; names[i] != NULL; i++) {
        char path[100], *src;
        struct built *b;

        snprintf(path, sizeof path, "oberon/lib/%s.mod", names[i]);
        src = slurp(path);
        if (src == NULL) {
            snprintf(why, cap, "cannot read %s (run the tests from the project root)", path);
            return -1;
        }
        b = compile(w, src, 0, why, cap);
        free(src);
        if (b == NULL) {
            char m[800];

            snprintf(m, sizeof m, "%s: %.500s", names[i], why);
            snprintf(why, cap, "%.590s", m);
            return -1;
        }
    }
    return 0;
}

/* Run a program on top of the library, with the fake kernel reset. Returns 0 if it ran. */
static int run_with(struct world *w, const char *const *libs, const char *src, struct image *im,
                    const char *what, const char *data)
{
    char why[600];
    const char *bw;
    struct built *p;
    int rc;

    if (w->n == 0 && load_stdlib(w, libs, why, sizeof why) != 0) {
        check(0, "%s: %s", what, why);
        return -1;
    }
    p = compile(w, src, 1, why, sizeof why);
    check(p != NULL, "%s: program: %s", what, why);
    if (p == NULL) {
        return -1;
    }
    ncalls = 0;
    nwrote = 0;
    read_data = data;
    read_pos = 0;
    rc = start(w, p, im, &bw);
    check(rc == 0, "%s: status %d, %s", what, rc, bw != NULL ? bw : "bound");
    return rc;
}

static void compare_res(const char *what, const struct image *im, const int64_t *want, int n)
{
    for (int i = 0; i < n; i++) {
        int64_t got = read_elem(im, "res", i);

        check(got == want[i], "%s: res[%d] = %lld, want %lld", what, i, (long long)got, (long long)want[i]);
    }
}

static void test_strings_lib(void)
{
    static const char *const libs[] = {"Strings", NULL};
    static const char *SS =
        "MODULE SS; IMPORT Strings;\n"
        "VAR res*: ARRAY 40 OF INTEGER; s, t, u: ARRAY 8 OF CHAR; full: ARRAY 4 OF CHAR; small: ARRAY 4 OF CHAR;\n"
        "  big: ARRAY 30 OF CHAR; x, i, k: INTEGER;\n"
        "PROCEDURE Eq(k: INTEGER; VAR a: ARRAY OF CHAR; b: ARRAY OF CHAR);\n"
        "BEGIN IF Strings.Equal(a, b) THEN res[k] := 1 ELSE res[k] := 0 END END Eq;\n"
        "PROCEDURE Num(k: INTEGER; text: ARRAY OF CHAR; VAR v: INTEGER; keep: INTEGER);\n"
        "  VAR ok: BOOLEAN;\n"
        "BEGIN v := keep; ok := Strings.StrToInt(text, v);\n"
        "  IF ok THEN res[k] := v ELSE res[k] := -999 - v END END Num;\n"
        "BEGIN\n"
        "  res[0] := Strings.Length(\"hello\");\n"
        "  FOR i := 0 TO 3 DO full[i] := \"x\" END;\n"
        "  res[1] := Strings.Length(full);\n"
        "  Strings.Copy(\"hello world\", s); res[2] := Strings.Length(s); res[3] := ORD(s[6]);\n"
        "  Strings.Copy(\"ab\", t); Strings.Append(\"cd\", t); res[4] := Strings.Length(t);\n"
        "  Strings.Append(\"123456789\", t); res[5] := Strings.Length(t); res[6] := ORD(t[6]);\n"
        "  res[7] := Strings.Compare(\"abc\", \"abd\"); res[8] := Strings.Compare(\"abc\", \"ab\");\n"
        "  res[9] := Strings.Compare(\"\", \"\"); res[10] := Strings.Compare(\"b\", \"abc\");\n"
        "  res[11] := Strings.Pos(\"lo\", \"hello\"); res[12] := Strings.Pos(\"zz\", \"hello\"); res[13] := Strings.Pos(\"\", \"x\");\n"
        "  res[14] := Strings.Pos(\"hello!\", \"hello\");\n"
        "  Strings.IntToStr(0, u); Eq(15, u, \"0\");\n"
        "  Strings.IntToStr(-7, u); Eq(16, u, \"-7\");\n"
        "  Strings.IntToStr(12345, big); Eq(17, big, \"12345\");\n"
        "  Strings.IntToStr(-12345, big); Eq(18, big, \"-12345\");\n"
        "  Strings.IntToStr(9223372036854775807, big); Eq(19, big, \"9223372036854775807\");\n"
        "  Strings.IntToStr(-9223372036854775807 - 1, big); Eq(20, big, \"-9223372036854775808\");\n"
        "  Strings.IntToStr(12345, small); Eq(21, small, \"123\");\n"
        "  Strings.IntToStr(-5, small); Eq(22, small, \"-5\");\n"
        "  Strings.IntToStr(10, small); Eq(23, small, \"10\");\n"
        "  Num(24, \"123\", x, 0); Num(25, \"-45\", x, 0); Num(26, \"  +7  \", x, 0);\n"
        "  Num(27, \"12x\", x, 55); Num(28, \"\", x, 55); Num(29, \"-\", x, 55);\n"
        "  Num(30, \"9223372036854775807\", x, 0); Num(31, \"9223372036854775808\", x, 55);\n"
        "  Num(32, \"1 2\", x, 55);\n"
        "  Strings.Copy(\"abc\", u); Strings.Copy(\"\", u); Eq(33, u, \"\");\n"
        "  Strings.IntToStr(5, big); Strings.Append(big, big); k := Strings.Length(big); res[34] := k\n"
        "END SS.\n";
    const int64_t want[] = {5, 4, 7, 'w', 4, 7, '3', -1, 1, 0, 1, 3, -1, 0, -1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 123, -45, 7,
                            -999 - 55, -999 - 55, -999 - 55, 9223372036854775807ll, -999 - 55, -999 - 55, 1, 2};
    struct world w = {0};
    struct image im[8];

    if (run_with(&w, libs, SS, im, "Strings", "") == 0) {
        compare_res("Strings", &im[0], want, (int)(sizeof want / sizeof want[0]));
    }
    free_world(&w);
}

static void test_out_lib(void)
{
    static const char *const libs[] = {"Strings", "Reals", "Out", NULL};
    static const char *OS =
        "MODULE OS; IMPORT Out;\n"
        "BEGIN\n"
        "  Out.String(\"hi\"); Out.Char(\"!\"); Out.Ln; Out.Int(42, 5); Out.Int(-7, 0); Out.Ln;\n"
        "  Out.Hex(255); Out.Char(\" \"); Out.Hex(-1); Out.Bool(TRUE); Out.Bool(FALSE); Out.String(\"\")\n"
        "END OS.\n";
    static const char *OS2 = "MODULE OS2; IMPORT Out; BEGIN Out.String(\"hello\") END OS2.\n";
    struct world w = {0};
    struct image im[8];

    short_write = 0;
    if (run_with(&w, libs, OS, im, "Out", "") == 0) {
        const char *want = "hi!\n   42-7\n00000000000000FF FFFFFFFFFFFFFFFFTRUEFALSE";

        check(nwrote == strlen(want) && memcmp(wrote, want, nwrote) == 0, "Out wrote %zu bytes: '%.*s'", nwrote,
              (int)nwrote, wrote);
    }
    free_world(&w);
    short_write = 2; /* the kernel takes two bytes of "hello": the rest goes a character at a time */
    if (run_with(&w, libs, OS2, im, "Out short write", "") == 0) {
        check(nwrote == 5 && memcmp(wrote, "hello", 5) == 0, "Out short write: '%.*s'", (int)nwrote, wrote);
    }
    short_write = 0;
    free_world(&w);
}

static void test_in_lib(void)
{
    static const char *const libs[] = {"Strings", "Reals", "In", NULL};
    static const char *IS =
        "MODULE InT; IMPORT In, Strings;\n"
        "VAR res*: ARRAY 12 OF INTEGER; s: ARRAY 10 OF CHAR; x: INTEGER; ok: BOOLEAN;\n"
        "BEGIN\n"
        "  ok := In.Line(s); res[0] := ORD(ok); res[1] := Strings.Length(s); res[2] := ORD(s[0]);\n"
        "  x := 0; ok := In.Int(x); res[3] := ORD(ok); res[4] := x;\n"
        "  x := 5; ok := In.Int(x); res[5] := ORD(ok); res[6] := x;\n"
        "  ok := In.Line(s); res[7] := ORD(ok); res[8] := Strings.Length(s);\n"
        "  ok := In.Line(s); res[9] := ORD(ok); res[10] := Strings.Length(s)\n"
        "END InT.\n";
    const int64_t want[] = {1, 3, 'a', 1, -17, 0, 5, 1, 0, 0, 0};
    struct world w = {0};
    struct image im[8];

    if (run_with(&w, libs, IS, im, "In", "abc\n  -17 \nzz\n\n") == 0) {
        compare_res("In", &im[0], want, (int)(sizeof want / sizeof want[0]));
    }
    free_world(&w);
}

static void test_hello(void)
{
    static const char *const libs[] = {"Strings", "Reals", "Out", "In", NULL};
    struct world w = {0};
    struct image im[8];
    char *src = slurp("oberon/examples/Hello.mod");

    check(src != NULL, "cannot read oberon/examples/Hello.mod (run the tests from the project root)");
    if (src != NULL) {
        const char *want = "What is your name? Hello, Ada!\n";

        if (run_with(&w, libs, src, im, "Hello", "Ada\n") == 0) {
            check(nwrote == strlen(want) && memcmp(wrote, want, nwrote) == 0, "Hello wrote '%.*s'", (int)nwrote, wrote);
        }
        free_world(&w);
        want = "What is your name? Hello, nobody\n"; /* end of file */
        if (run_with(&w, libs, src, im, "Hello at end of file", "") == 0) {
            check(nwrote == strlen(want) && memcmp(wrote, want, nwrote) == 0, "Hello wrote '%.*s'", (int)nwrote, wrote);
        }
        free_world(&w);
        free(src);
    }
}

static void test_files_lib(void)
{
    static const char *const libs[] = {"Files", NULL};
    static const char *FS =
        "MODULE FS; IMPORT Files;\n"
        "VAR res*: ARRAY 20 OF INTEGER; buf: ARRAY 16 OF CHAR; n: INTEGER; ok: BOOLEAN;\n"
        "BEGIN\n"
        "  res[0] := Files.Size(\"data\"); res[1] := Files.Kind(\"data\"); res[2] := Files.Flags(\"data\");\n"
        "  res[3] := ORD(Files.Exists(\"nofile\")); res[4] := Files.Size(\"nofile\"); res[5] := ORD(Files.Exists(\"data\"));\n"
        "  ok := Files.ReadFile(\"data\", buf, n); res[6] := ORD(ok); res[7] := n; res[8] := ORD(buf[n - 1]);\n"
        "  res[9] := ORD(buf[15]);\n"
        "  ok := Files.ReadFile(\"nofile\", buf, n); res[10] := ORD(ok); res[11] := n;\n"
        "  buf := \"wxyz\";\n"
        "  ok := Files.WriteFile(\"out\", buf, 4); res[12] := ORD(ok);\n"
        "  ok := Files.WriteFile(\"out\", buf, 17); res[13] := ORD(ok)\n"
        "END FS.\n";
    static const char *FS2 =
        "MODULE FS2; IMPORT Files;\n"
        "VAR res*: ARRAY 4 OF INTEGER; buf: ARRAY 16 OF CHAR; n: INTEGER; ok: BOOLEAN;\n"
        "BEGIN ok := Files.ReadFile(\"data\", buf, n); res[0] := ORD(ok); res[1] := n; res[2] := ORD(buf[5]) END FS2.\n";
    const int64_t want[] = {1234, 2, 1, 0, -4, 1, 1, 16, 'F', 'F', 0, 0, 1, 0};
    struct world w = {0};
    struct image im[8];

    if (run_with(&w, libs, FS, im, "Files", "0123456789ABCDEFGHIJ") == 0) {
        compare_res("Files", &im[0], want, (int)(sizeof want / sizeof want[0]));
        /* the calls WriteFile made: remove, open for writing with create, write, close */
        check(ncalls >= 4, "calls: %d", ncalls);
        if (ncalls >= 4) {
            int i = ncalls - 4;

            check(calls[i].sys == 12 && strcmp(calls[i].name, "out") == 0, "WriteFile removes first: %lld '%s'",
                  (long long)calls[i].sys, calls[i].name);
            check(calls[i + 1].sys == 6 && calls[i + 1].a[2] == 6, "WriteFile opens for write+create: %lld", (long long)calls[i + 1].a[2]);
            check(calls[i + 2].sys == 4 && calls[i + 2].a[0] == 5 && calls[i + 2].a[2] == 4, "WriteFile writes 4 bytes");
            check(calls[i + 3].sys == 7 && calls[i + 3].a[0] == 5, "WriteFile closes");
        }
        check(nwrote == 4 && memcmp(wrote, "wxyz", 4) == 0, "bytes written: %zu", nwrote);
    }
    free_world(&w);
    if (run_with(&w, libs, FS2, im, "Files short file", "hello") == 0) {
        const int64_t want2[] = {1, 5, 0}; /* a NUL follows the five bytes */

        compare_res("Files short file", &im[0], want2, 3);
    }
    free_world(&w);
}

/* REAL across modules: an exported constant, variable and procedures, and a changed signature */
static const char *RLIB =
    "MODULE RLib;\n"
    "CONST Half* = 0.5; Big* = 1.0E+100; Neg* = -2.75; NegZero* = -0.0;\n"
    "VAR level*: REAL; count*: INTEGER;\n"
    "PROCEDURE Scale*(x, k: REAL): REAL;\n"
    "BEGIN INC(count); level := x * k; RETURN level END Scale;\n"
    "PROCEDURE Cnt*(): INTEGER; RETURN count END Cnt;\n"
    "PROCEDURE Fl*(i: INTEGER): REAL; RETURN FLT(i) * Half END Fl;\n"
    "BEGIN level := 1.25 END RLib.\n";

static const char *RMAIN =
    "MODULE RMain;\n"
    "IMPORT RLib;\n"
    "VAR a*, b*, c*, d*, e*: REAL; n*, big*: INTEGER;\n"
    "BEGIN\n"
    "  a := RLib.Scale(RLib.Half, 8.0);\n"      /* 4.0 */
    "  b := RLib.level + RLib.Neg;\n"            /* 4.0 - 2.75 = 1.25 */
    "  c := RLib.Fl(5);\n"                       /* 2.5 */
    "  c := RLib.Scale(RLib.Big, 1.0); c := RLib.Fl(5);\n"
    "  d := RLib.level / 1.0E+90;\n"             /* 1e10 */
    "  e := RLib.NegZero;\n"
    "  n := RLib.Cnt();\n"
    "  IF RLib.Big > 1.0E+99 THEN big := 1 ELSE big := 0 END\n"
    "END RMain.\n";

static double real_var(const struct image *im, const char *name)
{
    int64_t v = read_var(im, name);
    double d;

    memcpy(&d, &v, sizeof d);
    return d;
}

static void test_real_modules(void)
{
    struct world w = {0};
    struct image im[8];
    char why[400];
    const char *bw;
    struct built *p;
    int rc;

    check(compile(&w, RLIB, 0, why, sizeof why) != NULL, "RLib: %s", why);
    p = compile(&w, RMAIN, 1, why, sizeof why);
    check(p != NULL, "RMain: %s", why);
    if (p != NULL) {
        rc = start(&w, p, im, &bw);
        check(rc == 0, "RMain: status %d, %s", rc, bw != NULL ? bw : "bound");
        if (rc == 0) {
            check(real_var(&im[0], "a") == 4.0, "a = %g", real_var(&im[0], "a"));
            check(real_var(&im[0], "b") == 1.25, "b = %g", real_var(&im[0], "b"));
            check(real_var(&im[0], "c") == 2.5, "c = %g", real_var(&im[0], "c"));
            check(real_var(&im[0], "d") == 1.0E+100 / 1.0E+90, "d = %g", real_var(&im[0], "d"));
            check(read_var(&im[0], "e") == (int64_t)0x8000000000000000ull, "e = %llx",
                  (unsigned long long)read_var(&im[0], "e"));
            check(read_var(&im[0], "n") == 2, "n = %lld", (long long)read_var(&im[0], "n"));
            check(read_var(&im[0], "big") == 1, "big = %lld", (long long)read_var(&im[0], "big"));
        }
    }
    free_world(&w);
    {
        /* a REAL parameter that becomes INTEGER, and an exported REAL constant that changes */
        struct world w2 = {0};
        const char *changed = "MODULE RLib;\nCONST Half* = 0.25; Big* = 1.0E+100; Neg* = -2.75; NegZero* = -0.0;\n"
                              "VAR level*: REAL; count*: INTEGER;\n"
                              "PROCEDURE Scale*(x, k: REAL): REAL;\nBEGIN INC(count); level := x * k; RETURN level END Scale;\n"
                              "PROCEDURE Cnt*(): INTEGER; RETURN count END Cnt;\n"
                              "PROCEDURE Fl*(i: INTEGER): REAL; RETURN FLT(i) * Half END Fl;\n"
                              "BEGIN level := 1.25 END RLib.\n";
        struct world w3 = {0};
        struct built *l2;

        check(compile(&w2, RLIB, 0, why, sizeof why) != NULL, "RLib again: %s", why);
        p = compile(&w2, RMAIN, 1, why, sizeof why);
        check(p != NULL, "RMain again: %s", why);
        l2 = compile(&w3, changed, 0, why, sizeof why);
        check(l2 != NULL, "changed RLib: %s", why);
        if (p != NULL && l2 != NULL) {
            struct world mix = {0};

            /* RMain from the first world, the library from the second */
            mix.mods[0] = w3.mods[0];
            mix.mods[1] = w2.mods[1];
            mix.n = 2;
            rc = start(&mix, &mix.mods[1], im, &bw);
            check(rc != 0 && bw != NULL && strstr(bw, "signature mismatch") != NULL,
                  "a changed REAL constant must be refused: rc %d, %s", rc, bw != NULL ? bw : "bound");
        }
        free_world(&w2);
        free_world(&w3);
    }
}

static uint64_t rng = 88172645463325252ull;

static uint64_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

/* ---- Reals and Math, against the C library ---- */

/* Call the exported procedure `name` of image im with integer arguments (REAL ones as bits);
   the result comes back in a0. Returns 0 if it returned normally. */
static int call_export(const struct image *im, const char *name, int n, const int64_t *args, int64_t *result)
{
    const struct rvcf_export *e = rvcf_find_export(&im->f, name);
    enum rv_stop st;

    if (e == NULL) {
        return -1;
    }
    memset(sim.x, 0, sizeof sim.x);
    sim.pc = im->base + e->offset;
    sim.x[1] = STOP;
    sim.x[2] = BASE + MEMSZ - 64;
    for (int i = 0; i < n; i++) {
        sim.x[10 + i] = (uint64_t)args[i];
    }
    sim.steps = 0;
    sim.max_steps = 200000000;
    st = rv_run(&sim);
    sim.max_steps = 50000000;
    *result = (int64_t)sim.x[10];
    return st == RV_RETURNED ? 0 : 1;
}

static int64_t dbits(double d)
{
    int64_t v;

    memcpy(&v, &d, sizeof v);
    return v;
}

static double bitsd(int64_t v)
{
    double d;

    memcpy(&d, &v, sizeof d);
    return d;
}

static void read_text(const struct image *im, const char *name, char *out, size_t cap)
{
    const struct rvcf_export *e = rvcf_find_export(&im->f, name);

    out[0] = '\0';
    if (e != NULL) {
        rv_read(&sim, im->base + e->offset, out, cap);
        out[cap - 1] = '\0';
    }
}

static void write_text(const struct image *im, const char *name, const char *text)
{
    const struct rvcf_export *e = rvcf_find_export(&im->f, name);

    if (e != NULL) {
        rv_write(&sim, im->base + e->offset, text, strlen(text) + 1);
    }
}

/* the distance in units of the last place between two finite doubles of the same sign */
static double ulps(double got, double want)
{
    if (got == want) {
        return 0;
    }
    if (got != got || want != want) {
        return 1e30;
    }
    {
        double u = nextafter(fabs(want), INFINITY) - fabs(want);

        return u == 0 ? 1e30 : fabs(got - want) / u;
    }
}

static void test_reals_lib(void)
{
    static const char *const libs[] = {"Strings", "Reals", "Math", NULL};
    static const char *RT =
        "MODULE RT; IMPORT Reals, Math;\n"
        "VAR buf*: ARRAY 400 OF CHAR; inp*: ARRAY 80 OF CHAR; val*: REAL; ok*: INTEGER;\n"
        "PROCEDURE Sci*(x: REAL; n: INTEGER); BEGIN Reals.ToSci(x, n, buf) END Sci;\n"
        "PROCEDURE Fix*(x: REAL; d: INTEGER); BEGIN Reals.ToFixed(x, d, buf) END Fix;\n"
        "PROCEDURE Par*; VAR r: REAL; BEGIN IF Reals.Parse(inp, r) THEN ok := 1; val := r ELSE ok := 0; val := 0.0 END END Par;\n"
        "PROCEDURE Sqrt*(x: REAL): REAL; RETURN Math.sqrt(x) END Sqrt;\n"
        "PROCEDURE Exp*(x: REAL): REAL; RETURN Math.exp(x) END Exp;\n"
        "PROCEDURE Ln*(x: REAL): REAL; RETURN Math.ln(x) END Ln;\n"
        "PROCEDURE Sin*(x: REAL): REAL; RETURN Math.sin(x) END Sin;\n"
        "PROCEDURE Cos*(x: REAL): REAL; RETURN Math.cos(x) END Cos;\n"
        "PROCEDURE Atan*(x: REAL): REAL; RETURN Math.arctan(x) END Atan;\n"
        "PROCEDURE Atan2*(y, x: REAL): REAL; RETURN Math.arctan2(y, x) END Atan2;\n"
        "PROCEDURE Inf*(): REAL; RETURN Math.inf END Inf;\n"
        "PROCEDURE Nan*(): REAL; RETURN Math.nan END Nan;\n"
        "END RT.\n";
    struct world w = {0};
    struct image im[8];
    char got[400], want[400];
    int64_t args[2], r;
    double inf = INFINITY, nan = NAN;

    if (run_with(&w, libs, RT, im, "Reals", "") != 0) {
        free_world(&w);
        return;
    }
#define SCI(x, n)                                                                                     \
    do {                                                                                              \
        double x_ = (x);                                                                              \
        int n_ = (n);                                                                                 \
        args[0] = dbits(x_);                                                                          \
        args[1] = n_;                                                                                 \
        check(call_export(&im[0], "Sci", 2, args, &r) == 0, "Sci did not return");                    \
        read_text(&im[0], "buf", got, sizeof got);                                                    \
        if (x_ != x_) {                                                                               \
            snprintf(want, sizeof want, "NaN");                                                       \
        } else if (x_ == inf) {                                                                       \
            snprintf(want, sizeof want, "Inf");                                                       \
        } else if (x_ == -inf) {                                                                      \
            snprintf(want, sizeof want, "-Inf");                                                      \
        } else {                                                                                      \
            snprintf(want, sizeof want, "%.*E", n_ - 1, x_);                                          \
        }                                                                                             \
        check(strcmp(got, want) == 0, "ToSci(%.17g, %d) = '%s', want '%s'", x_, n_, got, want);        \
    } while (0)
#define FIX(x, d)                                                                                     \
    do {                                                                                              \
        double x_ = (x);                                                                              \
        int d_ = (d);                                                                                 \
        args[0] = dbits(x_);                                                                          \
        args[1] = d_;                                                                                 \
        check(call_export(&im[0], "Fix", 2, args, &r) == 0, "Fix did not return");                    \
        read_text(&im[0], "buf", got, sizeof got);                                                    \
        snprintf(want, sizeof want, "%.*f", d_, x_);                                                  \
        check(strcmp(got, want) == 0, "ToFixed(%.17g, %d) = '%s', want '%s'", x_, d_, got, want);      \
    } while (0)

    {
        static const double sv[] = {0.0, -0.0, 1.0, -1.0, 0.1, 0.5, 2.5, 9.995, 0.3, 1.0 / 3.0, 123456789.0,
                                    1e22, 1e23, 1e-5, 1e100, 1e-100, 1e300, 1e-300, 5e-324, 2.2250738585072014e-308,
                                    1.7976931348623157e308, 9007199254740993.0, 4.35, 0.125, 0.375, 999.5, 9.5, 99.5,
                                    0.05, 0.95, 0.0049, 1e15, 123.456};
        static const int ns[] = {1, 2, 3, 5, 10, 16, 17, 20, 40};

        for (size_t i = 0; i < sizeof sv / sizeof sv[0]; i++) {
            for (size_t j = 0; j < sizeof ns / sizeof ns[0]; j++) {
                SCI(sv[i], ns[j]);
                SCI(-sv[i], ns[j]);
            }
        }
        for (size_t i = 0; i < sizeof sv / sizeof sv[0]; i++) {
            if (fabs(sv[i]) < 1e30 && fabs(sv[i]) > 1e-12) {
                for (int d = 0; d <= 20; d += (d < 4 ? 1 : 8)) {
                    FIX(sv[i], d);
                    FIX(-sv[i], d);
                }
            }
            FIX(sv[i] > 1e300 || sv[i] < 1e-300 ? 0.0 : sv[i], 0);
        }
        FIX(1e22, 0);
        FIX(1.7976931348623157e308, 2);
        FIX(5e-324, 20);
        FIX(0.5, 0);
        FIX(1.5, 0);
        FIX(0.05, 1);
        FIX(0.0049, 2);
        FIX(0.005, 2);
        FIX(-0.04, 1);
        FIX(-0.0, 2);
        SCI(inf, 5);
        SCI(-inf, 5);
        SCI(nan, 5);
        args[0] = dbits(nan);
        args[1] = 2;
        check(call_export(&im[0], "Fix", 2, args, &r) == 0, "Fix NaN");
        read_text(&im[0], "buf", got, sizeof got);
        check(strcmp(got, "NaN") == 0, "ToFixed NaN = '%s'", got);
        for (int t = 0; t < 1500; t++) { /* random bit patterns: any exponent */
            uint64_t b = rnd();
            double x;

            b &= ~(uint64_t)0x7ff0000000000000ull;
            b |= (uint64_t)(rnd() % 2047) << 52;
            memcpy(&x, &b, sizeof x);
            if (x == x && fabs(x) != inf) {
                SCI(x, 1 + (int)(rnd() % 20));
            }
        }
        for (int t = 0; t < 1000; t++) { /* ordinary sizes for fixed */
            double x = (double)(int64_t)(rnd() % 2000000001) / (double)(1 + rnd() % 100000);

            if (rnd() & 1) {
                x = -x;
            }
            FIX(x, (int)(rnd() % 12));
        }
    }
#undef SCI
#undef FIX

#define PARSE(text, expect_ok)                                                                        \
    do {                                                                                              \
        write_text(&im[0], "inp", text);                                                              \
        check(call_export(&im[0], "Par", 0, args, &r) == 0, "Par did not return");                    \
        check(read_var(&im[0], "ok") == (expect_ok), "Parse('%s'): ok = %lld", text,                  \
              (long long)read_var(&im[0], "ok"));                                                     \
    } while (0)
    {
        static const char *const good[] = {"0", "-0", "+1", "3.14159", "-2.5E+3", "  42  ", "1e-5", ".5", "5.", "0.1",
                                           "0.2", "0.3", "123456789012345", "1E22", "1E23", "1e-22", "1e-23", "007",
                                           "0.000001", "100000000000000000000", "2.2250738585072014E-308", "1E-320",
                                           "1.7976931348623157E+308", "1E400", "1E-400", "-1E400", "12345.6789e2",
                                           "9007199254740992", "9007199254740993", "0.30000000000000004"};

        for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
            double want = strtod(good[i], NULL), v;
            int digits = 0;

            PARSE(good[i], 1);
            v = bitsd(read_var(&im[0], "val"));
            for (const char *q = good[i]; *q != '\0' && *q != 'e' && *q != 'E'; q++) {
                digits += (*q >= '0' && *q <= '9');
            }
            check(v == want || ulps(v, want) <= 2, "Parse('%s') = %.17g, want %.17g", good[i], v, want);
            if (digits <= 15 && strcmp(good[i], "1E-320") != 0 && strcmp(good[i], "1e-23") != 0 &&
                strcmp(good[i], "1E23") != 0 && fabs(want) > 2.3e-308) {
                check(dbits(v) == dbits(want), "Parse('%s') = %.17g is not the nearest double %.17g", good[i], v, want);
            }
        }
        {
            static const char *const bad[] = {"", " ", "abc", "1.2.3", "1E", "1E+", "-", ".", "+.", "1 2", "0x10", "--1",
                                              "1e5x", "E5"};

            for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
                PARSE(bad[i], 0);
            }
        }
        for (int t = 0; t < 300; t++) { /* random decimals of up to 15 digits and exponents within 22: exact */
            char text[64];
            int nd = 1 + (int)(rnd() % 14), fd = (int)(rnd() % 8), ex = (int)(rnd() % 30) - 15;
            long long mant = 0;
            double want, v;

            for (int k = 0; k < nd; k++) {
                mant = mant * 10 + (long long)(rnd() % 10);
            }
            snprintf(text, sizeof text, "%s%lld.%0*dE%d", rnd() & 1 ? "-" : "", mant, 1, fd, ex);
            want = strtod(text, NULL);
            PARSE(text, 1);
            v = bitsd(read_var(&im[0], "val"));
            check(dbits(v) == dbits(want), "Parse('%s') = %.17g, want %.17g", text, v, want);
        }
    }
#undef PARSE

#define MATH1(name, cfun, lo, hi, tol)                                                                \
    for (int t_ = 0; t_ < 300; t_++) {                                                                \
        double x_ = (lo) + ((double)(rnd() % 1000001) / 1000000.0) * ((hi) - (lo)), want_, got_;     \
        args[0] = dbits(x_);                                                                          \
        check(call_export(&im[0], name, 1, args, &r) == 0, name " did not return");                   \
        got_ = bitsd(r);                                                                              \
        want_ = cfun(x_);                                                                             \
        check(ulps(got_, want_) <= (tol), name "(%.17g) = %.17g, want %.17g (%.1f ulp)", x_, got_,    \
              want_, ulps(got_, want_));                                                              \
    }
    MATH1("Sqrt", sqrt, 0.0, 100.0, 1.0)
    MATH1("Sqrt", sqrt, 0.0, 1e-300, 1.0)
    MATH1("Sqrt", sqrt, 0.0, 1e300, 1.0)
    MATH1("Exp", exp, -20.0, 20.0, 2.0)
    MATH1("Exp", exp, -700.0, 700.0, 3.0)
    MATH1("Ln", log, 0.0, 10.0, 3.0)
    MATH1("Ln", log, 0.0, 1e300, 3.0)
    MATH1("Ln", log, 0.9, 1.1, 3.0)
    MATH1("Sin", sin, -10.0, 10.0, 4.0)
    MATH1("Sin", sin, -100000.0, 100000.0, 8.0)
    MATH1("Cos", cos, -10.0, 10.0, 4.0)
    MATH1("Cos", cos, -100000.0, 100000.0, 8.0)
    MATH1("Atan", atan, -5.0, 5.0, 3.0)
    MATH1("Atan", atan, -1e6, 1e6, 3.0)
#undef MATH1
    for (int t = 0; t < 300; t++) {
        double y = ((double)(rnd() % 2000001) - 1000000.0) / 1000.0, x = ((double)(rnd() % 2000001) - 1000000.0) / 1000.0;

        args[0] = dbits(y);
        args[1] = dbits(x);
        check(call_export(&im[0], "Atan2", 2, args, &r) == 0, "Atan2 did not return");
        check(ulps(bitsd(r), atan2(y, x)) <= 4.0, "arctan2(%g, %g) = %.17g, want %.17g", y, x, bitsd(r), atan2(y, x));
    }
    {
        /* special values and exact points */
        static const struct { const char *name; double in, out; } sp[] = {
            {"Sqrt", 0.0, 0.0}, {"Sqrt", 4.0, 2.0}, {"Sqrt", 1.0, 1.0}, {"Sqrt", 2.25, 1.5}, {"Sqrt", 1e-320, 0},
            {"Sqrt", -1.0, NAN}, {"Sqrt", NAN, NAN}, {"Sqrt", INFINITY, INFINITY},
            {"Exp", 0.0, 1.0}, {"Exp", 1.0, 2.718281828459045}, {"Exp", 1000.0, INFINITY}, {"Exp", -1000.0, 0.0},
            {"Exp", -INFINITY, 0.0}, {"Exp", INFINITY, INFINITY}, {"Exp", NAN, NAN},
            {"Ln", 1.0, 0.0}, {"Ln", 0.0, -INFINITY}, {"Ln", -1.0, NAN}, {"Ln", INFINITY, INFINITY},
            {"Ln", 2.718281828459045, 1.0}, {"Ln", 5e-324, -744.4400719213812}, {"Ln", 1.7976931348623157e308, 709.782712893384},
            {"Sin", 0.0, 0.0}, {"Sin", 1e7, NAN}, {"Sin", INFINITY, NAN}, {"Sin", NAN, NAN}, {"Cos", 0.0, 1.0},
            {"Atan", 0.0, 0.0}, {"Atan", INFINITY, 1.5707963267948966}, {"Atan", -INFINITY, -1.5707963267948966},
            {"Atan", 1.0, 0.7853981633974483}, {"Atan", -1.0, -0.7853981633974483},
        };

        for (size_t i = 0; i < sizeof sp / sizeof sp[0]; i++) {
            double want = strcmp(sp[i].name, "Sqrt") == 0 && sp[i].in == 1e-320 ? sqrt(1e-320) : sp[i].out, got;

            args[0] = dbits(sp[i].in);
            check(call_export(&im[0], sp[i].name, 1, args, &r) == 0, "%s did not return", sp[i].name);
            got = bitsd(r);
            check((want != want && got != got) || ulps(got, want) <= 1.0, "%s(%g) = %.17g, want %.17g", sp[i].name,
                  sp[i].in, got, want);
        }
        check(call_export(&im[0], "Inf", 0, args, &r) == 0 && bitsd(r) == INFINITY, "Math.inf");
        check(call_export(&im[0], "Nan", 0, args, &r) == 0 && bitsd(r) != bitsd(r), "Math.nan");
    }
    free_world(&w);
}

/* The demonstration programs that have known output. */
static void test_real_demos(void)
{
    static const char *const libs[] = {"Strings", "Reals", "Math", "Out", NULL};
    struct world w = {0};
    struct image im[8];
    char *src = slurp("oberon/examples/Numeric.mod");

    check(src != NULL, "cannot read oberon/examples/Numeric.mod");
    if (src != NULL) {
        if (run_with(&w, libs, src, im, "Numeric", "") == 0) {
            check(nwrote > 11 && memcmp(wrote, "NUMERIC OK ", 11) == 0, "Numeric wrote '%.*s'", (int)nwrote, wrote);
        }
        free_world(&w);
        free(src);
    }
    src = slurp("oberon/examples/Mandel.mod");
    check(src != NULL, "cannot read oberon/examples/Mandel.mod");
    if (src != NULL) {
        static const char shade[] = " .,:;ox%#@";
        char want[4096];
        size_t n = 0;
        long total = 0;

        for (int py = 0; py < 24; py++) {
            for (int px = 0; px < 64; px++) {
                volatile double cr = -2.2 + 3.2 * (double)px / 64.0, ci = -1.2 + 2.4 * (double)py / 23.0;
                volatile double zr = 0.0, zi = 0.0, t;
                int it = 0;

                while (it < 200 && zr * zr + zi * zi <= 4.0) {
                    t = zr * zr - zi * zi + cr;
                    zi = 2.0 * zr * zi + ci;
                    zr = t;
                    it++;
                }
                total += it;
                want[n++] = shade[it >= 200 ? 9 : it / 3 % 9];
            }
            want[n++] = '\n';
        }
        n += (size_t)snprintf(want + n, sizeof want - n, "checksum %ld\n", total);
        if (run_with(&w, libs, src, im, "Mandel", "") == 0) {
            check(nwrote == n && memcmp(wrote, want, n) == 0, "Mandel output differs (%zu bytes, want %zu)", nwrote, n);
        }
        free_world(&w);
        free(src);
    }
}

int main(void)
{
    setup();
    test_basic();
    test_chain();
    test_kernel();
    test_kernel_events();
    test_strings_lib();
    test_out_lib();
    test_in_lib();
    test_files_lib();
    test_hello();
    test_real_modules();
    test_reals_lib();
    test_real_demos();
    test_rebuilt("same text", "K* = 7", "K* = 7", NULL);
    test_rebuilt("private change", "counter := 100;", "counter := 5; inits := 0;", NULL);
    test_rebuilt("procedure signature", "Add*(a, b: INTEGER)", "Add*(a, b, c: INTEGER)", "signature mismatch");
    test_rebuilt("result type", "Make*(side: INTEGER): Ptr", "Make*(side: INTEGER): SqPtr", "signature mismatch");
    test_rebuilt("exported record", "id*: INTEGER END;", "id*, extra*: INTEGER END;", "signature mismatch");
    test_rebuilt("exported constant", "K* = 7", "K* = 8", "signature mismatch");
    free(memory);
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
