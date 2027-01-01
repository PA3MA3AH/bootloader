#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <ctype.h>

typedef struct block {
    size_t size;
    struct block *next;
    uint32_t free;
    uint32_t pad;
    uint64_t reserved;
} block_t;

_Static_assert(sizeof(block_t) == 32, "allocator header");

static block_t *head;

static size_t align16(size_t n) {
    return (n + 15U) & ~(size_t)15U;
}

void *malloc(size_t size) {
    if (size > (size_t)INT64_MAX - sizeof(block_t) - 15U) { errno = ENOMEM; return NULL; }
    size = align16(size ? size : 1);
    if (!size) return NULL;
    for (block_t *b = head; b; b = b->next) {
        if (!b->free || b->size < size) continue;
        if (b->size - size >= sizeof(block_t) + 16U) {
            block_t *rest = (block_t *)((unsigned char *)(b + 1) + size);
            rest->size = b->size - size - sizeof(block_t);
            rest->next = b->next;
            rest->free = 1;
            rest->pad = 0;
            rest->reserved = 0;
            b->size = size;
            b->next = rest;
        }
        b->free = 0;
        return b + 1;
    }
    size_t total = sizeof(block_t) + size;
    void *memory = sbrk((long)total);
    if (memory == (void *)-1) return NULL;
    block_t *b = memory;
    b->size = size;
    b->next = NULL;
    b->free = 0;
    b->pad = 0;
    b->reserved = 0;
    if (!head) head = b;
    else {
        block_t *tail = head;
        while (tail->next) tail = tail->next;
        tail->next = b;
    }
    return b + 1;
}

void free(void *ptr) {
    if (!ptr) return;
    block_t *target = (block_t *)ptr - 1;
    int found = 0;
    for (block_t *b = head; b; b = b->next) {
        if (b == target) {
            found = 1;
            break;
        }
    }
    if (!found || target->free) return;
    target->free = 1;
    for (block_t *b = head; b; b = b->next) {
        while (b->free && b->next && b->next->free &&
               (unsigned char *)(b + 1) + b->size == (unsigned char *)b->next) {
            b->size += sizeof(block_t) + b->next->size;
            b->next = b->next->next;
        }
    }
}

void *calloc(size_t count, size_t size) {
    if (count && size > SIZE_MAX / count) { errno = ENOMEM; return NULL; }
    size_t total = count * size;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t size) {
    if (size > (size_t)INT64_MAX - sizeof(block_t) - 15U) { errno = ENOMEM; return NULL; }
    if (!ptr) return malloc(size);
    if (!size) {
        free(ptr);
        return NULL;
    }
    block_t *b = (block_t *)ptr - 1;
    size_t wanted = align16(size);
    if (b->size >= wanted) {
        if (b->size - wanted >= sizeof(block_t) + 16U) {
            block_t *rest = (block_t *)((unsigned char *)(b + 1) + wanted);
            rest->size = b->size - wanted - sizeof(block_t);
            rest->next = b->next;
            rest->free = 1;
            rest->pad = 0;
            rest->reserved = 0;
            b->size = wanted;
            b->next = rest;
            while (rest->next && rest->next->free &&
                   (unsigned char *)(rest + 1) + rest->size == (unsigned char *)rest->next) {
                rest->size += sizeof(block_t) + rest->next->size;
                rest->next = rest->next->next;
            }
        }
        return ptr;
    }
    void *next = malloc(size);
    if (!next) return NULL;
    memcpy(next, ptr, b->size);
    free(ptr);
    return next;
}

static unsigned long integer(const char *s, char **end, int base, int unsign) {
    const char *p = s;
    int negative = 0;
    if (base && (base < 2 || base > 36)) {
        errno = EINVAL;
        if (end) *end = (char *)s;
        return 0;
    }
    while (*p == ' ' || (*p >= '\t' && *p <= '\r')) ++p;
    if (*p == '+' || *p == '-') {
        negative = *p == '-';
        ++p;
    }
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') &&
        isxdigit((unsigned char)p[2])) {
        p += 2;
        base = 16;
    } else if (base == 0 && p[0] == '0') {
        base = 8;
    } else if (!base) {
        base = 10;
    }
    unsigned long value = 0;
    const char *start = p;
    unsigned long limit = unsign ? UINT64_MAX : (unsigned long)INT64_MAX + negative;
    int overflow = 0;
    for (;;) {
        unsigned char c = (unsigned char)*p;
        unsigned digit;
        if (c >= '0' && c <= '9') digit = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'z') digit = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'Z') digit = (unsigned)(c - 'A' + 10);
        else break;
        if (digit >= (unsigned)base) break;
        if (!overflow) {
            if (value > (limit - digit) / (unsigned long)base) overflow = 1;
            else value = value * (unsigned long)base + digit;
        }
        ++p;
    }
    if (end) *end = (char *)(p == start ? s : p);
    if (p == start) return 0;
    if (overflow) { errno = ERANGE; return unsign || !negative ? limit : 0UL - limit; }
    return negative ? 0UL - value : value;
}

long strtol(const char *s, char **end, int base) { return (long)integer(s, end, base, 0); }
unsigned long strtoul(const char *s, char **end, int base) { return integer(s, end, base, 1); }
long long strtoll(const char *s, char **end, int base) { return strtol(s, end, base); }
unsigned long long strtoull(const char *s, char **end, int base) { return strtoul(s, end, base); }
long atol(const char *s) { return strtol(s, NULL, 10); }
long long atoll(const char *s) { return strtoll(s, NULL, 10); }
long labs(long n) { return n < 0 ? -n : n; }
long long llabs(long long n) { return n < 0 ? -n : n; }

int atoi(const char *s) {
    return (int)strtol(s, NULL, 10);
}

int abs(int value) {
    return value < 0 ? -value : value;
}
