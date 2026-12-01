#ifndef LINED_H
#define LINED_H

#include <stddef.h>
#include <stdint.h>

/* The console's line editor: one line of text being typed, with a cursor, a
 * kill buffer and a history of earlier lines. It knows nothing about the UART
 * or about jobs: bytes go in one at a time (lined_feed), and the bytes that
 * make the terminal show the same as the buffer come out through a callback.
 * That keeps it testable on the host (tools/hosttest_lined.c).
 *
 * The display is kept right using only characters every terminal understands:
 * backspace (\b), spaces and the text itself, never cursor-movement escape
 * sequences, so it works with CON_ANSI off too. The one limit of that: a line
 * that wraps past the terminal's right edge cannot be edited on its earlier
 * row, since a backspace does not go up a row.
 *
 * Keys:
 *   printable (0x20-0x7e)  insert at the cursor
 *   Enter (CR or LF)       end the line (a LF right after a CR is ignored)
 *   Backspace, Delete      delete before / under the cursor
 *   Left, Right, Ctrl-B, Ctrl-F        move the cursor
 *   Home, End, Ctrl-A, Ctrl-E          to the start / end of the line
 *   Up, Down, Ctrl-P, Ctrl-N           earlier / later lines of the history
 *   Ctrl-K   delete from the cursor to the end (into the kill buffer)
 *   Ctrl-U   delete the whole line (into the kill buffer)
 *   Ctrl-W   delete the word before the cursor (into the kill buffer)
 *   Ctrl-Y   insert the kill buffer at the cursor
 *   Ctrl-R   show the line again on a fresh row (after other output got in the way)
 *   Ctrl-D   on an empty line: end of input; otherwise delete under the cursor
 *   Ctrl-C   cancel the line: shows "^C", starts over
 * Everything else (other control characters, bytes above 0x7e, unknown escape
 * sequences) is dropped. */

#define LINED_MAX     256 /* longest line, counting the final '\n' */
#define LINED_HISTORY 16  /* lines remembered */

enum lined_event {
    LINED_NONE,   /* nothing for the caller to do yet */
    LINED_LINE,   /* a line is complete: buf holds len bytes, the last is '\n' */
    LINED_EOF,    /* Ctrl-D on an empty line */
    LINED_CANCEL  /* Ctrl-C: the line was thrown away and the editor is empty again */
};

/* Where the editor sends what the terminal must show. A '\n' in it is a
 * newline (the console turns it into CR LF). */
typedef void (*lined_out)(void *ctx, const char *s, size_t n);

struct lined {
    uint8_t buf[LINED_MAX];
    size_t len;   /* bytes in buf */
    size_t pos;   /* the cursor: 0..len, before a LINED_LINE */

    /* the rest is private */
    int esc;      /* 0 plain, 1 after ESC, 2 inside ESC [ ..., 3 after ESC O */
    unsigned num; /* the first number of an ESC [ sequence */
    int param;    /* parameter bytes after the first number have started */
    int last_was_cr;
    uint8_t kill[LINED_MAX];
    size_t kill_len;
    uint8_t hist[LINED_HISTORY][LINED_MAX];
    size_t hist_len[LINED_HISTORY];
    unsigned hist_next;   /* where the next remembered line goes; counts up */
    unsigned hist_count;  /* lines remembered */
    int browse;           /* -1: editing a new line; k: showing the kth most recent */
    uint8_t saved[LINED_MAX]; /* the line being typed, while browsing */
    size_t saved_len;
};

/* An empty editor with an empty history. */
void lined_init(struct lined *e);

/* Start a new line (after LINED_LINE has been taken). The history stays. */
void lined_reset(struct lined *e);

/* Feed one received byte. The terminal output it causes goes to out (called
 * zero or more times, before this returns). */
enum lined_event lined_feed(struct lined *e, uint8_t c, lined_out out, void *ctx);

#endif /* LINED_H */
