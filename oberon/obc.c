#define _POSIX_C_SOURCE 200809L
/* The Oberon-07 compiler driver. So far it parses, checks, generates code and runs
 * it in the host's RV64 simulator:
 *
 *   obc --parse FILE.mod    print the syntax tree, or the first error
 *   obc --check FILE.mod    check the module; imported modules are read from
 *                           Name.mod files in the same directory
 *   obc --compile [--lib] FILE.mod [-o OUT.rvcf]
 *                           compile to an RVCF code file (a program, or with --lib a
 *                           library) and write the module's symbol file Name.sym next
 *                           to it. Imports are read from Name.sym if there is one in the
 *                           source directory, else from Name.mod.
 *   obc --kernel [DIR]      write Kernel.rvcf and Kernel.sym (the system calls as a library;
 *                           see obkernel.c) into DIR, default the current directory
 *   obc --run FILE.mod [PROC [ARG...]]
 *                           compile the module, run its body, then call the
 *                           procedure PROC with integer arguments and print its
 *                           result. PUTCHAR output goes to the terminal.
 *
 * Exit status: 0 if the module is good, 1 if it is not, 2 for a usage or file error. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ob.h"
#include "rvsim.h"

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *buf;

    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    buf = malloc((size_t)n + 1);
    if (buf == NULL || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[n] = '\0';
    fclose(f);
    return buf;
}

/* Reading a file as source text: it must not contain a NUL byte. */
static char *read_source(const char *path)
{
    char *src = read_file(path);

    if (src == NULL) {
        fprintf(stderr, "obc: cannot read %s\n", path);
        return NULL;
    }
    if (memchr(src, '\0', strlen(src) + 1) != src + strlen(src)) {
        fprintf(stderr, "obc: %s contains a NUL byte\n", path);
        free(src);
        return NULL;
    }
    return src;
}

/* ---- loading imported modules ---- */

struct loaded {
    char *name;
    char *source;
    struct ob_unit unit;
    struct ob_obj *obj;
    int busy;     /* being checked: an import cycle if we meet it again */
    struct loaded *next;
};

struct loader {
    const char *dir;
    int use_sym; /* prefer Name.sym to Name.mod */
    struct loaded *list;
    char failed[1200]; /* the first error found inside an imported module */
};

static struct ob_obj *load_module(void *ctx, const char *name)
{
    struct loader *ld = ctx;
    struct loaded *m;
    char path[1024];
    struct ob_error err;
    int symbols;

    for (m = ld->list; m != NULL; m = m->next) {
        if (strcmp(m->name, name) == 0) {
            if (m->busy) {
                snprintf(ld->failed, sizeof ld->failed, "%s: modules import each other in a cycle", name);
                return NULL;
            }
            return m->obj;
        }
    }
    snprintf(path, sizeof path, "%s/%s.sym", ld->dir, name);
    symbols = ld->use_sym && (m = (struct loaded *)read_file(path)) != NULL;
    if (symbols) {
        free(m);
    } else {
        snprintf(path, sizeof path, "%s/%s.mod", ld->dir, name);
    }
    m = calloc(1, sizeof *m);
    if (m == NULL) {
        return NULL;
    }
    m->name = strdup(name);
    m->next = ld->list;
    ld->list = m;
    m->source = read_source(path);
    if (m->source == NULL) {
        return NULL;
    }
    if ((symbols ? ob_parse_symbols(m->source, &m->unit, &err) : ob_parse(m->source, &m->unit, &err)) != 0) {
        snprintf(ld->failed, sizeof ld->failed, "%s:%d:%d: %s", path, err.line, err.col, err.msg);
        return NULL;
    }
    m->busy = 1;
    if (ob_check(&m->unit, load_module, ld, &err) != 0) {
        if (ld->failed[0] == '\0') {
            snprintf(ld->failed, sizeof ld->failed, "%s:%d:%d: %s", path, err.line, err.col, err.msg);
        }
        m->busy = 0;
        return NULL;
    }
    m->busy = 0;
    m->obj = m->unit.module->obj;
    return m->obj;
}

static void free_loader(struct loader *ld)
{
    while (ld->list != NULL) {
        struct loaded *m = ld->list;

        ld->list = m->next;
        if (m->obj != NULL) {
            ob_unit_free(&m->unit);
        }
        free(m->name);
        free(m->source);
        free(m);
    }
}

/* ---- --run ---- */

#define RUN_BASE  ((uint64_t)0x100000000ull)
#define RUN_STOP  ((uint64_t)0xdead0000ull)
#define RUN_STACK ((uint64_t)0x100000)

#define RUN_HEAP ((uint64_t)16 << 20) /* room for NEW */

static int64_t run_exit_code;
static uint64_t run_heap_next, run_heap_end; /* a bump allocator like the kernel's SYS_NEW */

static int run_ecall(struct rvsim *s, void *user)
{
    (void)user;
    switch (s->x[17]) {
    case 1: /* PUTCHAR */
        putchar((int)(s->x[10] & 0xff));
        return 0;
    case 2: /* EXIT */
        run_exit_code = (int64_t)s->x[10];
        return 1;
    case 17: { /* NEW: zeroed memory, 16-byte aligned, or 0 */
        uint64_t size = (s->x[10] + 15) & ~(uint64_t)15;

        if (s->x[10] == 0 || size > run_heap_end - run_heap_next) {
            s->x[10] = 0;
        } else {
            s->x[10] = run_heap_next;
            run_heap_next += size;
        }
        return 0;
    }
    default:
        fprintf(stderr, "obc: unsupported system call %llu\n", (unsigned long long)s->x[17]);
        return 1;
    }
}

/* Run the code at `off`; returns 0 and the value of a0 if it returned, 1 if the
 * program ended with a trap or exit, 2 if the simulator stopped it. */
static int run_at(struct rvsim *s, uint64_t off, const int64_t *args, int nargs, int64_t *result)
{
    enum rv_stop st;

    memset(s->x, 0, sizeof s->x);
    s->pc = RUN_BASE + off;
    s->x[1] = RUN_STOP;
    s->x[2] = s->base + s->size - 64;
    for (int i = 0; i < nargs; i++) {
        s->x[10 + i] = (uint64_t)args[i];
    }
    st = rv_run(s);
    if (st == RV_RETURNED) {
        *result = (int64_t)s->x[10];
        return 0;
    }
    if (st == RV_EXITED) {
        *result = run_exit_code;
        return 1;
    }
    fprintf(stderr, "obc: the program stopped: %s\n",
            st == RV_LIMIT ? "too many steps" : rv_fault_name(s->fault));
    return 2;
}

static int run_module(struct ob_unit *u, const char *proc, const int64_t *args, int nargs)
{
    struct ob_code code;
    struct ob_error err;
    struct rvsim sim;
    uint8_t *mem;
    uint64_t data_off, memsz;
    int64_t result = 0;
    int rc;

    if (ob_gen(u, &code, &err) != 0) {
        fprintf(stderr, "%d:%d: %s\n", err.line, err.col, err.msg);
        return 1;
    }
    data_off = (code.size + 4095) & ~(uint64_t)4095;
    memsz = data_off + ((code.data_size + 4095) & ~(uint64_t)4095) + RUN_HEAP + RUN_STACK;
    mem = calloc(1, (size_t)memsz);
    if (mem == NULL || ob_code_link(&code, data_off) != 0) {
        fprintf(stderr, "obc: out of memory or program too large\n");
        free(mem);
        ob_code_free(&code);
        return 2;
    }
    memcpy(mem, code.code, code.size);
    rv_init(&sim, mem, RUN_BASE, memsz);
    run_heap_next = RUN_BASE + data_off + ((code.data_size + 4095) & ~(uint64_t)4095);
    run_heap_end = run_heap_next + RUN_HEAP;
    sim.stop_pc = RUN_STOP;
    sim.max_steps = 2000000000ull;
    sim.ecall = run_ecall;
    rc = run_at(&sim, code.init_off, NULL, 0, &result);
    if (rc == 0 && proc != NULL) {
        const struct ob_sym *found = NULL;

        for (int i = 0; i < code.nsyms; i++) {
            if (code.syms[i].is_proc && strcmp(code.syms[i].name, proc) == 0) {
                found = &code.syms[i];
            }
        }
        if (found == NULL) {
            fprintf(stderr, "obc: no procedure %s\n", proc);
            rc = 2;
        } else {
            rc = run_at(&sim, found->off, args, nargs, &result);
            if (rc == 0) {
                printf("%lld\n", (long long)result);
            }
        }
    }
    if (rc == 1) {
        fprintf(stderr, "obc: the program ended with exit code %lld%s\n", (long long)result,
                result <= -101 && result >= -108 ? " (a trap)" : "");
    }
    free(mem);
    ob_code_free(&code);
    return rc == 0 ? 0 : rc == 1 ? 1 : 2;
}

/* ---- --compile ---- */

static int write_file(const char *path, const void *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    int ok;

    if (f == NULL) {
        return -1;
    }
    ok = fwrite(data, 1, n, f) == n;
    return fclose(f) == 0 && ok ? 0 : -1;
}

static int compile_module(struct ob_unit *u, int program, const char *out, const char *dir)
{
    struct ob_code code;
    struct ob_error err;
    uint8_t *file;
    size_t size;
    char why[200], path[1100];
    char *sym;

    if (ob_gen(u, &code, &err) != 0) {
        fprintf(stderr, "%s:%d:%d: %s\n", u->module->name, err.line, err.col, err.msg);
        return 1;
    }
    if (ob_rvcf(&code, program, &file, &size, why, sizeof why) != 0) {
        fprintf(stderr, "obc: %s\n", why);
        ob_code_free(&code);
        return 1;
    }
    ob_code_free(&code);
    sym = ob_symbol_text(u);
    snprintf(path, sizeof path, "%s/%s.sym", dir, u->module->name);
    if (sym == NULL || write_file(out, file, size) != 0 || write_file(path, sym, strlen(sym)) != 0) {
        fprintf(stderr, "obc: cannot write %s or %s\n", out, path);
        free(sym);
        free(file);
        return 2;
    }
    printf("%s: %zu bytes, symbols in %s\n", out, size, path);
    free(sym);
    free(file);
    return 0;
}

static int make_kernel(const char *dir)
{
    struct ob_code code;
    uint8_t *file;
    size_t size;
    char why[200], path[1100], *sym;
    int rc = 2;

    if (ob_kernel(&code, &sym, why, sizeof why) != 0 || ob_rvcf(&code, 0, &file, &size, why, sizeof why) != 0) {
        fprintf(stderr, "obc: %s\n", why);
        return 1;
    }
    ob_code_free(&code);
    snprintf(path, sizeof path, "%s/Kernel.rvcf", dir);
    if (write_file(path, file, size) == 0) {
        printf("%s: %zu bytes\n", path, size);
        snprintf(path, sizeof path, "%s/Kernel.sym", dir);
        if (write_file(path, sym, strlen(sym)) == 0) {
            printf("%s\n", path);
            rc = 0;
        }
    }
    if (rc != 0) {
        fprintf(stderr, "obc: cannot write into %s\n", dir);
    }
    free(file);
    free(sym);
    return rc;
}

int main(int argc, char **argv)
{
    struct ob_unit u;
    struct ob_error err;
    char *src;
    int check, run, compile = 0, lib = 0, file_arg = 2;
    const char *outname = NULL;

    if ((argc == 2 || argc == 3) && strcmp(argv[1], "--kernel") == 0) {
        return make_kernel(argc == 3 ? argv[2] : ".");
    }
    if (argc >= 3 && strcmp(argv[1], "--compile") == 0) {
        compile = 1;
        if (strcmp(argv[2], "--lib") == 0) {
            lib = 1;
            file_arg = 3;
        }
        if (argc == file_arg + 3 && strcmp(argv[file_arg + 1], "-o") == 0) {
            outname = argv[file_arg + 2];
        } else if (argc != file_arg + 1) {
            argc = 0;
        }
        if (argc != 0) {
            argc = 3;
            argv[2] = argv[file_arg];
            argv[1] = (char *)"--check";
        }
    }
    run = argc >= 3 && strcmp(argv[1], "--run") == 0;
    if (!run && (argc != 3 || (strcmp(argv[1], "--parse") != 0 && strcmp(argv[1], "--check") != 0))) {
        fprintf(stderr, "usage: obc --parse FILE.mod\n       obc --check FILE.mod\n"
                        "       obc --compile [--lib] FILE.mod [-o OUT.rvcf]\n"
                        "       obc --kernel [DIR]\n"
                        "       obc --run FILE.mod [PROC [ARG...]]\n");
        return 2;
    }
    check = strcmp(argv[1], "--parse") != 0;
    src = read_source(argv[2]);
    if (src == NULL) {
        return 2;
    }
    if (ob_parse(src, &u, &err) != 0) {
        fprintf(stderr, "%s:%d:%d: %s\n", argv[2], err.line, err.col, err.msg);
        free(src);
        return 1;
    }
    if (check) {
        struct loader ld;
        char *dir = strdup(argv[2]);
        char *slash = strrchr(dir, '/');
        int rc = 0;

        memset(&ld, 0, sizeof ld);
        ld.use_sym = compile;
        if (slash != NULL) {
            *slash = '\0';
            ld.dir = dir;
        } else {
            ld.dir = ".";
        }
        if (ob_check(&u, load_module, &ld, &err) != 0) {
            if (ld.failed[0] != '\0') {
                fprintf(stderr, "%s\n", ld.failed);
            } else {
                fprintf(stderr, "%s:%d:%d: %s\n", argv[2], err.line, err.col, err.msg);
            }
            rc = 1;
        } else if (compile) {
            char def[1100];

            if (outname == NULL) {
                snprintf(def, sizeof def, "%s/%s.rvcf", ld.dir, u.module->name);
                outname = def;
            }
            rc = compile_module(&u, !lib, outname, ld.dir);
        } else if (run) {
            int64_t args[8];
            int nargs = 0;

            for (int i = 4; i < argc && nargs < 8; i++) {
                args[nargs++] = (int64_t)strtoll(argv[i], NULL, 0);
            }
            rc = run_module(&u, argc >= 4 ? argv[3] : NULL, args, nargs);
        } else {
            printf("%s: ok\n", u.module->name);
        }
        free_loader(&ld);
        free(dir);
        ob_unit_free(&u);
        free(src);
        return rc;
    }
    ob_dump(stdout, u.module);
    ob_unit_free(&u);
    free(src);
    return 0;
}
