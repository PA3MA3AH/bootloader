#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>

typedef struct { char *buf; size_t cap, total; } output_t;

/* Count omitted bytes without walking a potentially enormous padding field. */
static void emit(output_t *out, const char *s, char fill, size_t n) {
    if (out->total < out->cap) {
        size_t used = out->cap - out->total;
        if (used > n) used = n;
        if (s) memcpy(out->buf + out->total, s, used);
        else memset(out->buf + out->total, fill, used);
    }
    out->total += n;
}

static int field(const char **fmt) {
    int n = 0;
    while (**fmt >= '0' && **fmt <= '9') {
        int d = *(*fmt)++ - '0';
        if (n > (INT32_MAX - d) / 10) return -1;
        n = n * 10 + d;
    }
    return n;
}

/* A binary64 has at most 1074 fractional places. Convert its significand
 * exactly before rounding, including halfway cases and subnormals. */
static size_t decimal(char *dst, uint64_t bits, int spec, int precision, int alt) {
    int exponent = (int)(bits >> 52);
    uint64_t value = bits & ((1ULL << 52) - 1);
    int upper = spec < 'a';
    spec |= 32;
    if (exponent == 2047) {
        memcpy(dst, value ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf"), 3);
        return 3;
    }
    if (exponent) value |= 1ULL << 52;
    exponent = value ? (exponent ? exponent : 1) - 1075 : 0;
    unsigned char digits[800];
    int n = 0;
    do { digits[n++] = value % 10; value /= 10; } while (value);
    int scale = exponent < 0 ? -exponent : 0;
    int multiplier = scale ? 5 : 2;
    for (int step = scale ? scale : exponent; step; --step) {
        int carry = 0;
        for (int i = 0; i < n; ++i) {
            int d = digits[i] * multiplier + carry;
            digits[i] = d % 10;
            carry = d / 10;
        }
        if (carry) digits[n++] = carry;
    }
    if (precision < 0) precision = 6;
    if (spec == 'g' && !precision) precision = 1;
    int cut = spec == 'f' ? scale - precision : n - precision - (spec == 'e');
    if (cut > n) return decimal(dst, 0, spec, precision, alt);
    if (cut > 0) {
        int sticky = 0;
        for (int i = 0; i < cut-1; ++i) sticky |= digits[i];
        int up = digits[cut-1] > 5 || (digits[cut-1] == 5 &&
                 (sticky || (cut < n && (digits[cut] & 1))));
        memset(digits, 0, cut);
        if (up) {
            int i = cut;
            while (i < n && digits[i] == 9) digits[i++] = 0;
            if (i == n) digits[n++] = 1;
            else ++digits[i];
        }
    }
    int power = n - scale - 1;
    int sci = spec == 'e' || (spec == 'g' && (power < -4 || power >= precision));
    if (spec == 'g') {
        precision -= sci ? 1 : power + 1;
        if (!alt) {
            int low = 0;
            while (low < n-1 && !digits[low]) ++low;
            int useful = (sci ? n-1 : scale) - low;
            if (precision > useful) precision = useful;
            if (precision < 0) precision = 0;
        }
    }
    int point = sci ? n-1 : scale;
    char *p = dst;
    for (int i = n-1 > point ? n-1 : point; i >= point; --i)
        *p++ = i < n ? '0' + digits[i] : '0';
    if (precision || alt) *p++ = '.';
    for (int i = 1; i <= precision; ++i)
        *p++ = point-i >= 0 && point-i < n ? '0' + digits[point-i] : '0';
    if (sci) {
        *p++ = upper ? 'E' : 'e';
        *p++ = power < 0 ? '-' : '+';
        if (power < 0) power = -power;
        if (power >= 100) *p++ = '0' + power / 100;
        *p++ = '0' + power / 10 % 10;
        *p++ = '0' + power % 10;
    }
    return p - dst;
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list args) {
    output_t out = {buf, size ? size-1 : 0, 0};
    for (const char *p = fmt; *p; ++p) {
        if (*p != '%') { emit(&out, NULL, *p, 1); continue; }
        int left = 0, zero = 0, alt = 0, plus = 0, space = 0;
        for (++p; *p && strchr("-0#+ ", *p); ++p) {
            left |= *p == '-'; zero |= *p == '0'; alt |= *p == '#';
            plus |= *p == '+'; space |= *p == ' ';
        }
        int width, precision = -1;
        if (*p == '*') {
            width = va_arg(args, int);
            ++p;
            if (width == INT32_MIN) goto range;
            if (width < 0) { left = 1; width = -width; }
        } else if ((width = field(&p)) < 0) goto range;
        if (*p == '.') {
            ++p;
            if (*p == '*') { precision = va_arg(args, int); ++p; }
            else if ((precision = field(&p)) < 0) goto range;
        }
        int length = 0;
        if (*p == 'h') { length = -1; if (*++p == 'h') { --length; ++p; } }
        else if (*p == 'l') { length = 1; if (*++p == 'l') { ++length; ++p; } }
        else if (*p == 'z' || *p == 't' || *p == 'j') { length = 1; ++p; }
        char spec = *p;
        if (!spec) { emit(&out, NULL, '%', 1); break; }
        char tmp[1400], prefix[2];
        const char *text = tmp;
        size_t len = 0, pre = 0, zeros = 0;
        int negative = 0, sign = 0;
        if (spec == 's') {
            text = va_arg(args, const char *);
            if (!text) text = "(null)";
            len = precision < 0 ? strlen(text) : strnlen(text, precision);
            zero = 0;
        } else if (spec == 'c' || spec == '%') {
            tmp[len++] = spec == 'c' ? va_arg(args, int) : '%';
            zero = 0;
        } else if (strchr("diuoxXp", spec)) {
            unsigned base = spec == 'o' ? 8 : strchr("xXp", spec) ? 16 : 10;
            uint64_t value;
            sign = spec == 'd' || spec == 'i';
            if (spec == 'p') value = (uintptr_t)va_arg(args, void *);
            else if (sign) {
                int64_t v = length == 2 ? va_arg(args, long long) :
                            length == 1 ? va_arg(args, long) : va_arg(args, int);
                if (length == -1) v = (short)v;
                if (length == -2) v = (signed char)v;
                negative = v < 0;
                value = negative ? 0ULL - (uint64_t)v : (uint64_t)v;
            } else {
                value = length == 2 ? va_arg(args, unsigned long long) :
                        length == 1 ? va_arg(args, unsigned long) : va_arg(args, unsigned);
                if (length == -1) value = (unsigned short)value;
                if (length == -2) value = (unsigned char)value;
            }
            if (spec == 'p' || (alt && base == 16 && value)) {
                prefix[pre++] = '0'; prefix[pre++] = spec == 'X' ? 'X' : 'x';
            }
            const char *hex = spec == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
            if (value || precision != 0 || spec == 'p') {
                do { tmp[sizeof(tmp)-1-len++] = hex[value % base]; value /= base; } while (value);
            }
            text = tmp + sizeof(tmp) - len;
            if (precision >= 0) {
                zero = 0;
                if ((size_t)precision > len) zeros = precision - len;
            }
            if (alt && base == 8 && !zeros && (!len || *text != '0')) ++zeros;
        } else if (strchr("fFeEgG", spec)) {
            if (precision > 1074) goto range;
            union { double d; uint64_t u; } v = {va_arg(args, double)};
            sign = 1;
            negative = v.u >> 63;
            v.u &= UINT64_MAX >> 1;
            if (v.u >> 52 == 2047) zero = 0;
            len = decimal(tmp, v.u, spec, precision, alt);
        } else {
            tmp[len++] = '%'; tmp[len++] = spec;
        }
        if (sign && (negative || plus || space)) prefix[pre++] = negative ? '-' : plus ? '+' : ' ';
        size_t total = len + pre + zeros;
        size_t pad = (size_t)width > total ? width - total : 0;
        if (!left && !zero) emit(&out, NULL, ' ', pad);
        emit(&out, prefix, 0, pre);
        emit(&out, NULL, '0', zeros + (zero && !left ? pad : 0));
        emit(&out, text, 0, len);
        if (left) emit(&out, NULL, ' ', pad);
        if (out.total > INT32_MAX) goto range;
    }
    if (size) buf[out.total < size ? out.total : size-1] = 0;
    if (out.total <= INT32_MAX) return (int)out.total;
range:
    if (size) buf[0] = 0;
    errno = ERANGE;
    return -1;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return n;
}
int vsprintf(char *buf, const char *fmt, va_list args) {
    return vsnprintf(buf, SIZE_MAX, fmt, args);
}
int sprintf(char *buf, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int n = vsprintf(buf, fmt, args);
    va_end(args);
    return n;
}

int vfprintf(FILE *stream, const char *fmt, va_list args) {
    char local[256], *buf = local;
    va_list copy;
    va_copy(copy, args);
    int n = vsnprintf(local, sizeof(local), fmt, copy);
    va_end(copy);
    if (n < 0) return -1;
    if ((size_t)n >= sizeof(local)) {
        buf = malloc((size_t)n + 1);
        if (!buf) return -1;
        vsnprintf(buf, (size_t)n + 1, fmt, args);
    }
    if (fwrite(buf, 1, n, stream) != (size_t)n) n = -1;
    if (buf != local) free(buf);
    return n;
}
int fprintf(FILE *stream, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int n = vfprintf(stream, fmt, args);
    va_end(args);
    return n;
}
int vprintf(const char *fmt, va_list args) { return vfprintf(stdout, fmt, args); }
int printf(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int n = vprintf(fmt, args);
    va_end(args);
    return n;
}
int puts(const char *s) {
    return fputs(s, stdout) < 0 || fputc('\n', stdout) < 0 ? EOF : 0;
}
int putchar(int c) { return fputc(c, stdout); }
