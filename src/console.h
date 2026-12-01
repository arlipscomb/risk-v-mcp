#ifndef CONSOLE_H
#define CONSOLE_H

#include "kprintf.h"

/* Console presentation: ANSI colours, cursor control, and a few helpers that
 * give boot output a consistent look (banner, section headings, aligned
 * key/value lines and [ OK ] / [WARN] / [FAIL] result lines).
 *
 * Both switches can be changed here or from the compiler command line
 * (for example -DCON_ANSI=0 to get plain text for a log file). */

/* 1 = send ANSI escape sequences, 0 = plain text. */
#ifndef CON_ANSI
#define CON_ANSI 1
#endif

/* 1 = clear the screen when the kernel starts (hides the OpenSBI banner). */
#ifndef CON_CLEAR_ON_BOOT
#define CON_CLEAR_ON_BOOT 1
#endif

/* Style strings. They are string literals, so they can be joined to other
 * literals: kprintf(ANSI_BOLD ANSI_RED "error" ANSI_RESET "\n"). With
 * CON_ANSI set to 0 they are empty. */
#if CON_ANSI
#define ANSI_RESET   "\x1b[0m"
#define ANSI_BOLD    "\x1b[1m"
#define ANSI_DIM     "\x1b[2m"
#define ANSI_GRAY    "\x1b[90m"
#define ANSI_RED     "\x1b[31m"
#define ANSI_GREEN   "\x1b[32m"
#define ANSI_YELLOW  "\x1b[33m"
#define ANSI_BLUE    "\x1b[34m"
#define ANSI_MAGENTA "\x1b[35m"
#define ANSI_CYAN    "\x1b[36m"
#define ANSI_WHITE   "\x1b[37m"
#else
#define ANSI_RESET   ""
#define ANSI_BOLD    ""
#define ANSI_DIM     ""
#define ANSI_GRAY    ""
#define ANSI_RED     ""
#define ANSI_GREEN   ""
#define ANSI_YELLOW  ""
#define ANSI_BLUE    ""
#define ANSI_MAGENTA ""
#define ANSI_CYAN    ""
#define ANSI_WHITE   ""
#endif

/* Cursor and screen control. These do nothing when CON_ANSI is 0, except
 * con_clear_line, which still returns to the start of the line. */
void con_clear(void);                       /* erase the screen, cursor to the top left */
void con_clear_line(void);                  /* erase the current line, cursor to its start */
void con_move(unsigned row, unsigned col);  /* 1-based */
void con_cursor_hide(void);
void con_cursor_show(void);

/* A boxed title; subtitle may be NULL. */
void con_banner(const char *title, const char *subtitle);

/* A heading that starts a group of related lines. */
void con_section(const char *title);

/* "  label        value": the label is padded so values line up. */
void con_kv(const char *label, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Result lines: "  [ OK ] message", "  [WARN] message", "  [FAIL] message". */
void con_ok(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void con_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void con_fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* CONSOLE_H */
