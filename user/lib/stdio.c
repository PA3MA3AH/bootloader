#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    char *buf;
    size_t cap;
    size_t used;
    size_t total;
} output_t;

static void emit(output_t *out, char c) {
    if (out->buf && out->cap && out->used + 1 < out->cap)
        out->buf[out->used] = c;
    if (out->buf && out->cap) ++out->used;
    ++out->total;
}

static void emit_repeat(output_t *out, char c, unsigned count) {
    while (count--) emit(out, c);
}

static void emit_text(output_t *out, const char *s, size_t n, int width,
                      int left, int zero) {
    if (!s) {
        s = "(null)";
        n = 6;
    }
    unsigned padding = width > (int)n ? (unsigned)width - (unsigned)n : 0;
    if (!left) emit_repeat(out, zero ? '0' : ' ', padding);
    for (size_t i = 0; i < n; ++i) emit(out, s[i]);
    if (left) emit_repeat(out, ' ', padding);
}

static void emit_number(output_t *out, uint64_t value, int negative, int base,
                        int upper, int width, int left, int zero) {
    char digits[32];
    const char *alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    size_t n = 0;
    do {
        digits[n++] = alphabet[value % (unsigned)base];
        value /= (unsigned)base;
    } while (value);
    unsigned prefix = negative ? 1 : 0;
    unsigned padding = width > (int)(n + prefix) ? (unsigned)width - (unsigned)(n + prefix) : 0;
    if (!left) {
        if (negative) emit(out, '-');
        emit_repeat(out, zero ? '0' : ' ', padding);
    } else if (negative) {
        emit(out, '-');
    }
    for (size_t i = n; i > 0; --i) emit(out, digits[i - 1]);
    if (left) emit_repeat(out, ' ', padding);
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list args) {
    output_t out = { .buf = buf, .cap = size };
    for (const char *p = fmt; *p; ++p) {
        if (*p != '%') {
            emit(&out, *p);
            continue;
        }
        const char *percent = p;
        ++p;
        int left = 0, zero = 0;
        for (;; ++p) {
            if (*p == '-') left = 1;
            else if (*p == '0') zero = 1;
            else break;
        }
        int width = 0;
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (*p - '0');
            ++p;
        }
        int length = 0;
        if (*p == 'l') {
            length = 1;
            if (*++p == 'l') {
                length = 2;
                ++p;
            }
        } else if (*p == 'z') {
            length = 3;
            ++p;
        }
        char spec = *p;
        if (!spec) {
            for (const char *q = percent; *q; ++q) emit(&out, *q);
            break;
        }
        if (spec == 's') {
            const char *s = va_arg(args, const char *);
            emit_text(&out, s, s ? strlen(s) : 6, width, left, 0);
        } else if (spec == 'c') {
            char c = (char)va_arg(args, int);
            emit_text(&out, &c, 1, width, left, 0);
        } else if (spec == 'd' || spec == 'i') {
            int64_t value;
            if (length >= 2) value = va_arg(args, long long);
            else if (length == 1) value = va_arg(args, long);
            else if (length == 3) value = (int64_t)va_arg(args, ssize_t);
            else value = va_arg(args, int);
            uint64_t magnitude = value < 0 ? (uint64_t)(-(value + 1)) + 1 : (uint64_t)value;
            emit_number(&out, magnitude, value < 0, 10, 0, width, left, zero);
        } else if (spec == 'u' || spec == 'x' || spec == 'X') {
            uint64_t value;
            if (length >= 2) value = va_arg(args, unsigned long long);
            else if (length == 1) value = va_arg(args, unsigned long);
            else if (length == 3) value = va_arg(args, size_t);
            else value = va_arg(args, unsigned int);
            emit_number(&out, value, 0, spec == 'u' ? 10 : 16, spec == 'X',
                        width, left, zero);
        } else if (spec == 'p') {
            uint64_t value = (uintptr_t)va_arg(args, void *);
            char text[20];
            size_t n = 0;
            do {
                text[n++] = "0123456789abcdef"[value & 15];
                value >>= 4;
            } while (value);
            char result[22];
            size_t k = 0;
            result[k++] = '0';
            result[k++] = 'x';
            while (n) result[k++] = text[--n];
            emit_text(&out, result, k, width, left, 0);
        } else if (spec == '%') {
            emit(&out, '%');
        } else {
            emit(&out, '%');
            emit(&out, spec);
        }
    }
    if (out.buf && out.cap) out.buf[out.used < out.cap ? out.used : out.cap - 1] = '\0';
    return (int)out.total;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return n;
}

int printf(const char *fmt, ...) {
    va_list args, copy;
    va_start(args, fmt);
    va_copy(copy, args);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) {
        va_end(args);
        return -1;
    }
    char *buf = malloc((size_t)n + 1);
    if (!buf) {
        va_end(args);
        return -1;
    }
    vsnprintf(buf, (size_t)n + 1, fmt, args);
    va_end(args);
    size_t done = 0;
    while (done < (size_t)n) {
        ssize_t wrote = write(1, buf + done, (size_t)n - done);
        if (wrote <= 0) {
            free(buf);
            return -1;
        }
        done += (size_t)wrote;
    }
    free(buf);
    return n;
}

int puts(const char *s) {
    size_t n = strlen(s);
    size_t done = 0;
    while (done < n) {
        ssize_t wrote = write(1, s + done, n - done);
        if (wrote <= 0) return -1;
        done += (size_t)wrote;
    }
    return write(1, "\n", 1) == 1 ? 0 : -1;
}

int putchar(int c) {
    char ch = (char)c;
    return write(1, &ch, 1) == 1 ? (unsigned char)ch : -1;
}
