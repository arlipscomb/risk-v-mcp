/* The console line editor. See lined.h. */

#include <stddef.h>
#include <stdint.h>

#include "lined.h"

/* ---- output: collected and passed on in pieces ---- */

struct emit {
    char b[128];
    size_t n;
    lined_out out;
    void *ctx;
};

static void flush(struct emit *m)
{
    if (m->n > 0) {
        m->out(m->ctx, m->b, m->n);
        m->n = 0;
    }
}

static void put(struct emit *m, char c)
{
    if (m->n == sizeof m->b) {
        flush(m);
    }
    m->b[m->n++] = c;
}

static void repeat(struct emit *m, char c, size_t k)
{
    while (k-- > 0) {
        put(m, c);
    }
}

static void text(struct emit *m, const uint8_t *s, size_t from, size_t to)
{
    for (size_t i = from; i < to; i++) {
        put(m, (char)s[i]);
    }
}

/* ---- the editor ---- */

void lined_reset(struct lined *e)
{
    e->len = 0;
    e->pos = 0;
    e->esc = 0;
    e->browse = -1;
}

void lined_init(struct lined *e)
{
    e->last_was_cr = 0;
    e->kill_len = 0;
    e->hist_next = 0;
    e->hist_count = 0;
    e->saved_len = 0;
    lined_reset(e);
}

/* Make the terminal show the buffer again after a change that started at index
 * `from`. Before the change the line was oldlen long and the cursor at oldpos;
 * now the buffer has e->len bytes and the cursor is at e->pos. The text before
 * `from` is as it was. */
static void repaint(struct emit *m, struct lined *e, size_t from, size_t oldpos, size_t oldlen)
{
    size_t end = e->len > oldlen ? e->len : oldlen;

    if (oldpos > from) {
        repeat(m, '\b', oldpos - from);
    } else if (oldpos < from) {
        text(m, e->buf, oldpos, from); /* unchanged text, typed over to move right */
    }
    text(m, e->buf, from, e->len);
    repeat(m, ' ', oldlen > e->len ? oldlen - e->len : 0); /* wipe what is left of a longer line */
    repeat(m, '\b', end - e->pos);
}

static void insert(struct emit *m, struct lined *e, const uint8_t *s, size_t k)
{
    size_t oldpos = e->pos, oldlen = e->len;

    if (k > LINED_MAX - 1 - e->len) { /* room for the '\n' that ends the line */
        k = LINED_MAX - 1 - e->len;
    }
    if (k == 0) {
        return;
    }
    for (size_t i = e->len; i > e->pos; i--) {
        e->buf[i - 1 + k] = e->buf[i - 1];
    }
    for (size_t i = 0; i < k; i++) {
        e->buf[e->pos + i] = s[i];
    }
    e->len += k;
    e->pos += k;
    e->browse = -1;
    repaint(m, e, oldpos, oldpos, oldlen);
}

/* Remove buf[from, to). If kill is set the text goes to the kill buffer. */
static void remove_range(struct emit *m, struct lined *e, size_t from, size_t to, int kill)
{
    size_t oldpos = e->pos, oldlen = e->len;

    if (to <= from) {
        return;
    }
    if (kill) {
        e->kill_len = to - from;
        for (size_t i = 0; i < e->kill_len; i++) {
            e->kill[i] = e->buf[from + i];
        }
    }
    for (size_t i = to; i < e->len; i++) {
        e->buf[i - (to - from)] = e->buf[i];
    }
    e->len -= to - from;
    if (e->pos >= to) {
        e->pos -= to - from;
    } else if (e->pos > from) {
        e->pos = from;
    }
    e->browse = -1;
    repaint(m, e, from, oldpos, oldlen);
}

static void move_to(struct emit *m, struct lined *e, size_t pos)
{
    if (pos < e->pos) {
        repeat(m, '\b', e->pos - pos);
    } else if (pos > e->pos) {
        text(m, e->buf, e->pos, pos);
    }
    e->pos = pos;
}

/* Replace the whole line with s[0, k). */
static void replace_line(struct emit *m, struct lined *e, const uint8_t *s, size_t k)
{
    size_t oldpos = e->pos, oldlen = e->len;

    for (size_t i = 0; i < k; i++) {
        e->buf[i] = s[i];
    }
    e->len = k;
    e->pos = k;
    repaint(m, e, 0, oldpos, oldlen);
}

static size_t hist_index(const struct lined *e, int k)
{
    return (e->hist_next - 1 - (unsigned)k) % LINED_HISTORY;
}

static void history_up(struct emit *m, struct lined *e)
{
    if (e->browse + 1 >= (int)e->hist_count) {
        return; /* no earlier line */
    }
    if (e->browse < 0) {
        for (size_t i = 0; i < e->len; i++) {
            e->saved[i] = e->buf[i];
        }
        e->saved_len = e->len;
    }
    e->browse++;
    size_t h = hist_index(e, e->browse);
    int keep = e->browse;

    replace_line(m, e, e->hist[h], e->hist_len[h]);
    e->browse = keep;
}

static void history_down(struct emit *m, struct lined *e)
{
    if (e->browse < 0) {
        return;
    }
    e->browse--;
    int keep = e->browse;

    if (e->browse < 0) {
        replace_line(m, e, e->saved, e->saved_len);
    } else {
        size_t h = hist_index(e, e->browse);

        replace_line(m, e, e->hist[h], e->hist_len[h]);
    }
    e->browse = keep;
}

static void remember(struct lined *e)
{
    if (e->len == 0) {
        return;
    }
    if (e->hist_count > 0) { /* not the same as the last one */
        size_t h = hist_index(e, 0);
        int same = e->hist_len[h] == e->len;

        for (size_t i = 0; same && i < e->len; i++) {
            same = e->hist[h][i] == e->buf[i];
        }
        if (same) {
            return;
        }
    }
    size_t h = e->hist_next % LINED_HISTORY;

    for (size_t i = 0; i < e->len; i++) {
        e->hist[h][i] = e->buf[i];
    }
    e->hist_len[h] = e->len;
    e->hist_next++;
    if (e->hist_count < LINED_HISTORY) {
        e->hist_count++;
    }
}

static int is_space(uint8_t c) { return c == ' '; }

static void delete_word_before(struct emit *m, struct lined *e)
{
    size_t from = e->pos;

    while (from > 0 && is_space(e->buf[from - 1])) {
        from--;
    }
    while (from > 0 && !is_space(e->buf[from - 1])) {
        from--;
    }
    remove_range(m, e, from, e->pos, 1);
}

/* A key that moves, found either as a control character or at the end of an
 * escape sequence. Returns 1 if it was one. */
static int motion(struct emit *m, struct lined *e, int key)
{
    switch (key) {
    case 'L': /* left */
        if (e->pos > 0) {
            move_to(m, e, e->pos - 1);
        }
        return 1;
    case 'R': /* right */
        if (e->pos < e->len) {
            move_to(m, e, e->pos + 1);
        }
        return 1;
    case 'H': /* home */
        move_to(m, e, 0);
        return 1;
    case 'E': /* end */
        move_to(m, e, e->len);
        return 1;
    case 'U': /* history: earlier */
        history_up(m, e);
        return 1;
    case 'D': /* history: later */
        history_down(m, e);
        return 1;
    case 'X': /* delete under the cursor */
        if (e->pos < e->len) {
            remove_range(m, e, e->pos, e->pos + 1, 0);
        }
        return 1;
    default:
        return 0;
    }
}

/* The final byte of ESC [ ... or ESC O. */
static void escape_final(struct emit *m, struct lined *e, uint8_t f)
{
    switch (f) {
    case 'A': motion(m, e, 'U'); break;
    case 'B': motion(m, e, 'D'); break;
    case 'C': motion(m, e, 'R'); break;
    case 'D': motion(m, e, 'L'); break;
    case 'H': motion(m, e, 'H'); break;
    case 'F': motion(m, e, 'E'); break;
    case '~':
        if (!e->param) { /* only the plain form: ESC [ n ~ */
            if (e->num == 1 || e->num == 7) {
                motion(m, e, 'H');
            } else if (e->num == 4 || e->num == 8) {
                motion(m, e, 'E');
            } else if (e->num == 3) {
                motion(m, e, 'X');
            }
        }
        break;
    default:
        break; /* an unknown sequence is dropped whole */
    }
}

enum lined_event lined_feed(struct lined *e, uint8_t c, lined_out out, void *ctx)
{
    struct emit m = { .n = 0, .out = out, .ctx = ctx };
    enum lined_event ev = LINED_NONE;

    if (e->esc == 1) {
        if (c == '[') {
            e->esc = 2;
            e->num = 0;
            e->param = 0;
        } else if (c == 'O') {
            e->esc = 3;
        } else if (c == 0x1b) {
            e->esc = 1; /* ESC ESC: the second one starts the sequence */
        } else {
            e->esc = 0; /* ESC and the byte after it, say Alt-x: dropped */
        }
        return LINED_NONE;
    }
    if (e->esc == 2) {
        if (c >= '0' && c <= '9' && !e->param) {
            if (e->num < 10000) {
                e->num = e->num * 10 + (unsigned)(c - '0');
            }
        } else if (c >= 0x20 && c <= 0x3f) {
            e->param = 1; /* ';' and the rest: not the plain form */
        } else if (c >= 0x40 && c <= 0x7e) {
            e->esc = 0;
            escape_final(&m, e, c);
        } else if (c == 0x1b) {
            e->esc = 1;
        } else {
            e->esc = 0; /* a control character inside a sequence: give up on it */
        }
        flush(&m);
        return LINED_NONE;
    }
    if (e->esc == 3) {
        e->esc = 0;
        escape_final(&m, e, c);
        flush(&m);
        return LINED_NONE;
    }
    if (c == 0x1b) {
        e->esc = 1;
        return LINED_NONE;
    }

    if (c == '\n' && e->last_was_cr) {
        e->last_was_cr = 0;
        return LINED_NONE;
    }
    e->last_was_cr = (c == '\r');

    if (c == '\r' || c == '\n') {
        move_to(&m, e, e->len); /* the cursor goes to the end before the newline */
        remember(e);
        e->buf[e->len++] = '\n'; /* there is always room: insert leaves one place */
        put(&m, '\n');
        ev = LINED_LINE;
    } else if (c == 0x04) {
        if (e->len == 0) {
            ev = LINED_EOF;
        } else {
            motion(&m, e, 'X');
        }
    } else if (c == 0x03) {
        move_to(&m, e, e->len);
        put(&m, '^');
        put(&m, 'C');
        put(&m, '\n');
        lined_reset(e);
        ev = LINED_CANCEL;
    } else if (c == 0x7f || c == 0x08) {
        if (e->pos > 0) {
            remove_range(&m, e, e->pos - 1, e->pos, 0);
        }
    } else if (c == 0x15) { /* Ctrl-U */
        remove_range(&m, e, 0, e->len, 1);
    } else if (c == 0x0b) { /* Ctrl-K */
        remove_range(&m, e, e->pos, e->len, 1);
    } else if (c == 0x17) { /* Ctrl-W */
        delete_word_before(&m, e);
    } else if (c == 0x19) { /* Ctrl-Y */
        insert(&m, e, e->kill, e->kill_len);
    } else if (c == 0x01) {
        motion(&m, e, 'H');
    } else if (c == 0x05) {
        motion(&m, e, 'E');
    } else if (c == 0x02) {
        motion(&m, e, 'L');
    } else if (c == 0x06) {
        motion(&m, e, 'R');
    } else if (c == 0x10) {
        motion(&m, e, 'U');
    } else if (c == 0x0e) {
        motion(&m, e, 'D');
    } else if (c == 0x12) { /* Ctrl-R: the line again, on a fresh row */
        put(&m, '\n');
        text(&m, e->buf, 0, e->len);
        repeat(&m, '\b', e->len - e->pos);
    } else if (c >= 0x20 && c <= 0x7e) {
        insert(&m, e, &c, 1);
    }
    /* anything else is ignored */
    flush(&m);
    return ev;
}
