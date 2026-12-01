/* A small printf for the kernel. See kprintf.h for what it supports. */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "kprintf.h"
#include "uart.h"

/* Track whether the cursor is at the start of a line, skipping over ANSI
 * escape sequences (ESC [ ... final byte) since they print nothing. */
static int esc_state; /* 0 = plain text, 1 = saw ESC, 2 = inside ESC [ ... */
static int at_line_start = 1;

static void track(char c)
{
    if (esc_state == 1) {
        esc_state = (c == '[') ? 2 : 0;
        return;
    }
    if (esc_state == 2) {
        if (c >= 0x40 && c <= 0x7e) {
            esc_state = 0;
        }
        return;
    }
    if (c == '\x1b') {
        esc_state = 1;
        return;
    }
    at_line_start = (c == '\n' || c == '\r');
}

static void put(char c)
{
    if (c == '\n') {
        uart_putc('\r');
        track('\r');
    }
    uart_putc(c);
    track(c);
}

void kputs_queued(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n') {
            if (uart_tx_put('\r') != 0) {
                uart_putc('\r'); /* the caller should have reserved room; if not, do not lose it */
            }
            track('\r');
        }
        if (uart_tx_put((uint8_t)s[i]) != 0) {
            uart_putc(s[i]);
        }
        track(s[i]);
    }
}

void kprint_ensure_newline(void)
{
    if (!at_line_start) {
        put('\n');
    }
}

static void pad(int count, char c)
{
    while (count-- > 0) {
        put(c);
    }
}

static void put_string(const char *s, int width, int left)
{
    int len = 0;

    while (s[len] != '\0') {
        len++;
    }
    if (!left) {
        pad(width - len, ' ');
    }
    for (int i = 0; i < len; i++) {
        put(s[i]);
    }
    if (left) {
        pad(width - len, ' ');
    }
}

static void put_number(uint64_t value, unsigned base, int upper, int negative,
                       int width, int zero, int left)
{
    const char *set = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char digits[24];
    int n = 0;

    do {
        digits[n++] = set[value % base];
        value /= base;
    } while (value != 0);

    int len = n + (negative ? 1 : 0);

    if (!left && !zero) {
        pad(width - len, ' ');
    }
    if (negative) {
        put('-');
    }
    if (!left && zero) {
        pad(width - len, '0');
    }
    while (n > 0) {
        put(digits[--n]);
    }
    if (left) {
        pad(width - len, ' ');
    }
}

void kvprintf(const char *fmt, va_list ap)
{
    for (; *fmt != '\0'; fmt++) {
        if (*fmt != '%') {
            put(*fmt);
            continue;
        }
        fmt++;

        int left = 0;
        int zero = 0;
        int width = 0;
        int longs = 0;

        for (;; fmt++) {
            if (*fmt == '-') {
                left = 1;
            } else if (*fmt == '0') {
                zero = 1;
            } else {
                break;
            }
        }
        if (*fmt == '*') {
            width = va_arg(ap, int);
            if (width < 0) {
                left = 1;
                width = -width;
            }
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9') {
                width = width * 10 + (*fmt - '0');
                fmt++;
            }
        }
        while (*fmt == 'l') {
            longs++;
            fmt++;
        }
        if (*fmt == 'z') {
            longs = 1;
            fmt++;
        }

        switch (*fmt) {
        case 'd':
        case 'i': {
            long v = longs ? va_arg(ap, long) : va_arg(ap, int);
            uint64_t magnitude = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;

            put_number(magnitude, 10, 0, v < 0, width, zero, left);
            break;
        }
        case 'u': {
            uint64_t v = longs ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);

            put_number(v, 10, 0, 0, width, zero, left);
            break;
        }
        case 'x':
        case 'X': {
            uint64_t v = longs ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);

            put_number(v, 16, *fmt == 'X', 0, width, zero, left);
            break;
        }
        case 'p': {
            uint64_t v = (uint64_t)(uintptr_t)va_arg(ap, void *);

            put('0');
            put('x');
            put_number(v, 16, 0, 0, 16, 1, 0);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);

            put_string(s != NULL ? s : "(null)", width, left);
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);

            if (!left) {
                pad(width - 1, ' ');
            }
            put(c);
            if (left) {
                pad(width - 1, ' ');
            }
            break;
        }
        case '%':
            put('%');
            break;
        case '\0':
            return; /* format string ended inside a conversion */
        default:
            put('%');
            put(*fmt);
            break;
        }
    }
}

void kprintf(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
}
