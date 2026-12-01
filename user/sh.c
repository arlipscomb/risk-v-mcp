/* The command interpreter. Reads a line, runs a built-in command or starts a
 * program, repeats.
 *
 * It is a user program like any other: it uses only system calls, and is
 * stored on the disk as BIN/SH. Because there is no compiler yet it is written
 * in C and turned into a code file by tools/build_user.sh; when there is a job
 * language, this is what it replaces.
 *
 * Programs run one at a time: the shell waits for the program to finish. */

#include "shline.h"
#include "ulib.h"

#define LINE_SIZE 256 /* the console's longest line (CONIN_LINE_MAX) */
#define MAX_WORDS 16
#define COPY_SIZE 512

static char line[LINE_SIZE + 1];
static char *words[MAX_WORDS];
static struct user_stat st;
static char buf[COPY_SIZE];

static void fail(const char *what, long e)
{
    out_str(what);
    out_str(": ");
    out_str(u_errstr(e));
    out_ch('\n');
}

static const char *kind_name(uint32_t kind)
{
    return kind == 0 ? "data" : kind == 1 ? "text" : kind == 2 ? "code" : "?";
}

static void cmd_help(void)
{
    out_str("commands:\n"
            "  help                 this list\n"
            "  ls                   list the files\n"
            "  cat NAME             show a file\n"
            "  echo WORDS...        print the words\n"
            "  edit NAME            make a text file; end with a line holding only a dot\n"
            "  mk NAME [data|text]  make an empty file\n"
            "  cp FROM TO           copy a file\n"
            "  rm NAME              remove a file\n"
            "  stat NAME            details of a file\n"
            "  id                   this job's number\n"
            "  exit [CODE]          leave the shell\n"
            "anything else is a program to run: NAME [NUMBER]. The name is looked up as\n"
            "typed, then in BIN/ and DEMO/ (also in capitals). NUMBER is passed to it.\n"
            "A line starting with # is ignored. Ctrl-D ends the shell.\n");
}

static void cmd_ls(void)
{
    long count = 0;

    for (long i = 0;; i++) {
        long r = u_list(i, &st);

        if (r == E_NOENT) {
            break;
        }
        if (r < 0) {
            fail("ls", r);
            return;
        }
        out_str_pad(st.name, 24);
        out_dec_pad((long)st.size, 8);
        out_ch(' ');
        out_str(kind_name(st.kind));
        if (st.kind == 2 && (st.flags & SYS_FLAG_STAMPED) != 0) {
            out_str((st.flags & SYS_FLAG_COMPILER) != 0 ? "  stamped, compiler" : "  stamped");
        }
        out_ch('\n');
        count++;
    }
    out_dec(count);
    out_str(count == 1 ? " file\n" : " files\n");
}

static void cmd_cat(const char *name)
{
    long h = u_open(name, OPEN_READ);
    char last = '\n';

    if (h < 0) {
        fail(name, h);
        return;
    }
    for (;;) {
        long n = u_read(h, buf, sizeof buf);

        if (n < 0) {
            fail(name, n);
            break;
        }
        if (n == 0) {
            break;
        }
        for (long i = 0; i < n; i++) {
            char c = buf[i];

            if (c != '\n' && c != '\t' && (c < 0x20 || c > 0x7e)) {
                c = '.'; /* not text */
            }
            out_ch(c);
            last = c;
        }
    }
    if (last != '\n') {
        out_ch('\n');
    }
    u_close(h);
}

static void cmd_echo(int argc)
{
    for (int i = 1; i < argc; i++) {
        if (i > 1) {
            out_ch(' ');
        }
        out_str(words[i]);
    }
    out_ch('\n');
}

/* Write all n bytes, or return the error. */
static long write_all(long h, const char *p, long n)
{
    while (n > 0) {
        long r = u_write(h, p, (size_t)n);

        if (r < 0) {
            return r;
        }
        if (r == 0) {
            return E_IO;
        }
        p += r;
        n -= r;
    }
    return 0;
}

static void cmd_edit(const char *name)
{
    long r = u_create(name, 1, 0);
    long h;

    if (r < 0) {
        fail(name, r);
        return;
    }
    h = u_open(name, OPEN_WRITE);
    if (h < 0) {
        fail(name, h);
        u_remove(name);
        return;
    }
    out_str("type the text; a line holding only a dot ends it\n");
    for (;;) {
        long n;

        out_str("| ");
        out_flush();
        n = u_read(0, line, LINE_SIZE);
        if (n <= 0 || (n == 2 && line[0] == '.' && line[1] == '\n')) {
            break;
        }
        r = write_all(h, line, n);
        if (r < 0) {
            fail(name, r);
            break;
        }
    }
    u_close(h);
}

static void cmd_mk(const char *name, const char *kind)
{
    long k = 0;
    long r;

    if (kind != NULL) {
        if (u_streq(kind, "text")) {
            k = 1;
        } else if (!u_streq(kind, "data")) {
            out_str("mk: the kind is data or text\n");
            return;
        }
    }
    r = u_create(name, k, 0);
    if (r < 0) {
        fail(name, r);
    }
}

static void cmd_rm(const char *name)
{
    long r = u_remove(name);

    if (r < 0) {
        fail(name, r);
    }
}

static void cmd_cp(const char *from, const char *to)
{
    long in, out, r;
    struct user_stat src;

    r = u_stat(from, &src);
    if (r < 0) {
        fail(from, r);
        return;
    }
    r = u_create(to, (long)src.kind, (long)src.record_size);
    if (r < 0) {
        fail(to, r);
        return;
    }
    in = u_open(from, OPEN_READ);
    if (in < 0) {
        fail(from, in);
        u_remove(to);
        return;
    }
    out = u_open(to, OPEN_WRITE);
    if (out < 0) {
        fail(to, out);
        u_close(in);
        u_remove(to);
        return;
    }
    for (;;) {
        long n = u_read(in, buf, sizeof buf);

        if (n < 0) {
            fail(from, n);
            break;
        }
        if (n == 0) {
            break;
        }
        r = write_all(out, buf, n);
        if (r < 0) {
            fail(to, r);
            break;
        }
    }
    u_close(in);
    u_close(out);
    if (src.kind == 2) {
        out_str("note: a copy of a code file has no compiler stamp, so it cannot be run\n");
    }
}

static void cmd_stat(const char *name)
{
    long r = u_stat(name, &st);

    if (r < 0) {
        fail(name, r);
        return;
    }
    out_str(st.name);
    out_str(": ");
    out_str(kind_name(st.kind));
    out_str(", ");
    out_dec((long)st.size);
    out_str(" bytes, ");
    out_dec((long)st.blocks);
    out_str(" blocks");
    if (st.record_size != 0) {
        out_str(", records of ");
        out_dec((long)st.record_size);
    }
    if ((st.flags & SYS_FLAG_STAMPED) != 0) {
        out_str(", stamped");
    }
    if ((st.flags & SYS_FLAG_COMPILER) != 0) {
        out_str(", compiler");
    }
    out_ch('\n');
}

/* Start a program and wait for it. */
static void run_program(int argc)
{
    char names[4][SH_NAME_MAX + 1];
    char why[128];
    unsigned long arg = 0;
    int n;

    if (argc >= 2 && !sh_number(words[1], &arg)) {
        out_str("the argument must be a number\n");
        return;
    }
    n = sh_candidates(words[0], names, 4);
    if (n == 0) {
        out_str("that name is too long\n");
        return;
    }
    for (int i = 0; i < n; i++) {
        long id, code, r;

        why[0] = '\0';
        out_flush();
        id = u_spawn(names[i], (long)arg, why, sizeof why);
        if (id == E_NOENT) {
            continue; /* try the next place */
        }
        if (id < 0) {
            out_str(names[i]);
            out_str(": ");
            out_str(why[0] != '\0' ? why : u_errstr(id));
            out_ch('\n');
            return;
        }
        r = u_wait(id, &code);
        if (r < 0) {
            fail("wait", r);
        }
        return;
    }
    out_str(words[0]);
    out_str(": not found\n");
}

int main(long arg)
{
    (void)arg;
    out_str("shell: type help for the commands\n");

    for (;;) {
        int argc;
        long n;

        out_str("sh> ");
        out_flush();
        n = u_read(0, line, LINE_SIZE);
        if (n <= 0) {
            out_str("\nend of input\n");
            out_flush();
            return 0;
        }
        line[n] = '\0';
        argc = sh_split(line, words, MAX_WORDS);
        if (argc < 0) {
            out_str("too many words\n");
            continue;
        }
        if (argc == 0 || words[0][0] == '#') {
            continue;
        }

        if (u_streq(words[0], "help")) {
            cmd_help();
        } else if (u_streq(words[0], "ls")) {
            cmd_ls();
        } else if (u_streq(words[0], "echo")) {
            cmd_echo(argc);
        } else if (u_streq(words[0], "id")) {
            out_dec(u_getid());
            out_ch('\n');
        } else if (u_streq(words[0], "exit")) {
            unsigned long code = 0;

            if (argc >= 2 && !sh_number(words[1], &code)) {
                out_str("exit: the code must be a number\n");
                continue;
            }
            out_flush();
            return (int)code;
        } else if (u_streq(words[0], "cat") || u_streq(words[0], "rm") ||
                   u_streq(words[0], "stat") || u_streq(words[0], "edit")) {
            if (argc != 2) {
                out_str(words[0]);
                out_str(": needs one file name\n");
            } else if (u_streq(words[0], "cat")) {
                cmd_cat(words[1]);
            } else if (u_streq(words[0], "rm")) {
                cmd_rm(words[1]);
            } else if (u_streq(words[0], "stat")) {
                cmd_stat(words[1]);
            } else {
                cmd_edit(words[1]);
            }
        } else if (u_streq(words[0], "mk")) {
            if (argc < 2 || argc > 3) {
                out_str("mk: needs a file name and, if you like, data or text\n");
            } else {
                cmd_mk(words[1], argc == 3 ? words[2] : NULL);
            }
        } else if (u_streq(words[0], "cp")) {
            if (argc != 3) {
                out_str("cp: needs two file names\n");
            } else {
                cmd_cp(words[1], words[2]);
            }
        } else {
            run_program(argc);
        }
    }
}
