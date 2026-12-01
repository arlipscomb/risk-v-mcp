#ifndef MEM_H
#define MEM_H

#include <stddef.h>

/* Freestanding replacements for the libc routines the compiler may call. */
void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#endif /* MEM_H */
