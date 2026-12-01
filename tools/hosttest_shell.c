/* Host-side test of the shell (user/sh.c) and its helpers (user/shline.c).
 *
 * The shell is compiled for the host with -DHOST_TEST, which swaps the ecall
 * for host_syscall below: a pretend kernel with in-memory files, a scripted
 * console and a fixed list of programs. */

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shline.h"
#include "ulib.h"

int sh_main(long arg);

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define EQ(a, b) do { long long x_ = (long long)(a), y_ = (long long)(b); \
    if (x_ != y_) { printf("FAIL line %d: %s is %lld, wanted %lld\n", __LINE__, #a, x_, y_); failures++; } } while (0)
#define HAS(s) do { if (strstr(out, (s)) == NULL) { printf("FAIL line %d: output lacks \"%s\"\n", __LINE__, (s)); failures++; } } while (0)
#define LACKS(s) do { if (strstr(out, (s)) != NULL) { printf("FAIL line %d: output has \"%s\"\n", __LINE__, (s)); failures++; } } while (0)

/* ---- the pretend kernel ---- */

struct ffile {
    int used;
    char name[48];
    uint32_t kind, flags, rec;
    uint8_t data[8192];
    size_t size;
};
static struct ffile files[16];

struct hnd { int used; int file; size_t pos; int rights; };
static struct hnd hnds[SYS_MAX_HANDLES];

static char out[16384];
static size_t out_len;

static const char *input[64];
static int input_pos;

static char spawned[32][64];
static long spawned_arg[32];
static int spawn_count;

static struct ffile *find(const char *name, size_t len)
{
    for (int i = 0; i < 16; i++) {
        if (files[i].used && strlen(files[i].name) == len && memcmp(files[i].name, name, len) == 0) {
            return &files[i];
        }
    }
    return NULL;
}

static struct ffile *add_file(const char *name, uint32_t kind, const void *data, size_t n)
{
    for (int i = 0; i < 16; i++) {
        if (!files[i].used) {
            memset(&files[i], 0, sizeof files[i]);
            files[i].used = 1;
            strcpy(files[i].name, name);
            files[i].kind = kind;
            if (n != 0) {
                memcpy(files[i].data, data, n);
            }
            files[i].size = n;
            return &files[i];
        }
    }
    abort();
}

static void reset(void)
{
    memset(files, 0, sizeof files);
    memset(hnds, 0, sizeof hnds);
    out_len = 0;
    out[0] = '\0';
    input_pos = 0;
    spawn_count = 0;
}

static void fill_stat(struct user_stat *st, const struct ffile *f)
{
    memset(st, 0, sizeof *st);
    st->size = f->size;
    st->kind = f->kind;
    st->flags = f->flags;
    st->record_size = f->rec;
    st->blocks = (uint32_t)((f->size + 4095) / 4096);
    strcpy(st->name, f->name);
}

long host_syscall(long n, long a0, long a1, long a2, long a3, long a4)
{
    switch (n) {
    case SYS_WRITE:
        if (a0 == 0) {
            memcpy(out + out_len, (const void *)a1, (size_t)a2);
            out_len += (size_t)a2;
            out[out_len] = '\0';
            return a2;
        }
        if (a0 < 1 || a0 >= SYS_MAX_HANDLES || !hnds[a0].used) {
            return E_BADH;
        }
        {
            struct hnd *h = &hnds[a0];
            struct ffile *f = &files[h->file];

            if (!(h->rights & OPEN_WRITE)) {
                return E_PERM;
            }
            if (a2 > 100) {
                a2 = 100; /* make the shell cope with short writes */
            }
            if (h->pos + (size_t)a2 > sizeof f->data) {
                return E_NOSPC;
            }
            memcpy(f->data + h->pos, (const void *)a1, (size_t)a2);
            h->pos += (size_t)a2;
            if (h->pos > f->size) {
                f->size = h->pos;
            }
            return a2;
        }
    case SYS_READ:
        if (a0 == 0) {
            if (input[input_pos] == NULL) {
                return 0;
            }
            size_t len = strlen(input[input_pos]);

            if ((size_t)a2 < len + 1) {
                abort();
            }
            memcpy((void *)a1, input[input_pos], len);
            ((char *)a1)[len] = '\n';
            input_pos++;
            return (long)len + 1;
        }
        if (a0 < 1 || a0 >= SYS_MAX_HANDLES || !hnds[a0].used) {
            return E_BADH;
        }
        {
            struct hnd *h = &hnds[a0];
            struct ffile *f = &files[h->file];
            size_t left = h->pos < f->size ? f->size - h->pos : 0;
            size_t take = left < (size_t)a2 ? left : (size_t)a2;

            if (take > 250) {
                take = 250; /* short reads too */
            }
            memcpy((void *)a1, f->data + h->pos, take);
            h->pos += take;
            return (long)take;
        }
    case SYS_OPEN: {
        struct ffile *f = find((const char *)a0, (size_t)a1);

        if (f == NULL) {
            return E_NOENT;
        }
        for (int i = 1; i < SYS_MAX_HANDLES; i++) {
            if (!hnds[i].used) {
                hnds[i].used = 1;
                hnds[i].file = (int)(f - files);
                hnds[i].pos = 0;
                hnds[i].rights = (int)a2;
                return i;
            }
        }
        return E_NOHANDLE;
    }
    case SYS_CLOSE:
        if (a0 < 1 || a0 >= SYS_MAX_HANDLES || !hnds[a0].used) {
            return E_BADH;
        }
        hnds[a0].used = 0;
        return 0;
    case SYS_STAT: {
        struct ffile *f = find((const char *)a0, (size_t)a1);

        if (f == NULL) {
            return E_NOENT;
        }
        fill_stat((struct user_stat *)a2, f);
        return 0;
    }
    case SYS_LIST: {
        long seen = 0;

        for (int i = 0; i < 16; i++) {
            if (files[i].used && seen++ == a0) {
                fill_stat((struct user_stat *)a1, &files[i]);
                return 0;
            }
        }
        return E_NOENT;
    }
    case SYS_CREATE:
        if (find((const char *)a0, (size_t)a1) != NULL) {
            return E_EXIST;
        }
        {
            char name[48];
            struct ffile *f;

            memcpy(name, (const void *)a0, (size_t)a1);
            name[a1] = '\0';
            f = add_file(name, (uint32_t)a2, NULL, 0);
            f->rec = (uint32_t)a3;
        }
        return 0;
    case SYS_REMOVE: {
        struct ffile *f = find((const char *)a0, (size_t)a1);

        if (f == NULL) {
            return E_NOENT;
        }
        f->used = 0;
        return 0;
    }
    case SYS_GETID:
        return 3;
    case SYS_SPAWN: {
        char name[64];
        char *msg = (char *)a3;

        memcpy(name, (const void *)a0, (size_t)a1);
        name[a1] = '\0';
        strcpy(spawned[spawn_count], name);
        spawned_arg[spawn_count++] = a2;
        if (strcmp(name, "BIN/HELLO") == 0) {
            return 5;
        }
        if (strcmp(name, "DEMO/USE") == 0) {
            return 6;
        }
        if (strcmp(name, "BIN/NOSTAMP") == 0) {
            if (msg != NULL) {
                strncpy(msg, "no compiler stamp; refusing to run it", (size_t)a4);
            }
            return E_NOEXEC;
        }
        if (strcmp(name, "BIN/BARE") == 0) {
            return E_NOMEM; /* no message written */
        }
        return E_NOENT;
    }
    default:
        printf("FAIL: unexpected system call %ld\n", n);
        failures++;
        return E_NOSYS;
    }
}

long host_wait(long id, long *code)
{
    if (id == 5) {
        *code = 0;
        return 0;
    }
    if (id == 6) {
        *code = 7;
        return 0;
    }
    return E_CHILD;
}

/* ---- helpers tests ---- */

static void test_split(void)
{
    char a[] = "  ls   -l\tfoo\r\n";
    char *w[4];

    EQ(sh_split(a, w, 4), 3);
    CHECK(strcmp(w[0], "ls") == 0 && strcmp(w[1], "-l") == 0 && strcmp(w[2], "foo") == 0);
    char b[] = "";
    EQ(sh_split(b, w, 4), 0);
    char c[] = " \n";
    EQ(sh_split(c, w, 4), 0);
    char d[] = "a b c d e";
    EQ(sh_split(d, w, 4), -1);
    char e[] = "a b c d";
    EQ(sh_split(e, w, 4), 4);
}

static void test_number(void)
{
    unsigned long v;

    CHECK(sh_number("0", &v) && v == 0);
    CHECK(sh_number("42", &v) && v == 42);
    CHECK(sh_number("0x1F", &v) && v == 31);
    CHECK(sh_number("0xffffffffffffffff", &v) && v == ~0UL);
    CHECK(sh_number("18446744073709551615", &v) && v == ~0UL);
    CHECK(!sh_number("18446744073709551616", &v));
    CHECK(!sh_number("0x10000000000000000", &v));
    CHECK(!sh_number("", &v));
    CHECK(!sh_number("0x", &v));
    CHECK(!sh_number("12a", &v));
    CHECK(!sh_number("-1", &v));
    CHECK(!sh_number("0xg", &v));
    CHECK(!sh_number("1 2", &v));
}

static void test_candidates(void)
{
    char c[4][SH_NAME_MAX + 1];
    char longname[80];

    EQ(sh_candidates("hello", c, 4), 4);
    CHECK(strcmp(c[0], "BIN/hello") == 0 && strcmp(c[1], "BIN/HELLO") == 0 &&
          strcmp(c[2], "DEMO/hello") == 0 && strcmp(c[3], "DEMO/HELLO") == 0);
    EQ(sh_candidates("HELLO", c, 4), 2);                       /* already in capitals */
    CHECK(strcmp(c[0], "BIN/HELLO") == 0 && strcmp(c[1], "DEMO/HELLO") == 0);
    EQ(sh_candidates("Mixed1", c, 4), 4);
    CHECK(strcmp(c[1], "BIN/MIXED1") == 0);
    EQ(sh_candidates("DEMO/hello", c, 4), 1);                  /* a slash: as typed */
    CHECK(strcmp(c[0], "DEMO/hello") == 0);
    EQ(sh_candidates("", c, 4), 0);
    memset(longname, 'a', 47);
    longname[47] = '\0';
    EQ(sh_candidates(longname, c, 4), 0);                      /* too long with BIN/ in front */
    memset(longname, 'a', 48);
    longname[48] = '\0';
    EQ(sh_candidates(longname, c, 4), 0);
    memset(longname, 'a', 43);                                  /* fits BIN/, not DEMO/ */
    longname[43] = '\0';
    EQ(sh_candidates(longname, c, 4), 2);
    EQ(sh_candidates("hello", c, 2), 2);                        /* room limit */
    EQ(sh_candidates("hello", c, 0), 0);
}

/* ---- the shell ---- */

static void test_session(void)
{
    static const char *script[] = {
        "help", "# a comment", "", "   ", "echo hi   there", "mk A", "mk B text", "mk A", "mk C bogus",
        "ls", "edit NOTE", "first line", "second line", ".", "cat NOTE", "cp NOTE COPY", "cat COPY",
        "stat COPY", "rm A", "rm A", "cat NOPE", "cat", "cat a b",
        "hello", "hello 42", "hello 0x10", "hello abc", "NOSTAMP", "nosuch", "DEMO/USE 7", "use",
        "bare", "id", "a b c d e f g h i j k l m n o p q", "exit abc", "exit 3", "never reached", NULL
    };
    int rc;

    reset();
    memcpy(input, script, sizeof script);
    add_file("BIN/CODE", 2, "xx", 2)->flags = SYS_FLAG_STAMPED | SYS_FLAG_COMPILER;
    rc = sh_main(0);
    EQ(rc, 3);
    HAS("shell: type help for the commands");
    HAS("sh> ");
    HAS("  ls                   list the files");
    HAS("hi there\n");
    HAS("A: file already exists");
    HAS("mk: the kind is data or text");
    HAS("BIN/CODE");
    HAS("stamped, compiler");
    HAS("3 files");                                          /* A, B and BIN/CODE */
    HAS("first line\nsecond line\n");
    HAS("COPY: text, 23 bytes, 1 blocks");
    HAS("A: no such file");
    HAS("NOPE: no such file");
    HAS("cat: needs one file name");
    LACKS("never reached");
    HAS("the argument must be a number");
    HAS("BIN/NOSTAMP: no compiler stamp; refusing to run it");
    HAS("nosuch: not found");
    HAS("BIN/BARE: out of memory or job slots");             /* no message: the code's text */
    LACKS("bare: not found");                                /* a refusal stops the search */
    HAS("sh> 3\n");                                         /* id */
    HAS("too many words");
    HAS("exit: the code must be a number");

    /* the edit made the file with the typed text and nothing else */
    {
        struct ffile *f = find("NOTE", 4);

        CHECK(f != NULL && f->kind == 1);
        CHECK(f != NULL && f->size == 23 && memcmp(f->data, "first line\nsecond line\n", 23) == 0);
        f = find("COPY", 4);
        CHECK(f != NULL && f->kind == 1 && f->size == 23);
        CHECK(find("A", 1) == NULL);
        f = find("B", 1);
        CHECK(f != NULL && f->kind == 1);
    }
    /* every handle was closed again */
    for (int i = 1; i < SYS_MAX_HANDLES; i++) {
        CHECK(!hnds[i].used);
    }

    /* the programs tried, in order, with their arguments */
    int k = 0;

    EQ(strcmp(spawned[k], "BIN/hello"), 0);   EQ(spawned_arg[k++], 0);
    EQ(strcmp(spawned[k], "BIN/HELLO"), 0);   EQ(spawned_arg[k++], 0);     /* hello */
    EQ(strcmp(spawned[k], "BIN/hello"), 0);   EQ(spawned_arg[k++], 42);
    EQ(strcmp(spawned[k], "BIN/HELLO"), 0);   EQ(spawned_arg[k++], 42);    /* hello 42 */
    EQ(strcmp(spawned[k], "BIN/hello"), 0);   EQ(spawned_arg[k++], 16);
    EQ(strcmp(spawned[k], "BIN/HELLO"), 0);   EQ(spawned_arg[k++], 16);    /* hello 0x10 */
    /* "hello abc" starts nothing */
    EQ(strcmp(spawned[k], "BIN/NOSTAMP"), 0); k++;                         /* stops at the refusal */
    EQ(strcmp(spawned[k], "BIN/nosuch"), 0);  k++;
    EQ(strcmp(spawned[k], "BIN/NOSUCH"), 0);  k++;
    EQ(strcmp(spawned[k], "DEMO/nosuch"), 0); k++;
    EQ(strcmp(spawned[k], "DEMO/NOSUCH"), 0); k++;
    EQ(strcmp(spawned[k], "DEMO/USE"), 0);    EQ(spawned_arg[k++], 7);     /* as typed */
    EQ(strcmp(spawned[k], "BIN/use"), 0);     k++;
    EQ(strcmp(spawned[k], "BIN/USE"), 0);     k++;
    EQ(strcmp(spawned[k], "DEMO/use"), 0);    k++;
    EQ(strcmp(spawned[k], "DEMO/USE"), 0);    k++;                         /* found on the fourth try */
    EQ(strcmp(spawned[k], "BIN/bare"), 0);    k++;
    EQ(strcmp(spawned[k], "BIN/BARE"), 0);    k++;                         /* refused: stops */
    EQ(spawn_count, k);
}

static void test_other_sessions(void)
{
    static const char *eof_script[] = { "echo once", NULL };
    static const char *errs[] = {
        "edit A", "cp NOPE X", "cp A B", "cp A", "cat BIN", "cat BIN/CODE", "cp BIN/CODE CODE2",
        "stat BIN/CODE", "stat A", "mk", "mk a b c", "rm", "cp BIN/CODE BIN/CODE",
        "nameaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "cp BIG BIG2", "exit", NULL
    };
    int rc;

    reset();
    memcpy(input, eof_script, sizeof eof_script);
    rc = sh_main(0);
    EQ(rc, 0);
    HAS("once\n");
    HAS("end of input");

    reset();
    memcpy(input, errs, sizeof errs);
    add_file("A", 0, "data", 4);
    add_file("B", 0, "", 0);
    add_file("BIN", 0, "a\x01" "b\xff" "c", 5);              /* not text, no newline at the end */
    add_file("BIN/CODE", 2, "xx", 2)->flags = SYS_FLAG_STAMPED;
    {
        static uint8_t big[1500];

        for (size_t i = 0; i < sizeof big; i++) {
            big[i] = (uint8_t)(i * 31 + 7);
        }
        add_file("BIG", 0, big, sizeof big);
    }
    rc = sh_main(0);
    EQ(rc, 0);
    {
        struct ffile *a = find("BIG", 3), *b = find("BIG2", 4);

        CHECK(a != NULL && b != NULL && b->size == 1500 && memcmp(a->data, b->data, 1500) == 0);
    }
    HAS("A: file already exists");                           /* edit A */
    HAS("NOPE: no such file");                               /* cp NOPE X */
    HAS("B: file already exists");                           /* cp A B */
    HAS("cp: needs two file names");
    HAS("a.b.c\n");                                          /* cat of a non-text file */
    HAS("xx\n");                                             /* cat of BIN/CODE */
    HAS("note: a copy of a code file has no compiler stamp");
    CHECK(find("CODE2", 5) != NULL && find("CODE2", 5)->kind == 2 && find("CODE2", 5)->flags == 0);
    HAS("BIN/CODE: code, 2 bytes, 1 blocks, stamped\n");
    HAS("A: data, 4 bytes, 1 blocks\n");
    HAS("mk: needs a file name");
    HAS("rm: needs one file name");
    HAS("that name is too long");
    for (int i = 1; i < SYS_MAX_HANDLES; i++) {
        CHECK(!hnds[i].used);
    }
}

int main(void)
{
    test_split();
    test_number();
    test_candidates();
    test_session();
    test_other_sessions();

    if (failures == 0) {
        printf("shell host test: all checks passed\n");
        return 0;
    }
    printf("shell host test: %d failure(s)\n", failures);
    return 1;
}
