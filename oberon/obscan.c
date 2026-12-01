/* The scanner for Oberon-07. See ob.h and the report's lexical rules. */

#include <string.h>

#include "ob.h"

static const struct {
    const char *name;
    enum ob_tok tok;
} keywords[] = {
    { "ARRAY", T_ARRAY }, { "BEGIN", T_BEGIN }, { "BY", T_BY }, { "CASE", T_CASE },
    { "CONST", T_CONST }, { "DIV", T_DIV }, { "DO", T_DO }, { "ELSE", T_ELSE },
    { "ELSIF", T_ELSIF }, { "END", T_END }, { "FALSE", T_FALSE }, { "FOR", T_FOR },
    { "IF", T_IF }, { "IMPORT", T_IMPORT }, { "IN", T_IN }, { "IS", T_IS },
    { "MOD", T_MOD }, { "MODULE", T_MODULE }, { "NIL", T_NIL }, { "OF", T_OF },
    { "OR", T_OR }, { "POINTER", T_POINTER }, { "PROCEDURE", T_PROCEDURE },
    { "RECORD", T_RECORD }, { "REPEAT", T_REPEAT }, { "RETURN", T_RETURN },
    { "THEN", T_THEN }, { "TO", T_TO }, { "TRUE", T_TRUE }, { "TYPE", T_TYPE },
    { "UNTIL", T_UNTIL }, { "VAR", T_VAR }, { "WHILE", T_WHILE },
};

const char *ob_tok_name(enum ob_tok t)
{
    switch (t) {
    case T_EOF:     return "end of file";
    case T_ERROR:   return "error";
    case T_IDENT:   return "identifier";
    case T_INT:     return "number";
    case T_CHAR:    return "character constant";
    case T_REAL:    return "number";
    case T_STRING:  return "string";
    case T_PLUS:    return "'+'";
    case T_MINUS:   return "'-'";
    case T_STAR:    return "'*'";
    case T_SLASH:   return "'/'";
    case T_TILDE:   return "'~'";
    case T_AMP:     return "'&'";
    case T_DOT:     return "'.'";
    case T_COMMA:   return "','";
    case T_SEMI:    return "';'";
    case T_BAR:     return "'|'";
    case T_LPAREN:  return "'('";
    case T_LBRACK:  return "'['";
    case T_LBRACE:  return "'{'";
    case T_ASSIGN:  return "':='";
    case T_CARET:   return "'^'";
    case T_EQ:      return "'='";
    case T_HASH:    return "'#'";
    case T_LT:      return "'<'";
    case T_GT:      return "'>'";
    case T_LE:      return "'<='";
    case T_GE:      return "'>='";
    case T_DOTDOT:  return "'..'";
    case T_COLON:   return "':'";
    case T_RPAREN:  return "')'";
    case T_RBRACK:  return "']'";
    case T_RBRACE:  return "'}'";
    default:
        break;
    }
    for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++) {
        if (keywords[i].tok == t) {
            return keywords[i].name;
        }
    }
    return "?";
}

void ob_scan_init(struct ob_scan *s, const char *src)
{
    memset(s, 0, sizeof *s);
    s->p = src;
    s->line = 1;
    s->col = 1;
    ob_scan_next(s);
}

static void adv(struct ob_scan *s)
{
    if (*s->p == '\n') {
        s->line++;
        s->col = 1;
    } else {
        s->col++;
    }
    s->p++;
}

static int is_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int is_hex(char c)
{
    return is_digit(c) || (c >= 'A' && c <= 'F');
}

static int hex_value(char c)
{
    return is_digit(c) ? c - '0' : c - 'A' + 10;
}

static void fail(struct ob_scan *s, int line, int col, const char *msg)
{
    s->tok = T_ERROR;
    s->tline = line;
    s->tcol = col;
    strncpy(s->err, msg, sizeof s->err - 1);
    s->err[sizeof s->err - 1] = '\0';
}

/* Skip white space and (nested) comments. Returns 0, or -1 with an error set. */
static int skip(struct ob_scan *s)
{
    for (;;) {
        while (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r') {
            adv(s);
        }
        if (s->p[0] == '(' && s->p[1] == '*') {
            int line = s->line, col = s->col, depth = 0;

            do {
                if (s->p[0] == '(' && s->p[1] == '*') {
                    depth++;
                    adv(s);
                    adv(s);
                } else if (s->p[0] == '*' && s->p[1] == ')') {
                    depth--;
                    adv(s);
                    adv(s);
                } else if (*s->p == '\0') {
                    fail(s, line, col, "unterminated comment");
                    return -1;
                } else {
                    adv(s);
                }
            } while (depth > 0);
            continue;
        }
        return 0;
    }
}

/* A number or a character constant: digit {hexDigit} "H" | digit {hexDigit} "X" |
 * digit {digit} | digit {digit} "." {digit} ["E" ["+"|"-"] digit {digit}]. */
static void number(struct ob_scan *s)
{
    const char *start = s->p;
    int line = s->line, col = s->col;
    size_t n = 0;

    while (is_hex(start[n])) {
        n++;
    }
    int all_decimal = 1;

    for (size_t i = 0; i < n; i++) {
        if (!is_digit(start[i])) {
            all_decimal = 0;
        }
    }

    if (start[n] == 'H' || start[n] == 'X') {
        int is_char = start[n] == 'X';
        uint64_t v = 0;
        size_t sig = 0; /* significant digits: leading zeros do not count */

        for (size_t i = 0; i < n; i++) {
            if (sig == 0 && start[i] == '0') {
                continue;
            }
            sig++;
            if (sig <= 16) {
                v = (v << 4) | (uint64_t)hex_value(start[i]);
            }
        }
        for (size_t i = 0; i < n + 1; i++) {
            adv(s);
        }
        s->tline = line;
        s->tcol = col;
        s->text = start;
        s->len = n + 1;
        if (is_char) {
            if (sig > 2) {
                fail(s, line, col, "character constant out of range");
                return;
            }
            s->tok = T_CHAR;
            s->ival = (int64_t)v;
        } else {
            if (sig > 16) {
                fail(s, line, col, "integer constant too large");
                return;
            }
            s->tok = T_INT;
            s->ival = (int64_t)v; /* a 64-bit two's-complement word */
        }
        return;
    }

    if (!all_decimal) {
        fail(s, line, col, "malformed number");
        return;
    }

    if (start[n] == '.' && start[n + 1] != '.') {
        /* a real number: digits "." {digit} [scale factor] */
        size_t len = n + 1;

        while (is_digit(start[len])) {
            len++;
        }
        if (start[len] == 'E') {
            size_t k = len + 1;

            if (start[k] == '+' || start[k] == '-') {
                k++;
            }
            if (!is_digit(start[k])) {
                fail(s, line, col, "malformed number");
                return;
            }
            while (is_digit(start[k])) {
                k++;
            }
            len = k;
        }
        for (size_t i = 0; i < len; i++) {
            adv(s);
        }
        s->tok = T_REAL;
        s->tline = line;
        s->tcol = col;
        s->text = start;
        s->len = len;
        return;
    }

    uint64_t v = 0;

    for (size_t i = 0; i < n; i++) {
        uint64_t d = (uint64_t)(start[i] - '0');

        if (v > (UINT64_C(0x7fffffffffffffff) - d) / 10) {
            fail(s, line, col, "integer constant too large");
            return;
        }
        v = v * 10 + d;
    }
    for (size_t i = 0; i < n; i++) {
        adv(s);
    }
    s->tok = T_INT;
    s->tline = line;
    s->tcol = col;
    s->text = start;
    s->len = n;
    s->ival = (int64_t)v;
}

void ob_scan_next(struct ob_scan *s)
{
    if (s->tok == T_ERROR) {
        return; /* an error stays */
    }
    if (skip(s) != 0) {
        return;
    }
    int line = s->line, col = s->col;
    char c = *s->p;

    s->tline = line;
    s->tcol = col;
    s->text = NULL;
    s->len = 0;
    s->ival = 0;

    if (c == '\0') {
        s->tok = T_EOF;
        return;
    }
    if (is_letter(c)) {
        const char *start = s->p;
        size_t n = 0;

        while (is_letter(start[n]) || is_digit(start[n])) {
            n++;
        }
        for (size_t i = 0; i < n; i++) {
            adv(s);
        }
        s->tok = T_IDENT;
        s->text = start;
        s->len = n;
        for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++) {
            if (strlen(keywords[i].name) == n && memcmp(keywords[i].name, start, n) == 0) {
                s->tok = keywords[i].tok;
                break;
            }
        }
        return;
    }
    if (is_digit(c)) {
        number(s);
        return;
    }
    if (c == '"') {
        const char *start = s->p + 1;
        size_t n = 0;

        while (start[n] != '"' && start[n] != '\0' && start[n] != '\n') {
            n++;
        }
        if (start[n] != '"') {
            fail(s, line, col, "unterminated string");
            return;
        }
        for (size_t i = 0; i < n + 2; i++) {
            adv(s);
        }
        s->tok = T_STRING;
        s->text = start;
        s->len = n;
        return;
    }

    adv(s);
    switch (c) {
    case '+': s->tok = T_PLUS; break;
    case '-': s->tok = T_MINUS; break;
    case '*': s->tok = T_STAR; break;
    case '/': s->tok = T_SLASH; break;
    case '~': s->tok = T_TILDE; break;
    case '&': s->tok = T_AMP; break;
    case ',': s->tok = T_COMMA; break;
    case ';': s->tok = T_SEMI; break;
    case '|': s->tok = T_BAR; break;
    case '(': s->tok = T_LPAREN; break;
    case ')': s->tok = T_RPAREN; break;
    case '[': s->tok = T_LBRACK; break;
    case ']': s->tok = T_RBRACK; break;
    case '{': s->tok = T_LBRACE; break;
    case '}': s->tok = T_RBRACE; break;
    case '^': s->tok = T_CARET; break;
    case '=': s->tok = T_EQ; break;
    case '#': s->tok = T_HASH; break;
    case '.':
        if (*s->p == '.') {
            adv(s);
            s->tok = T_DOTDOT;
        } else {
            s->tok = T_DOT;
        }
        break;
    case ':':
        if (*s->p == '=') {
            adv(s);
            s->tok = T_ASSIGN;
        } else {
            s->tok = T_COLON;
        }
        break;
    case '<':
        if (*s->p == '=') {
            adv(s);
            s->tok = T_LE;
        } else {
            s->tok = T_LT;
        }
        break;
    case '>':
        if (*s->p == '=') {
            adv(s);
            s->tok = T_GE;
        } else {
            s->tok = T_GT;
        }
        break;
    default: {
        char msg[40];

        if (c >= 0x20 && c < 0x7f) {
            snprintf(msg, sizeof msg, "unexpected character '%c'", c);
        } else {
            snprintf(msg, sizeof msg, "unexpected character 0x%02x", (unsigned)(unsigned char)c);
        }
        fail(s, line, col, msg);
        break;
    }
    }
}
