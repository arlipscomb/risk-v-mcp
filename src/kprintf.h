#ifndef KPRINTF_H
#define KPRINTF_H

#include <stdarg.h>
#include <stddef.h>

/* Formatted output to the console (the UART).
 *
 * Supported: %s %c %d %i %u %x %X %p %%, the flags - and 0, a field width
 * (a number or *), and the length modifiers l, ll and z. Not supported: %f,
 * precision, the # flag.
 *
 * The compiler checks formats, so use the right length modifier for the type:
 *   uint64_t / unsigned long  ->  %lu, %lx
 *   int64_t / long            ->  %ld
 *   uint32_t / unsigned int   ->  %u, %x
 *   size_t                    ->  %zu
 *   a 64-bit address          ->  0x%016lx  (or %p for a real pointer)
 *
 * A newline is sent as carriage return plus newline.
 */
void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void kvprintf(const char *fmt, va_list ap) __attribute__((format(printf, 1, 0)));

/* Output for jobs: the n bytes at s, queued for the UART's transmit interrupt
 * (see uart.h) instead of being sent by polling, a newline as carriage return
 * plus newline. Does not wait: the caller makes sure there is room, with
 * console_reserve (sysfile.h). Keeps the same line-start tracking as kprintf. */
void kputs_queued(const char *s, size_t n);

/* Start a new line unless the cursor is already at the start of one. Escape
 * sequences do not count as text, so this works after coloured output. */
void kprint_ensure_newline(void);

#endif /* KPRINTF_H */
