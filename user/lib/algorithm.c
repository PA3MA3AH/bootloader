#include <stdlib.h>

typedef int (*compare_fn)(const void *, const void *);
static void swap(unsigned char *a, unsigned char *b, size_t size) {
    while (size--) {
        unsigned char tmp = *a;
        *a++ = *b;
        *b++ = tmp;
    }
}

/* Iterative heapsort bounds both stack usage and worst-case comparisons. */
static void sift(unsigned char *p, size_t i, size_t n, size_t size, compare_fn cmp) {
    while (i < n / 2) {
        size_t child = 2 * i + 1;
        if (child + 1 < n && cmp(p + child*size, p + (child+1)*size) < 0) ++child;
        if (cmp(p + i*size, p + child*size) >= 0) break;
        swap(p + i*size, p + child*size, size);
        i = child;
    }
}

void qsort(void *base, size_t n, size_t size, compare_fn cmp) {
    unsigned char *p = base;
    if (!size || n > SIZE_MAX / size) return;
    for (size_t i = n / 2; i; --i) sift(p, i-1, n, size, cmp);
    while (n > 1) {
        swap(p, p + --n * size, size);
        sift(p, 0, n, size, cmp);
    }
}

void *bsearch(const void *key, const void *base, size_t n, size_t size, compare_fn cmp) {
    const unsigned char *p = base;
    if (!size || n > SIZE_MAX / size) return NULL;
    while (n) {
        const unsigned char *mid = p + (n / 2) * size;
        int order = cmp(key, mid);
        if (!order) return (void *)mid;
        if (order < 0) n /= 2;
        else { p = mid + size; n -= n / 2 + 1; }
    }
    return NULL;
}

static uint64_t state = 1;
void srand(unsigned seed) { state = seed; }
int rand(void) {
    state = state * 6364136223846793005ULL + 1;
    return (int)(state >> 33);
}
