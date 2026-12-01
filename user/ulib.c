/* Helpers for user programs in C. See ulib.h. */

#include "ulib.h"

size_t u_strlen(const char *s)
{
    size_t n = 0;

    while (s[n] != '\0') {
        n++;
    }
    return n;
}

int u_streq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

const char *u_errstr(long e)
{
    switch (e) {
    case E_NOSYS:    return "no such system call";
    case E_FAULT:    return "bad address";
    case E_INVAL:    return "invalid argument";
    case E_NOENT:    return "no such file";
    case E_EXIST:    return "file already exists";
    case E_NOSPC:    return "disk full";
    case E_IO:       return "disk error";
    case E_BADH:     return "bad handle";
    case E_NOHANDLE: return "too many open files";
    case E_PERM:     return "not allowed";
    case E_CHILD:    return "not a child of this job";
    case E_NOMEM:    return "out of memory or job slots";
    case E_NOEXEC:   return "cannot run that file";
    case E_TIMEOUT:  return "timed out";
    case E_DEADLOCK: return "stopped: deadlock";
    default:         return "unknown error";
    }
}

static char obuf[512];
static size_t olen;

void out_flush(void)
{
    size_t off = 0;

    while (off < olen) {
        long r = u_write(0, obuf + off, olen - off);

        if (r <= 0) {
            break;
        }
        off += (size_t)r;
    }
    olen = 0;
}

void out_buf(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (olen == sizeof obuf) {
            out_flush();
        }
        obuf[olen++] = s[i];
    }
}

void out_str(const char *s)
{
    out_buf(s, u_strlen(s));
}

void out_ch(char c)
{
    out_buf(&c, 1);
}

static size_t format_dec(long v, char *buf)
{
    char tmp[24];
    size_t n = 0, len = 0;
    unsigned long u = v < 0 ? 0UL - (unsigned long)v : (unsigned long)v;

    do {
        tmp[n++] = (char)('0' + u % 10);
        u /= 10;
    } while (u != 0);
    if (v < 0) {
        buf[len++] = '-';
    }
    while (n > 0) {
        buf[len++] = tmp[--n];
    }
    return len;
}

void out_dec(long v)
{
    char buf[24];

    out_buf(buf, format_dec(v, buf));
}

void out_dec_pad(long v, int width)
{
    char buf[24];
    size_t len = format_dec(v, buf);

    for (int i = (int)len; i < width; i++) {
        out_ch(' ');
    }
    out_buf(buf, len);
}

void out_str_pad(const char *s, int width)
{
    size_t len = u_strlen(s);

    out_buf(s, len);
    for (int i = (int)len; i < width; i++) {
        out_ch(' ');
    }
}
