#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>

static int check_strings(void) {
    char a[64], b[64];
    if (strlen("coreforge") != 9 || strnlen("abc", 2) != 2) return 1;
    memset(a, 'x', sizeof(a));
    if (a[63] != 'x') return 2;
    strcpy(a, "hello");
    if (strcmp(a, "hello") || strncmp(a, "help", 3) || strcmp(a, "hellp") >= 0) return 3;
    strcat(a, " world");
    if (strcmp(a, "hello world") || strstr(a, "lo wo") != a + 3) return 4;
    if (strchr(a, 'w') != a + 6 || strrchr(a, 'l') != a + 9 || strchr(a, 'z')) return 5;
    if (a[0] != 'h' || memchr(a, 'w', 6)) return 6;
    memcpy(b, a, 12);
    if (memcmp(a, b, 12)) return 7;
    memmove(b + 2, b, 10);
    if (memcmp(b, "hehello worl", 12)) return 8;
    char *copy = strdup("dup");
    if (!copy || strcmp(copy, "dup")) return 9;
    free(copy);
    if (atoi(" -42x") != -42 || strtol("0x10", NULL, 0) != 16 ||
        strtol("101", NULL, 2) != 5 || abs(-7) != 7) return 10;
    char *end = NULL;
    if (strtol("999999999999999999999", &end, 10) != 0x7fffffffffffffffL || !end || *end) return 11;
    if (strtol("-999999999999999999999", &end, 10) != (long)0x8000000000000000UL || *end) return 12;
    if (strtol("  +12x", &end, 10) != 12 || *end != 'x') return 13;
    return 0;
}

static int check_format(void) {
    char buf[128], small[4];
    int n = snprintf(buf, sizeof(buf), "%s:%05d:%x:%c:%p:%u%%",
                     "ok", -7, 0x2a, 'Z', (void *)(uintptr_t)0x1234, 9u);
    const char *expected = "ok:-0007:2a:Z:0x1234:9%";
    if (n != (int)strlen(expected) || strcmp(buf, expected)) return 1;
    n = snprintf(small, sizeof(small), "abcdef");
    if (n != 6 || strcmp(small, "abc")) return 2;
    n = snprintf(NULL, 0, "%ld/%lu", -123L, 456UL);
    if (n != 8) return 3;
    if (snprintf(buf, sizeof(buf), "%-4d|%04u|%X", 3, 7u, 0xbeefu) <= 0 ||
        strcmp(buf, "3   |0007|BEEF")) return 4;
    if (snprintf(buf, sizeof(buf), "%-05d|%5c|%%", 7, 'Q') <= 0 ||
        strcmp(buf, "7    |    Q|%")) return 5;
    char big[3000];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    if (snprintf(NULL, 0, "%s%s", big, big) != 5998) return 6;
    return 0;
}

static int check_heap(void) {
    enum { N = 64 };
    unsigned char *blocks[N];
    size_t sizes[N];
    for (int i = 0; i < N; ++i) {
        sizes[i] = (size_t)(i * 37 % 251 + 1);
        blocks[i] = malloc(sizes[i]);
        if (!blocks[i] || ((uintptr_t)blocks[i] & 15U)) return 1;
        memset(blocks[i], i + 1, sizes[i]);
    }
    for (int i = 0; i < N; ++i) {
        for (size_t j = 0; j < sizes[i]; ++j)
            if (blocks[i][j] != (unsigned char)(i + 1)) return 2;
    }
    unsigned char *grown = realloc(blocks[10], 1000);
    if (!grown) return 3;
    for (size_t j = 0; j < sizes[10]; ++j)
        if (grown[j] != 11) return 4;
    blocks[10] = grown;
    memset(grown + sizes[10], 0x5a, 1000 - sizes[10]);
    unsigned char *shrunk = realloc(grown, 64);
    if (!shrunk) return 10;
    for (size_t j = 0; j < 64; ++j)
        if (shrunk[j] != (j < sizes[10] ? 11 : 0x5a)) return 11;
    blocks[10] = realloc(shrunk, 1000);
    if (!blocks[10]) return 12;
    if (sizes[10] > 64) memset(blocks[10] + 64, 11, sizes[10] - 64);
    memset(blocks[10] + sizes[10], 0x5a, 1000 - sizes[10]);
    for (int i = 0; i < N; i += 2) {
        free(blocks[i]);
        blocks[i] = NULL;
    }
    unsigned char *zero = calloc(32, 8);
    if (!zero) return 5;
    for (int i = 0; i < 256; ++i)
        if (zero[i]) return 6;
    free(zero);
    for (int i = 1; i < N; i += 2) {
        for (size_t j = 0; j < (i == 10 ? 1000 : sizes[i]); ++j) {
            unsigned char want = i == 10 && j >= sizes[i] ? 0x5a : (unsigned char)(i + 1);
            if (blocks[i][j] != want) return 7;
        }
        free(blocks[i]);
    }
    free(NULL);
    if (malloc((size_t)INT64_MAX) || malloc(SIZE_MAX)) return 8;
    void *again = malloc(128);
    if (!again) return 9;
    free(again);
    free(again);
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 1 || !argv || !argv[0] || strcmp(argv[0], "/sd1p1/libtest.elf") ||
        argv[1] != NULL) return 100;
    int error = check_strings();
    if (!error) error = check_format();
    if (!error) error = check_heap();
    if (error) {
        printf("libc-test failed: %d\n", error);
        return error;
    }
    (void)cfos_gettime_ms();
    printf("libc-test: strings, printf, malloc/realloc/free OK (pid %d, %s)\n",
           getpid(), argv[0]);
    return 0;
}
