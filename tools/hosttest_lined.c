/* Host-side test of the console line editor (src/lined.c).
 *
 * 1. Directed cases: keys in, the line and the exact terminal output out.
 * 2. A terminal model (a row of characters and a cursor that understands \b,
 *    printable characters and newline) checks that what the editor sends always
 *    leaves the screen showing exactly the buffer, with the cursor at the
 *    editor's cursor.
 * 3. A random comparison against a second, deliberately naive implementation
 *    of the same key meanings.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lined.h"

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define EQ(a, b) do { long long x_ = (long long)(a), y_ = (long long)(b); \
    if (x_ != y_) { printf("FAIL line %d: %s is %lld, wanted %lld\n", __LINE__, #a, x_, y_); failures++; } } while (0)

/* ---- the terminal model ---- */

#define COLS 4096

static char row[COLS + 1];
static size_t col;
static size_t rows;
static int bad_output;        /* a byte the model does not know */
static char raw[1 << 16];     /* everything sent, for the directed cases */
static size_t raw_n;

static void term_reset(void)
{
    memset(row, ' ', COLS);
    row[COLS] = '\0';
    col = 0;
    rows = 0;
    bad_output = 0;
    raw_n = 0;
}

static void term_out(void *ctx, const char *s, size_t n)
{
    (void)ctx;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];

        if (raw_n < sizeof raw - 1) {
            raw[raw_n++] = (char)c;
            raw[raw_n] = '\0';
        }
        if (c == '\b') {
            if (col > 0) {
                col--;
            }
        } else if (c == '\n') {
            memset(row, ' ', COLS);
            col = 0;
            rows++;
        } else if (c >= 0x20 && c < 0x7f) {
            row[col++] = (char)c;
        } else {
            bad_output = 1;
        }
    }
}

/* The model's row without trailing spaces, as a string. */
static const char *shown(void)
{
    static char tmp[COLS + 1];
    size_t n = COLS;

    memcpy(tmp, row, COLS + 1);
    while (n > 0 && tmp[n - 1] == ' ') {
        n--;
    }
    tmp[n] = '\0';
    return tmp;
}

static struct lined ed;

static enum lined_event key(uint8_t c)
{
    return lined_feed(&ed, c, term_out, NULL);
}

static void keys(const char *s)
{
    for (; *s != '\0'; s++) {
        key((uint8_t)*s);
    }
}

static int line_is(const char *want)
{
    return ed.len == strlen(want) && memcmp(ed.buf, want, ed.len) == 0;
}

static void fresh(void)
{
    lined_init(&ed);
    term_reset();
}

#define LEFT  "\x1b[D"
#define RIGHT "\x1b[C"
#define UP    "\x1b[A"
#define DOWN  "\x1b[B"
#define HOME  "\x1b[H"
#define END   "\x1b[F"
#define DEL   "\x1b[3~"

/* ---- directed ---- */

static void test_directed(void)
{
    /* typing echoes the characters, nothing else */
    fresh();
    keys("abc");
    CHECK(line_is("abc"));
    CHECK(strcmp(raw, "abc") == 0);

    /* Enter: the line ends with '\n', echoed as a newline */
    EQ(key('\r'), LINED_LINE);
    CHECK(line_is("abc\n"));
    CHECK(strcmp(raw, "abc\n") == 0);
    lined_reset(&ed);
    EQ(key('\n'), LINED_NONE);                /* the LF of a CR LF */
    EQ(key('\n'), LINED_LINE);                /* a lone LF ends a line */
    CHECK(line_is("\n"));

    /* backspace at the end is the classic "\b \b" */
    fresh();
    keys("ab\x7f");
    CHECK(strcmp(raw, "ab\b \b") == 0);
    keys("\x08");
    CHECK(line_is(""));
    keys("\x7f\x08");                         /* nothing to erase */
    CHECK(line_is(""));
    CHECK(strcmp(raw, "ab\b \b\b \b") == 0);

    /* inserting in the middle repaints the tail and puts the cursor back */
    fresh();
    keys("held" LEFT LEFT "l");
    CHECK(line_is("helld") || line_is("helld"));
    keys("");
    fresh();
    keys("hello" LEFT LEFT "XY");
    CHECK(line_is("helXYlo"));
    CHECK(strcmp(shown(), "helXYlo") == 0);
    EQ(col, 5);
    EQ(ed.pos, 5);

    /* delete and backspace in the middle */
    fresh();
    keys("abcdef" LEFT LEFT LEFT);            /* cursor before 'd' */
    keys("\x7f");
    CHECK(line_is("abdef"));
    keys(DEL);
    CHECK(line_is("abef"));
    CHECK(strcmp(shown(), "abef") == 0);
    EQ(col, 2);
    keys(END DEL);                            /* nothing under the cursor at the end */
    CHECK(line_is("abef"));

    /* Home and End, in all their forms */
    fresh();
    keys("abc" HOME "X");
    CHECK(line_is("Xabc"));
    keys(END "Y");
    CHECK(line_is("XabcY"));
    keys("\x01" "A" "\x05" "Z");
    CHECK(line_is("AXabcYZ"));
    keys("\x1b[1~" "1" "\x1b[4~" "2" "\x1b[7~" "3" "\x1b[8~" "4");
    CHECK(line_is("31AXabcYZ24"));
    keys("\x1bOH" "5" "\x1bOF" "6");
    CHECK(line_is("531AXabcYZ246"));
    CHECK(strcmp(shown(), "531AXabcYZ246") == 0);
    EQ(col, ed.len);

    /* Ctrl-B/F, Ctrl-A/E, Left/Right stop at the ends */
    fresh();
    keys("ab" "\x02\x02\x02" "X" "\x06\x06\x06" "Y");
    CHECK(line_is("XabY"));
    keys(LEFT LEFT LEFT LEFT LEFT LEFT "P" RIGHT RIGHT RIGHT RIGHT RIGHT RIGHT RIGHT "Q");
    CHECK(line_is("PXabYQ"));

    /* Ctrl-K, Ctrl-U, Ctrl-W and Ctrl-Y */
    fresh();
    keys("one two three" "\x17");
    CHECK(line_is("one two "));
    keys("\x17");
    CHECK(line_is("one "));
    keys("\x19");
    CHECK(line_is("one two "));              /* the last word killed comes back... */
    keys("\x17\x17\x17");                    /* ...and killing past the start stops there */
    CHECK(line_is(""));
    fresh();
    keys("hello world" LEFT LEFT LEFT LEFT LEFT "\x0b");
    CHECK(line_is("hello "));
    CHECK(strcmp(shown(), "hello ") == 0 || strcmp(shown(), "hello") == 0);
    keys("\x19" "\x19");
    CHECK(line_is("hello worldworld"));
    keys("\x15");
    CHECK(line_is(""));
    CHECK(strcmp(shown(), "") == 0);
    keys("\x19");
    CHECK(line_is("hello worldworld"));      /* Ctrl-U also fills the kill buffer */
    keys("  " "\x17");
    CHECK(line_is("hello "));                /* the spaces, then the word before them */

    /* history: Up and Down, with the line being typed kept */
    fresh();
    keys("first\r");
    lined_reset(&ed);
    keys("second\r");
    lined_reset(&ed);
    keys("third\r");
    lined_reset(&ed);
    keys("par");
    keys(UP);
    CHECK(line_is("third"));
    keys(UP);
    CHECK(line_is("second"));
    keys(UP);
    CHECK(line_is("first"));
    keys(UP);                                 /* no earlier line */
    CHECK(line_is("first"));
    CHECK(strcmp(shown(), "first") == 0);
    keys(DOWN DOWN);
    CHECK(line_is("third"));
    keys(DOWN);
    CHECK(line_is("par"));                    /* what was being typed */
    CHECK(strcmp(shown(), "par") == 0);
    keys(DOWN);
    CHECK(line_is("par"));
    keys("\x10\x10");                         /* Ctrl-P twice */
    CHECK(line_is("second"));
    keys("\x0e");                             /* Ctrl-N */
    CHECK(line_is("third"));
    keys(" x");                               /* editing a remembered line */
    CHECK(line_is("third x"));
    EQ(key('\r'), LINED_LINE);
    lined_reset(&ed);
    keys(UP);
    CHECK(line_is("third x"));                /* it is now the newest */
    keys(UP UP);
    CHECK(line_is("second"));
    EQ(key('\r'), LINED_LINE);                /* picking one and pressing Enter */
    CHECK(line_is("second\n"));
    lined_reset(&ed);

    /* a repeated line and an empty line are not remembered twice */
    fresh();
    keys("same\r");
    lined_reset(&ed);
    keys("same\r");
    lined_reset(&ed);
    keys("\r");
    lined_reset(&ed);
    keys(UP);
    CHECK(line_is("same"));
    keys(UP);
    CHECK(line_is("same"));                   /* nothing earlier */

    /* the history keeps LINED_HISTORY lines; the oldest are forgotten */
    fresh();
    for (int i = 0; i < LINED_HISTORY + 5; i++) {
        char t[32];

        snprintf(t, sizeof t, "line%d\r", i);
        keys(t);
        lined_reset(&ed);
    }
    for (int i = 0; i < LINED_HISTORY + 3; i++) {
        keys(UP);
    }
    {
        char t[32];

        snprintf(t, sizeof t, "line%d", 5);
        CHECK(line_is(t));                    /* 21 lines typed, 16 kept: line5 is the oldest */
    }

    /* browsing a longer line then a shorter one wipes the leftovers */
    fresh();
    keys("a long line here\r");
    lined_reset(&ed);
    keys("x\r");
    lined_reset(&ed);
    keys(UP UP);
    CHECK(strcmp(shown(), "a long line here") == 0);
    keys(DOWN);
    CHECK(strcmp(shown(), "x") == 0);
    EQ(col, 1);

    /* Ctrl-D: end of input on an empty line, delete under the cursor otherwise */
    fresh();
    EQ(key(0x04), LINED_EOF);
    fresh();
    keys("abc" HOME);
    EQ(key(0x04), LINED_NONE);
    CHECK(line_is("bc"));
    keys(END);
    EQ(key(0x04), LINED_NONE);                /* at the end: nothing, and not end of input */
    CHECK(line_is("bc"));

    /* Ctrl-C: the line is thrown away, "^C" shown, a new row, the editor empty */
    fresh();
    keys("abc" LEFT);
    EQ(key(0x03), LINED_CANCEL);
    CHECK(line_is(""));
    EQ(ed.pos, 0);
    CHECK(strcmp(raw, "abc\b" "c^C\n") == 0 || strstr(raw, "^C\n") != NULL);
    keys("x");
    CHECK(line_is("x"));
    EQ(rows, 1);

    /* Ctrl-R: the line again on a fresh row, cursor kept */
    fresh();
    keys("abcd" LEFT LEFT "\x12");
    CHECK(line_is("abcd"));
    CHECK(strcmp(shown(), "abcd") == 0);
    EQ(col, 2);
    EQ(rows, 1);
    keys("X");
    CHECK(line_is("abXcd"));
    CHECK(strcmp(shown(), "abXcd") == 0);

    /* escape sequences that mean nothing are dropped whole; other keys too */
    fresh();
    keys("a\x1b[Zb\x1b[1;5Cc\x1b[200~d\x1bx" "e\x1b[99999999999" "A" "f");
    CHECK(line_is("abcdef") || line_is("abcdef"));
    fresh();
    keys("a\x1b[1;5Cb");                      /* a modified Right: still Right at the end */
    CHECK(line_is("ab"));
    keys("\x1c\x1d\x1e\x1f\x80\xff\t");
    CHECK(line_is("ab"));
    keys("\x1b\x1b[Dc");                      /* ESC ESC [ D: the second ESC starts a new sequence */
    CHECK(line_is("acb"));

    /* the longest line: LINED_MAX - 1 characters, then the newline */
    fresh();
    for (int i = 0; i < 400; i++) {
        key((uint8_t)('a' + i % 26));
    }
    EQ(ed.len, LINED_MAX - 1);
    keys("\x7f");
    keys("Z");
    keys("Z");                                /* dropped: full */
    EQ(ed.len, LINED_MAX - 1);
    EQ(key('\r'), LINED_LINE);
    EQ(ed.len, LINED_MAX);
    CHECK(ed.buf[LINED_MAX - 1] == '\n');
    CHECK(ed.buf[LINED_MAX - 2] == 'Z');

    /* inserting in the middle of a nearly full line: only what fits goes in */
    fresh();
    for (int i = 0; i < LINED_MAX - 3; i++) {
        key('m');
    }
    keys(HOME);
    keys("abcdef");                           /* only 2 fit: a place is kept for the '\n' */
    EQ(ed.len, LINED_MAX - 1);
    EQ(ed.pos, 2);
    CHECK(memcmp(ed.buf, "ab", 2) == 0);
    CHECK(ed.buf[2] == 'm');
}

/* ---- the model checks ---- */

static uint64_t rng = 88172645463325252ULL;

static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

static unsigned letter_percent = 55; /* how often a random key is a letter or a space */

static const char *const sequences[] = {
    LEFT, RIGHT, UP, DOWN, HOME, END, DEL, "\x1b[1~", "\x1b[4~", "\x1bOH", "\x1bOF", "\x1b[1;5C",
    "\x1b[Z", "\x1bx", "\x1b[200~",
    "\x01", "\x02", "\x05", "\x06", "\x0b", "\x0e", "\x10", "\x12", "\x15", "\x17", "\x19",
    "\x04", "\x7f", "\x08", "\x03", "\r", "\n", "\x00", "\x1c", "\t", "\x80",
};
#define NSEQ (sizeof sequences / sizeof sequences[0])

/* A random key sequence: mostly letters and spaces, some of everything else. */
static void random_input(const char **s, size_t *n, char *scratch)
{
    unsigned r = rnd() % 100;

    if (r < letter_percent) {
        scratch[0] = (char)(r % 3 == 0 ? ' ' : 'a' + rnd() % 26);
        *s = scratch;
        *n = 1;
    } else {
        const char *q = sequences[rnd() % NSEQ];

        *s = q;
        *n = strlen(q);
        if (q[0] == '\0') {   /* the NUL key */
            *n = 1;
        }
    }
}

/* After any key that did not end the line the screen must show the buffer. */
static void check_display(const char *what, long step)
{
    char want[LINED_MAX + 1];

    memcpy(want, ed.buf, ed.len);
    want[ed.len] = '\0';
    for (size_t n = ed.len; n > 0 && want[n - 1] == ' '; n--) {
        want[n - 1] = '\0'; /* the model cannot tell trailing spaces from none */
    }
    if (bad_output || strcmp(shown(), want) != 0 || col != ed.pos || ed.pos > ed.len) {
        printf("FAIL %s at step %ld: shows \"%s\" cursor %zu; buffer \"%s\" cursor %zu%s\n", what,
               step, shown(), col, want, ed.pos, bad_output ? " (bad output byte)" : "");
        failures++;
        exit(1);
    }
}

static void test_display_fuzz(void)
{
    fresh();
    for (long step = 0; step < 300000; step++) {
        const char *s;
        size_t n;
        char scratch[2];
        enum lined_event ev = LINED_NONE;

        random_input(&s, &n, scratch);
        for (size_t i = 0; i < n; i++) {
            ev = key((uint8_t)s[i]);
            if (ev == LINED_LINE) {
                lined_reset(&ed);
                term_reset();     /* the next line starts on a fresh row */
                ev = LINED_NONE;
            } else if (ev == LINED_EOF) {
                ev = LINED_NONE;
            } else if (ev == LINED_CANCEL) {
                term_reset();
                ev = LINED_NONE;
            }
        }
        check_display("display fuzz", step);
    }
}

/* ---- the naive reference ---- */

struct ref {
    char line[LINED_MAX + 8];
    int len, pos;
    char kill[LINED_MAX + 8];
    int kill_len;
    char hist[64][LINED_MAX + 8];
    int hist_len[64];
    int nhist;          /* how many are kept (at most LINED_HISTORY) */
    int browse;         /* -1, or how far back */
    char saved[LINED_MAX + 8];
    int saved_len;
    int last_cr;
    int esc;            /* 0, 1 ESC, 2 CSI, 3 SS3 */
    int num, param;
};

static void ref_init(struct ref *r)
{
    memset(r, 0, sizeof *r);
    r->browse = -1;
}

static void ref_set(struct ref *r, const char *s, int n)
{
    memcpy(r->line, s, (size_t)n);
    r->len = r->pos = n;
}

static void ref_insert(struct ref *r, const char *s, int n)
{
    if (n > LINED_MAX - 1 - r->len) {
        n = LINED_MAX - 1 - r->len;
    }
    if (n == 0) {
        return; /* nothing inserted: nothing changes, history browsing included */
    }
    char tmp[LINED_MAX + 8];

    memcpy(tmp, r->line, (size_t)r->len);
    int w = 0;

    for (int i = 0; i < r->pos; i++) {
        r->line[w++] = tmp[i];
    }
    for (int i = 0; i < n; i++) {
        r->line[w++] = s[i];
    }
    for (int i = r->pos; i < r->len; i++) {
        r->line[w++] = tmp[i];
    }
    r->pos += n;
    r->len = w;
    r->browse = -1;
}

static void ref_cut(struct ref *r, int from, int to, int kill)
{
    if (to <= from) {
        return;
    }
    if (kill) {
        r->kill_len = to - from;
        memcpy(r->kill, r->line + from, (size_t)(to - from));
    }
    memmove(r->line + from, r->line + to, (size_t)(r->len - to));
    r->len -= to - from;
    if (r->pos >= to) {
        r->pos -= to - from;
    } else if (r->pos > from) {
        r->pos = from;
    }
    r->browse = -1;
}

static void ref_up(struct ref *r)
{
    if (r->browse + 1 >= r->nhist) {
        return;
    }
    if (r->browse < 0) {
        memcpy(r->saved, r->line, (size_t)r->len);
        r->saved_len = r->len;
    }
    r->browse++;
    int idx = r->nhist - 1 - r->browse;
    int keep = r->browse;

    ref_set(r, r->hist[idx], r->hist_len[idx]);
    r->browse = keep;
}

static void ref_down(struct ref *r)
{
    if (r->browse < 0) {
        return;
    }
    r->browse--;
    int keep = r->browse;

    if (keep < 0) {
        ref_set(r, r->saved, r->saved_len);
    } else {
        int idx = r->nhist - 1 - keep;

        ref_set(r, r->hist[idx], r->hist_len[idx]);
    }
    r->browse = keep;
}

static void ref_motion(struct ref *r, char k)
{
    switch (k) {
    case 'L': if (r->pos > 0) r->pos--; break;
    case 'R': if (r->pos < r->len) r->pos++; break;
    case 'H': r->pos = 0; break;
    case 'E': r->pos = r->len; break;
    case 'U': ref_up(r); break;
    case 'D': ref_down(r); break;
    case 'X': if (r->pos < r->len) ref_cut(r, r->pos, r->pos + 1, 0); break;
    default: break;
    }
}

static void ref_final(struct ref *r, uint8_t f)
{
    switch (f) {
    case 'A': ref_motion(r, 'U'); break;
    case 'B': ref_motion(r, 'D'); break;
    case 'C': ref_motion(r, 'R'); break;
    case 'D': ref_motion(r, 'L'); break;
    case 'H': ref_motion(r, 'H'); break;
    case 'F': ref_motion(r, 'E'); break;
    case '~':
        if (!r->param) {
            if (r->num == 1 || r->num == 7) ref_motion(r, 'H');
            else if (r->num == 4 || r->num == 8) ref_motion(r, 'E');
            else if (r->num == 3) ref_motion(r, 'X');
        }
        break;
    default: break;
    }
}

/* Returns the same event codes as lined_feed. */
static enum lined_event ref_feed(struct ref *r, uint8_t c)
{
    if (r->esc == 1) {
        if (c == '[') { r->esc = 2; r->num = 0; r->param = 0; }
        else if (c == 'O') { r->esc = 3; }
        else if (c == 0x1b) { r->esc = 1; }
        else r->esc = 0;
        return LINED_NONE;
    }
    if (r->esc == 2) {
        if (c >= '0' && c <= '9' && !r->param) {
            if (r->num < 10000) r->num = r->num * 10 + (c - '0');
        } else if (c >= 0x20 && c <= 0x3f) {
            r->param = 1;
        } else if (c >= 0x40 && c <= 0x7e) {
            r->esc = 0;
            ref_final(r, c);
        } else if (c == 0x1b) {
            r->esc = 1;
        } else {
            r->esc = 0;
        }
        return LINED_NONE;
    }
    if (r->esc == 3) {
        r->esc = 0;
        ref_final(r, c);
        return LINED_NONE;
    }
    if (c == 0x1b) {
        r->esc = 1;
        return LINED_NONE;
    }
    if (c == '\n' && r->last_cr) {
        r->last_cr = 0;
        return LINED_NONE;
    }
    r->last_cr = c == '\r';
    if (c == '\r' || c == '\n') {
        int dup = r->nhist > 0 && r->hist_len[r->nhist - 1] == r->len &&
                  memcmp(r->hist[r->nhist - 1], r->line, (size_t)r->len) == 0;

        if (r->len > 0 && !dup) {
            if (r->nhist == LINED_HISTORY) {
                memmove(r->hist[0], r->hist[1], sizeof r->hist[0] * (LINED_HISTORY - 1));
                memmove(r->hist_len, r->hist_len + 1, sizeof(int) * (LINED_HISTORY - 1));
                r->nhist--;
            }
            memcpy(r->hist[r->nhist], r->line, (size_t)r->len);
            r->hist_len[r->nhist] = r->len;
            r->nhist++;
        }
        r->pos = r->len;
        r->line[r->len++] = '\n';
        return LINED_LINE;
    }
    if (c == 0x04) {
        if (r->len == 0) return LINED_EOF;
        ref_motion(r, 'X');
    } else if (c == 0x03) {
        r->len = r->pos = 0;
        r->browse = -1;
        return LINED_CANCEL;
    } else if (c == 0x7f || c == 0x08) {
        if (r->pos > 0) ref_cut(r, r->pos - 1, r->pos, 0);
    } else if (c == 0x15) {
        ref_cut(r, 0, r->len, 1);
    } else if (c == 0x0b) {
        ref_cut(r, r->pos, r->len, 1);
    } else if (c == 0x17) {
        int from = r->pos;

        while (from > 0 && r->line[from - 1] == ' ') from--;
        while (from > 0 && r->line[from - 1] != ' ') from--;
        ref_cut(r, from, r->pos, 1);
    } else if (c == 0x19) {
        ref_insert(r, r->kill, r->kill_len);
    } else if (c == 0x01) ref_motion(r, 'H');
    else if (c == 0x05) ref_motion(r, 'E');
    else if (c == 0x02) ref_motion(r, 'L');
    else if (c == 0x06) ref_motion(r, 'R');
    else if (c == 0x10) ref_motion(r, 'U');
    else if (c == 0x0e) ref_motion(r, 'D');
    else if (c >= 0x20 && c <= 0x7e) {
        char ch = (char)c;

        ref_insert(r, &ch, 1);
    }
    return LINED_NONE;
}

static void test_reference_fuzz(void)
{
    struct ref r;

    fresh();
    ref_init(&r);
    for (long step = 0; step < 400000; step++) {
        const char *s;
        size_t n;
        char scratch[2];

        random_input(&s, &n, scratch);
        for (size_t i = 0; i < n; i++) {
            enum lined_event a = key((uint8_t)s[i]);
            enum lined_event b = ref_feed(&r, (uint8_t)s[i]);

            if (a != b || ed.len != (size_t)r.len || ed.pos != (size_t)r.pos ||
                memcmp(ed.buf, r.line, (size_t)r.len) != 0) {
                printf("FAIL reference fuzz at step %ld byte %zu (0x%02x): event %d vs %d, "
                       "line [%.*s]/%zu vs [%.*s]/%d\n", step, i, (unsigned char)s[i], a, b,
                       (int)ed.len, ed.buf, ed.pos, r.len, r.line, r.pos);
                failures++;
                exit(1);
            }
            if (a == LINED_LINE) {
                lined_reset(&ed);
                r.len = r.pos = 0;
                r.browse = -1;
                r.esc = 0;
                term_reset();
            } else if (a == LINED_CANCEL) {
                term_reset();
            }
        }
    }
}

int main(void)
{
    test_directed();
    test_display_fuzz();
    test_reference_fuzz();
    letter_percent = 97; /* long lines: reach the length limit and fill the history */
    test_display_fuzz();
    test_reference_fuzz();
    if (failures == 0) {
        printf("line editor host test: all checks passed\n");
        return 0;
    }
    printf("line editor host test: %d failure(s)\n", failures);
    return 1;
}
