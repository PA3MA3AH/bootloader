/* Freestanding functions used by the lwIP core. */
#include <stdint.h>
#include <string.h>
#include "syscall.h"

uint32_t sys_now(void) { return (uint32_t)sys_gettime(); }
unsigned net_random(void) {
    uint32_t lo,hi;
    __asm__ volatile ("rdtsc" : "=a"(lo),"=d"(hi));
    static unsigned state;
    state ^= lo ^ hi;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}
size_t strlen(const char *s) {
    const char *p = s;
    while (*p) ++p;
    return p-s;
}
int strncmp(const char *a, const char *b, size_t n) {
    while (n && *a && *a == *b) { ++a; ++b; --n; }
    return n ? (unsigned char)*a - (unsigned char)*b : 0;
}
int strcmp(const char *a, const char *b) { return strncmp(a,b,(size_t)-1); }
int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *p = a, *q = b;
    while (n--) { int diff = *p++ - *q++; if (diff) return diff; }
    return 0;
}
void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *p = dst;
    const uint8_t *q = src;
    if ((uintptr_t)p <= (uintptr_t)q) return memcpy(dst,src,n);
    while (n) { --n; p[n] = q[n]; }
    return dst;
}
int atoi(const char *s) {
    unsigned n = 0;
    while (*s >= '0' && *s <= '9') n = n*10 + (*s++ - '0');
    return (int)n;
}
