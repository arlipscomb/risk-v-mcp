/* Console presentation helpers built on kprintf. See console.h. */

#include <stdarg.h>
#include <stddef.h>

#include "console.h"

#define BANNER_INNER 60 /* characters between the banner's side borders */
#define SECTION_WIDTH 64

static void repeat(char c, int count)
{
    for (int i = 0; i < count; i++) {
        kprintf("%c", c);
    }
}

void con_clear(void)
{
#if CON_ANSI
    kprintf("\x1b[2J\x1b[H");
#endif
}

void con_clear_line(void)
{
#if CON_ANSI
    kprintf("\r\x1b[2K");
#else
    kprintf("\r");
#endif
}

void con_move(unsigned row, unsigned col)
{
#if CON_ANSI
    kprintf("\x1b[%u;%uH", row, col);
#else
    (void)row;
    (void)col;
#endif
}

void con_cursor_hide(void)
{
#if CON_ANSI
    kprintf("\x1b[?25l");
#endif
}

void con_cursor_show(void)
{
#if CON_ANSI
    kprintf("\x1b[?25h");
#endif
}

static void banner_rule(void)
{
    kprintf(ANSI_BOLD ANSI_CYAN "+");
    repeat('-', BANNER_INNER);
    kprintf("+" ANSI_RESET "\n");
}

static void banner_line(const char *text, const char *style)
{
    kprintf(ANSI_BOLD ANSI_CYAN "|" ANSI_RESET " %s%-*s" ANSI_RESET " "
            ANSI_BOLD ANSI_CYAN "|" ANSI_RESET "\n",
            style, BANNER_INNER - 2, text);
}

void con_banner(const char *title, const char *subtitle)
{
    banner_rule();
    banner_line(title, ANSI_BOLD);
    if (subtitle != NULL) {
        banner_line(subtitle, ANSI_GRAY);
    }
    banner_rule();
}

void con_section(const char *title)
{
    int len = 0;

    while (title[len] != '\0') {
        len++;
    }

    kprint_ensure_newline();
    kprintf("\n" ANSI_BOLD ANSI_CYAN "== %s ", title);
    repeat('=', SECTION_WIDTH - 4 - len);
    kprintf(ANSI_RESET "\n");
}

void con_kv(const char *label, const char *fmt, ...)
{
    va_list ap;

    kprint_ensure_newline();
    kprintf("  " ANSI_GRAY "%-12s" ANSI_RESET " ", label);
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
    kprintf("\n");
}

static void tagged(const char *style, const char *tag, const char *fmt,
                   va_list ap) __attribute__((format(printf, 3, 0)));
static void tagged(const char *style, const char *tag, const char *fmt,
                   va_list ap)
{
    kprint_ensure_newline();
    kprintf("  %s[%s]" ANSI_RESET " ", style, tag);
    kvprintf(fmt, ap);
    kprintf("\n");
}

void con_ok(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    tagged(ANSI_BOLD ANSI_GREEN, " OK ", fmt, ap);
    va_end(ap);
}

void con_warn(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    tagged(ANSI_BOLD ANSI_YELLOW, "WARN", fmt, ap);
    va_end(ap);
}

void con_fail(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    tagged(ANSI_BOLD ANSI_RED, "FAIL", fmt, ap);
    va_end(ap);
}
