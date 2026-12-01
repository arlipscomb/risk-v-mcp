/* Host-side check of the console line editor (src/conin.c). The UART is a
 * script of bytes; job_yield counts how often the reader had to wait. */

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conin.h"
#include "job.h"
#include "jobtab.h"
#include "sysfile.h"
#include "uart.h"

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define EQ(a, b) do { long long x_ = (long long)(a), y_ = (long long)(b); \
    if (x_ != y_) { printf("FAIL line %d: %s is %lld, wanted %lld\n", __LINE__, #a, x_, y_); failures++; } } while (0)

/* Input script. A byte value of 0x100 stands for "nothing there right now". */
static int script[4096];
static size_t script_len, script_pos;
static unsigned yields;
static void (*on_yield)(void);

static void feed(const char *s)
{
    for (; *s != '\0'; s++) {
        script[script_len++] = (unsigned char)*s;
    }
}

static void feed_gap(void) { script[script_len++] = 0x100; }

int uart_getc(void)
{
    if (script_pos >= script_len) {
        return -1;
    }
    int c = script[script_pos];

    if (c == 0x100) {
        script_pos++;
        return -1;
    }
    script_pos++;
    return c;
}

static unsigned wakes;

int jobtab_wake_console(void)
{
    wakes++;
    return 0;
}

void job_block_console(void)
{
    yields++;
    if (on_yield != NULL) {
        on_yield();
    }
    if (yields > 100000) {
        printf("FAIL: reader is stuck waiting\n");
        exit(1);
    }
}

static char echoed[4096];
static size_t echoed_len;

void console_write_job(const struct job *j, const uint8_t *buf, size_t n)
{
    (void)j;
    memcpy(echoed + echoed_len, buf, n);
    echoed_len += n;
    echoed[echoed_len] = '\0';
}

static struct job a = { .id = 1 };
static struct job b = { .id = 2 };

static void reset(void)
{
    script_len = script_pos = 0;
    echoed_len = 0;
    echoed[0] = '\0';
    yields = 0;
    wakes = 0;
    on_yield = NULL;
}

static int64_t rd(struct job *j, char *buf, size_t n)
{
    return conin_read(j, (uint8_t *)buf, n);
}

static jmp_buf b_jmp;
static int b_depth, b_yields, b_waited;
static int64_t b_got = -99;

static void two_jobs_yield(void)
{
    char tmp[16];

    if (b_depth == 0) {
        if (setjmp(b_jmp) == 0) {
            b_depth = 1;
            b_got = conin_read(&b, (uint8_t *)tmp, sizeof tmp); /* must not return */
        } else {
            b_depth = 0;
            b_waited = 1;
        }
    } else if (++b_yields >= 3) {
        longjmp(b_jmp, 1);
    }
}

int main(void)
{
    char buf[512];
    int64_t n;

    /* a plain line, with a wait before it */
    reset();
    feed_gap();
    feed_gap();
    feed("ls\r");
    n = rd(&a, buf, sizeof buf);
    EQ(n, 3);
    CHECK(memcmp(buf, "ls\n", 3) == 0);
    CHECK(strcmp(echoed, "ls\n") == 0);
    EQ(yields, 2);                                     /* blocked twice, never polled */
    EQ(wakes, 1);                                      /* told other readers: a line is done */

    /* LF ends a line too; CR LF is one line, not two */
    reset();
    feed("a\nb\r\nc\n");
    n = rd(&a, buf, sizeof buf);
    EQ(n, 2);
    CHECK(memcmp(buf, "a\n", 2) == 0);
    n = rd(&a, buf, sizeof buf);
    EQ(n, 2);
    CHECK(memcmp(buf, "b\n", 2) == 0);
    n = rd(&a, buf, sizeof buf);
    EQ(n, 2);
    CHECK(memcmp(buf, "c\n", 2) == 0);

    /* an empty line is just "\n" */
    reset();
    feed("\r");
    EQ(rd(&a, buf, sizeof buf), 1);
    CHECK(buf[0] == '\n');

    /* backspace and delete, and backspace on an empty line */
    reset();
    feed("\x7f" "abc\x7f\x08" "d\r");
    n = rd(&a, buf, sizeof buf);
    EQ(n, 3);
    CHECK(memcmp(buf, "ad\n", 3) == 0);
    CHECK(strcmp(echoed, "abc\b \b\b \bd\n") == 0);

    /* Ctrl-U kills the line */
    reset();
    feed("wrong\x15right\r");
    n = rd(&a, buf, sizeof buf);
    EQ(n, 6);
    CHECK(memcmp(buf, "right\n", 6) == 0);

    /* unknown escape sequences, other control characters and high bytes are dropped */
    reset();
    feed("a\x1b[Zb\x1b[1;5Cc\x1c\x1d\x80\xff" "d\x1bx" "e\r");
    n = rd(&a, buf, sizeof buf);
    EQ(n, 6);
    CHECK(memcmp(buf, "abcde\n", 6) == 0);

    /* editing: the cursor keys work, and what is echoed keeps the terminal right */
    reset();
    feed("helo\x1b[D\x1b[Dl\x1b[F" "!\r");
    n = rd(&a, buf, sizeof buf);
    EQ(n, 7);
    CHECK(memcmp(buf, "hello!\n", 7) == 0);

    /* history: Up brings back the earlier lines, also for another job */
    reset();
    feed("one\rtwo\r");
    EQ(rd(&a, buf, sizeof buf), 4);
    EQ(rd(&a, buf, sizeof buf), 4);
    reset();
    feed("\x1b[A\x1b[A\r");               /* Up twice: "two", then "one" */
    n = rd(&b, buf, sizeof buf);
    EQ(n, 4);
    CHECK(memcmp(buf, "one\n", 4) == 0);

    /* Ctrl-C throws the line away; the read goes on and gets the next line */
    reset();
    feed("junk\x03good\r");
    n = rd(&a, buf, sizeof buf);
    EQ(n, 5);
    CHECK(memcmp(buf, "good\n", 5) == 0);
    CHECK(strstr(echoed, "^C\n") != NULL);
    CHECK(wakes >= 2);                                 /* the cancel freed the console, then the line */

    /* a Ctrl-C while another job reads: that job may go on typing after it */
    reset();
    feed("ab\x03");
    feed_gap();
    feed("\r");
    n = rd(&a, buf, sizeof buf);
    EQ(n, 1);
    CHECK(buf[0] == '\n');

    /* Ctrl-D: end of file on an empty line, ignored at the end of one */
    reset();
    feed("\x04");
    EQ(rd(&a, buf, sizeof buf), 0);
    EQ(wakes, 1);                                      /* end of file frees the console too */
    reset();
    feed("ab\x04" "c\r");
    n = rd(&a, buf, sizeof buf);
    EQ(n, 4);
    CHECK(memcmp(buf, "abc\n", 4) == 0);
    reset();
    feed("x\r\x04");                     /* a line, then end of file */
    EQ(rd(&a, buf, sizeof buf), 2);
    EQ(rd(&a, buf, sizeof buf), 0);

    /* a small buffer: the rest of the line comes on the next reads */
    reset();
    feed("hello\r");
    EQ(rd(&a, buf, 2), 2);
    CHECK(memcmp(buf, "he", 2) == 0);
    EQ(rd(&a, buf, 2), 2);
    CHECK(memcmp(buf, "ll", 2) == 0);
    EQ(rd(&a, buf, 2), 2);
    CHECK(memcmp(buf, "o\n", 2) == 0);
    feed("next\r");                      /* only now does a new line start */
    EQ(rd(&a, buf, 100), 5);
    CHECK(memcmp(buf, "next\n", 5) == 0);

    /* a one-byte buffer reads a line a byte at a time */
    reset();
    feed("ab\r");
    EQ(rd(&a, buf, 1), 1);
    CHECK(buf[0] == 'a');
    EQ(rd(&a, buf, 1), 1);
    CHECK(buf[0] == 'b');
    EQ(rd(&a, buf, 1), 1);
    CHECK(buf[0] == '\n');

    /* a long line is cut at CONIN_LINE_MAX - 1 characters plus the '\n' */
    reset();
    for (int i = 0; i < 400; i++) {
        script[script_len++] = 'a' + (i % 26);
    }
    feed("\r");
    static char big[1024];
    n = rd(&a, big, sizeof big);
    EQ(n, CONIN_LINE_MAX);
    CHECK(big[CONIN_LINE_MAX - 1] == '\n');
    CHECK(big[0] == 'a' && big[CONIN_LINE_MAX - 2] == (char)('a' + ((CONIN_LINE_MAX - 2) % 26)));
    /* backspace still works at the limit */
    reset();
    for (int i = 0; i < 300; i++) {
        script[script_len++] = 'x';
    }
    feed("\x7fy\r");
    n = rd(&a, big, sizeof big);
    EQ(n, CONIN_LINE_MAX);
    CHECK(big[CONIN_LINE_MAX - 2] == 'y');

    /* two jobs: B must wait while A is part-way through a line. A types "ab"
     * and then has to wait; at that point B tries to read, yields a few times
     * without getting anything, and is abandoned (longjmp). Then A's input
     * continues and A gets its whole line, untouched by B. */
    reset();
    feed("ab");
    feed_gap();                           /* A has to wait here; "c" and Enter follow */
    feed("c\r");
    on_yield = two_jobs_yield;
    n = rd(&a, buf, sizeof buf);
    on_yield = NULL;
    EQ(n, 4);
    CHECK(memcmp(buf, "abc\n", 4) == 0);
    CHECK(b_waited);
    EQ(b_got, -99);
    feed("z\r");                         /* the console is free again for B */
    EQ(rd(&b, buf, sizeof buf), 2);
    CHECK(memcmp(buf, "z\n", 2) == 0);

    if (failures == 0) {
        printf("console input host test: all checks passed\n");
        return 0;
    }
    printf("console input host test: %d failure(s)\n", failures);
    return 1;
}
