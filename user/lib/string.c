#include <string.h>
#include <stdlib.h>

void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = dst;
    const unsigned char *s = src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else if (d > s) {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    unsigned char *d = dst;
    while (n--) *d++ = (unsigned char)c;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    while (n--) {
        if (*x != *y) return (int)*x - (int)*y;
        ++x;
        ++y;
    }
    return 0;
}

void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = s;
    while (n--) {
        if (*p == (unsigned char)c) return (void *)p;
        ++p;
    }
    return NULL;
}

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

size_t strnlen(const char *s, size_t n) {
    size_t i = 0;
    while (i < n && s[i]) ++i;
    return i;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    while (n) {
        if (*a != *b || !*a) return (int)(unsigned char)*a - (int)(unsigned char)*b;
        ++a;
        ++b;
        --n;
    }
    return 0;
}

char *strcpy(char *dst, const char *src) {
    char *r = dst;
    while ((*dst++ = *src++)) {}
    return r;
}

char *strncpy(char *dst, const char *src, size_t n) {
    char *r = dst;
    while (n && *src) {
        *dst++ = *src++;
        --n;
    }
    while (n--) *dst++ = '\0';
    return r;
}

char *strcat(char *dst, const char *src) {
    char *r = dst;
    while (*dst) ++dst;
    while ((*dst++ = *src++)) {}
    return r;
}

char *strncat(char *dst, const char *src, size_t n) {
    char *r = dst;
    while (*dst) ++dst;
    while (n-- && *src) *dst++ = *src++;
    *dst = '\0';
    return r;
}

char *strchr(const char *s, int c) {
    char target = (char)c;
    for (;;) {
        if (*s == target) return (char *)s;
        if (!*s) return NULL;
        ++s;
    }
}

char *strrchr(const char *s, int c) {
    char target = (char)c;
    const char *found = NULL;
    for (;;) {
        if (*s == target) found = s;
        if (!*s) return (char *)found;
        ++s;
    }
}

char *strstr(const char *haystack, const char *needle) {
    size_t n = strlen(needle);
    if (!n) return (char *)haystack;
    while (*haystack) {
        if (!strncmp(haystack, needle, n)) return (char *)haystack;
        ++haystack;
    }
    return NULL;
}

char *strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *copy = malloc(n);
    if (copy) memcpy(copy, s, n);
    return copy;
}
