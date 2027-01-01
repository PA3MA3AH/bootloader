#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>

/* At most one byte of lookahead, including on a non-seekable pipe. */
typedef struct {
    FILE *stream;
    const unsigned char *str;
    size_t used;
    int look;
} input_t;

static int peek(input_t *in) {
    if (in->look == -2)
        in->look = in->stream ? fgetc(in->stream) : *in->str ? *in->str : EOF;
    return in->look;
}

static int take(input_t *in) {
    int c = peek(in);
    if (c != EOF) {
        if (in->str) ++in->str;
        ++in->used;
        in->look = -2;
    }
    return c;
}

static int digit(int c) {
    if (isdigit(c)) return c - '0';
    if (isxdigit(c)) return tolower(c) - 'a' + 10;
    return 16;
}

static int integer(input_t *in, int width, char spec, uint64_t *result) {
    int base = spec == 'o' ? 8 : spec == 'i' ? 0 : strchr("xXp", spec) ? 16 : 10;
    int neg = peek(in) == '-';
    if (neg || peek(in) == '+') { take(in); --width; }
    int any = 0, overflow = 0;
    if (width && peek(in) == '0') {
        any = 1; take(in); --width;
        if (width && (!base || base == 16) && tolower(peek(in)) == 'x') {
            base = 16; take(in); --width; any = 0;
        } else if (!base) base = 8;
    }
    if (!base) base = 10;
    uint64_t value = 0;
    uint64_t limit = spec == 'd' || spec == 'i' ? (uint64_t)INT64_MAX + neg : UINT64_MAX;
    while (width-- && digit(peek(in)) < base) {
        unsigned d = digit(take(in));
        if (value > (limit - d) / base) overflow = 1;
        else value = value * base + d;
        any = 1;
    }
    if (overflow) { errno = ERANGE; value = limit; }
    *result = neg && !(overflow && limit == UINT64_MAX) ? 0-value : value;
    return any;
}

static int floating(input_t *in, int width, int length, void *target) {
    char token[1025];
    int n = 0, point = 0, exponent = 0, digits = 0;
    while (n < width) {
        int c = peek(in);
        if (isdigit(c)) ++digits;
        else if ((c == '+' || c == '-') && (!n || tolower(token[n-1]) == 'e')) {}
        else if (c == '.' && !point && !exponent) point = 1;
        else if (tolower(c) == 'e' && digits && !exponent) { exponent = 1; digits = 0; }
        else break;
        if (n == 1024) { errno = ERANGE; return 0; }
        token[n++] = take(in);
    }
    if (!digits) return 0;
    token[n] = 0;
    if (target) {
        if (length == 3) *(long double *)target = strtold(token, NULL);
        else if (length == 1) *(double *)target = strtod(token, NULL);
        else *(float *)target = strtof(token, NULL);
    }
    return 1;
}

static const char *scanset(const char *fmt, unsigned char set[256]) {
    int exclude = *fmt == '^';
    fmt += exclude;
    memset(set, exclude, 256);
    if (*fmt == ']') set[(unsigned char)*fmt++] = !exclude;
    while (*fmt && *fmt != ']') {
        int first = (unsigned char)*fmt++, last = first;
        if (*fmt == '-' && fmt[1] && fmt[1] != ']') {
            last = (unsigned char)fmt[1];
            fmt += 2;
        }
        for (int c = first; c <= last; ++c) set[c] = !exclude;
    }
    return *fmt ? fmt+1 : NULL;
}

static int scan(input_t *in, const char *fmt, va_list args) {
    int assigned = 0, converted = 0, failed_input = 0;
    while (*fmt) {
        if (isspace((unsigned char)*fmt)) {
            while (isspace(peek(in))) take(in);
            ++fmt;
            continue;
        }
        if (*fmt != '%' || fmt[1] == '%') {
            if (*fmt == '%') ++fmt;
            if (peek(in) == EOF) { failed_input = 1; break; }
            if (peek(in) != (unsigned char)*fmt++) break;
            take(in);
            continue;
        }
        ++fmt;
        int skip = *fmt == '*';
        fmt += skip;
        int width = 0;
        while (isdigit(*fmt)) {
            int d = *fmt++ - '0';
            width = width > (INT32_MAX-d)/10 ? INT32_MAX : width*10+d;
        }
        int length = 0;
        if (*fmt == 'h') { length = -1; if (*++fmt == 'h') { --length; ++fmt; } }
        else if (*fmt == 'l') { length = 1; if (*++fmt == 'l') { ++length; ++fmt; } }
        else if (*fmt == 'z' || *fmt == 't' || *fmt == 'j') { length = 1; ++fmt; }
        else if (*fmt == 'L') { length = 3; ++fmt; }
        if (!*fmt) break;
        char spec = *fmt++;
        if (!width) width = spec == 'c' ? 1 : INT32_MAX;
        if (!strchr("c[n", spec)) while (isspace(peek(in))) take(in);
        if (spec != 'n' && peek(in) == EOF) { failed_input = 1; break; }
        if (strchr("sc[", spec)) {
            if (length) break;
            unsigned char set[256];
            if (spec == '[' && !(fmt = scanset(fmt, set))) break;
            char *dst = skip ? NULL : va_arg(args, char *);
            int n = 0;
            while (n < width && peek(in) != EOF) {
                if ((spec == 's' && isspace(peek(in))) || (spec == '[' && !set[peek(in)])) break;
                int c = take(in);
                if (dst) dst[n] = c;
                ++n;
            }
            if (spec == 'c' && n != width) { failed_input = 1; break; }
            if (!n) break;
            if (dst && spec != 'c') dst[n] = 0;
        } else if (strchr("diuoxXpn", spec)) {
            uint64_t value = in->used;
            if (spec != 'n' && !integer(in, width, spec, &value)) break;
            if (!skip) {
#define STORE(T) (*va_arg(args, T *) = (T)value)
#define STORE_WIDTH(T) do { \
    if (length == -2) STORE(T char); else if (length == -1) STORE(T short); \
    else if (length == 1) STORE(T long); else if (length == 2) STORE(T long long); \
    else STORE(T int); \
} while (0)
                if (spec == 'p') *va_arg(args, void **) = (void *)(uintptr_t)value;
                else if (strchr("din", spec)) STORE_WIDTH(signed);
                else STORE_WIDTH(unsigned);
#undef STORE_WIDTH
#undef STORE
            }
        } else if (strchr("eEfFgG", spec)) {
            void *ptr = NULL;
            if (!skip) {
                if (length == 3) ptr = va_arg(args, long double *);
                else if (length == 1) ptr = va_arg(args, double *);
                else ptr = va_arg(args, float *);
            }
            if (!floating(in, width, length, ptr)) break;
        } else break;
        converted = 1;
        if (!skip && spec != 'n') ++assigned;
    }
    if (in->stream && in->look >= 0) ungetc(in->look, in->stream);
    return failed_input && !converted ? EOF : assigned;
}

int vsscanf(const char *s, const char *fmt, va_list args) {
    input_t in = {.str=(const unsigned char *)s, .look=-2};
    return scan(&in, fmt, args);
}
int vfscanf(FILE *f, const char *fmt, va_list args) {
    input_t in = {.stream=f, .look=-2};
    return scan(&in, fmt, args);
}
int vscanf(const char *fmt, va_list args) { return vfscanf(stdin, fmt, args); }
int sscanf(const char *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsscanf(s, fmt, ap);
    va_end(ap);
    return n;
}
int fscanf(FILE *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vfscanf(f, fmt, ap);
    va_end(ap);
    return n;
}
int scanf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vscanf(fmt, ap);
    va_end(ap);
    return n;
}
