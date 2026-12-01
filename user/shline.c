/* Command-line helpers for the shell. See shline.h. */

#include <stddef.h>

#include "shline.h"

static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

int sh_split(char *line, char **words, int max)
{
    int count = 0;

    for (;;) {
        while (is_space(*line)) {
            *line++ = '\0';
        }
        if (*line == '\0') {
            return count;
        }
        if (count == max) {
            return -1;
        }
        words[count++] = line;
        while (*line != '\0' && !is_space(*line)) {
            line++;
        }
    }
}

int sh_number(const char *s, unsigned long *out)
{
    unsigned long v = 0;
    unsigned long base = 10;

    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    if (*s == '\0') {
        return 0;
    }
    for (; *s != '\0'; s++) {
        unsigned long d;

        if (*s >= '0' && *s <= '9') {
            d = (unsigned long)(*s - '0');
        } else if (base == 16 && *s >= 'a' && *s <= 'f') {
            d = (unsigned long)(*s - 'a' + 10);
        } else if (base == 16 && *s >= 'A' && *s <= 'F') {
            d = (unsigned long)(*s - 'A' + 10);
        } else {
            return 0;
        }
        if (v > (~0UL - d) / base) {
            return 0; /* would not fit */
        }
        v = v * base + d;
    }
    *out = v;
    return 1;
}

static size_t length(const char *s)
{
    size_t n = 0;

    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static int same(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* dir + name into out, capitalised if upper. Returns 0 if it does not fit. */
static int join(char *out, const char *dir, const char *name, int upper)
{
    size_t d = length(dir);
    size_t n = length(name);

    if (d + n > SH_NAME_MAX) {
        return 0;
    }
    for (size_t i = 0; i < d; i++) {
        out[i] = dir[i];
    }
    for (size_t i = 0; i < n; i++) {
        char c = name[i];

        out[d + i] = (upper && c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }
    out[d + n] = '\0';
    return 1;
}

int sh_candidates(const char *cmd, char out[][SH_NAME_MAX + 1], int max)
{
    int count = 0;
    int has_slash = 0;
    size_t n = length(cmd);

    if (n == 0 || n > SH_NAME_MAX) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (cmd[i] == '/') {
            has_slash = 1;
        }
    }
    if (has_slash) {
        if (max > 0) {
            join(out[0], "", cmd, 0);
            count = 1;
        }
        return count;
    }
    for (int d = 0; d < 2; d++) {
        const char *dir = d == 0 ? "BIN/" : "DEMO/";

        for (int upper = 0; upper < 2; upper++) {
            if (count == max || !join(out[count], dir, cmd, upper)) {
                continue;
            }
            if (upper && same(out[count], out[count - 1])) {
                continue; /* already in capitals */
            }
            count++;
        }
    }
    return count;
}
