#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <errno.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <time.h>
#include <limits.h>
#include <assert.h>

#ifdef __CFOS__
#define DATA "/sd0p1"
#else
#define DATA "/sd1p1"
#endif

static int check_context(void) {
    if (!environ || setenv("CF_A", "a", 1) || setenv("CF_B", "b", 1) ||
        setenv("CF_A", "z", 0) || strcmp(getenv("CF_A"), "a") ||
        unsetenv("CF_A") || getenv("CF_A") || strcmp(getenv("CF_B"), "b") ||
        unsetenv("CF_B") || !setenv("bad=key", "x", 1) || errno != EINVAL) return 61;
    if (opendir(DATA "/hello.c") || errno != ENOTDIR) return 62;
    DIR *dir = opendir(DATA);
    if (!dir || dirfd(dir) < 0) return 63;
    unsigned counts[2] = {0};
    for (int i = 0; i < 2; ++i) {
        errno = 0;
        for (struct dirent *e; (e = readdir(dir)); ) if (e->d_name[0]) ++counts[i];
        if (errno) return 64;
        rewinddir(dir);
    }
    if (closedir(dir) || !counts[0] || counts[0] != counts[1]) return 65;
    time_t epoch = 0, yesterday = -1;
    if (strcmp(ctime(&epoch), "Thu Jan  1 00:00:00 1970\n") ||
        strcmp(ctime(&yesterday), "Wed Dec 31 23:59:59 1969\n")) return 66;
    struct tm leap = {.tm_year=100, .tm_mon=1, .tm_mday=29, .tm_hour=23, .tm_min=59, .tm_sec=60};
    char text[48];
    if (mktime(&leap) != 951868800 || !strftime(text, sizeof text, "%F %T %j", &leap) ||
        strcmp(text, "2000-03-01 00:00:00 061") || strftime(text, 5, "%F", &leap)) return 67;
    time_t now;
    if (time(&now) < 946684800 || !gmtime_r(&now, &leap) || mktime(&leap) != now) return 68;
    return 0;
}

static int compare(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

static int check_utilities(void) {
    for (int c = -1; c < 256; ++c) {
        if (!!isprint(c) != (c >= 32 && c <= 126) ||
            !!isspace(c) != (c == 32 || (c >= 9 && c <= 13)) ||
            !!isalnum(c) != (!!isalpha(c) || !!isdigit(c)) ||
            toupper(c) != (c >= 'a' && c <= 'z' ? c - 32 : c)) return 21;
    }
    char input[] = ";;one,two,,", *save;
    char *a = strtok_r(input, ",;", &save), *b = strtok_r(NULL, ",;", &save);
    if (!a || !b || strcasecmp(a, "ONE") || strcmp(b, "two") || strtok_r(NULL, ",;", &save))
        return 22;
    char *end;
    errno = 0;
    if (strtoull("18446744073709551615", &end, 10) != UINT64_MAX || *end || errno) return 23;
    if (strtoul("18446744073709551616!", &end, 10) != UINT64_MAX ||
        *end != '!' || errno != ERANGE || strtol("0x", &end, 0) || *end != 'x') return 24;
    if (strtod("-0x1.8p+2#", &end) != -6.0 || *end != '#' ||
        strtof("1.25e1", NULL) != 12.5f || strtold("2.5", NULL) != 2.5L) return 25;
    errno = 0;
    if (strtod("1e9999!", &end) != 1.0/0.0 || *end != '!' || errno != ERANGE) return 29;
    errno = 0;
    if (strtol("0", &end, 1) || *end != '0' || errno != EINVAL ||
        strtoll("-9223372036854775808", &end, 10) != LLONG_MIN || *end) return 30;
    int table[] = {7, -4, 33, -4, 0, 7, 1}, key = 1;
    qsort(table, 7, sizeof(int), compare);
    for (int i = 1; i < 7; ++i) if (table[i-1] > table[i]) return 26;
    if (bsearch(&key, table, 7, sizeof(int), compare) != table + 3) return 27;
    srand(9);
    int value = rand();
    srand(9);
    if (value != rand() || strcmp(strerror(ENOENT), "No such file or directory")) return 28;
    return 0;
}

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
    snprintf(buf, sizeof buf, "%5d|%#08x|%#.0o|%.0d|%+.*f|%-*.*s", -7, 42u, 0u, 0, 2, 1.125, 5, 3, "hello");
    if (strcmp(buf, "   -7|0x00002a|0||+1.12|hel  ")) return 7;
    snprintf(buf, sizeof buf, "%.0f %.0f %.2e %.3g %g %F %f", 2.5, 3.5, 999.875, 0.000012345,
             12.0, 1.0/0.0, -0.0);
    if (strcmp(buf, "2 4 1.00e+03 1.23e-05 12 INF -0.000000")) return 8;
    if (snprintf(small, sizeof small, "%1000000000d", 9) != 1000000000 || strcmp(small, "   ")) return 9;
    if (snprintf(small, sizeof small, "%2147483648u", 1u) != -1 || errno != ERANGE) return 10;
    return 0;
}

static int check_streams(const char *path) {
    char buf[64], small[7];
    int number = 0, consumed = -1;
    double real;
    if (sscanf(" 0x2a:cf-3 1.25e+1", "%i:%2[a-z]%*d %lf%n", &number, buf, &real, &consumed) != 3 ||
        number != 42 || strcmp(buf, "cf") || real != 12.5 || consumed != 18) return 53;
    if (sscanf("", "%d", &number) != EOF || sscanf("x", "%i", &number) != 0 ||
        sscanf("12", "%3c", buf) != EOF) return 54;
    FILE *f = fopen(path, "w+bx");
    if (!f || setvbuf(f, small, _IOFBF, sizeof small)) return 41;
    if (fopen(path, "wx") || errno != EEXIST) return 42;
    if (fprintf(f, "%s:%04d\n", "CFOS", 17) != 10 || ftell(f) != 10 || fflush(NULL)) return 43;
    rewind(f);
    if (fscanf(f, "%4[^:]:%d", buf, &number) != 2 || number != 17 ||
        strcmp(buf, "CFOS") || fgetc(f) != '\n') return 55;
    rewind(f);
    if (fgetc(f) != 'C' || ftell(f) != 1 || ungetc('Z', f) != 'Z' ||
        ungetc('X', f) != EOF || ftell(f) != 0 || fgetc(f) != 'Z') return 44;
    if (fseek(f, 2, SEEK_CUR) || fgetc(f) != 'S' || fputc('!', f) != '!' ||
        fseek(f, -1, SEEK_CUR) || fgetc(f) != '!') return 45;
    if (fread(buf, 2, 4, f) != 2 || !feof(f) || ferror(f) || memcmp(buf, "0017\n", 5))
        return 46;
    if (ungetc('x', f) != 'x' || feof(f) || getc(f) != 'x' || fclose(f)) return 47;
    f = fopen(path, "a+");
    if (!f || fseek(f, 0, SEEK_SET) || fputs("end", f) || ftell(f) != 13 || fclose(f)) return 48;
    f = fopen(path, "rb");
    if (!f || !fgets(buf, sizeof buf, f) || strcmp(buf, "CFOS!0017\n") ||
        !fgets(buf, sizeof buf, f) || strcmp(buf, "end") || !feof(f)) return 49;
    if (fputc(0, f) != EOF || !ferror(f) || errno != EBADF) return 50;
    clearerr(f);
    if (ferror(f) || feof(f) || fread(buf, SIZE_MAX, 2, f) || errno != ERANGE ||
        fclose(f) || remove(path)) return 51;
    if (fopen(path, "r++") || errno != EINVAL) return 52;
    return 0;
}

static int check_pipe(void) {
    int fd[2], number;
    if (fdopen(999, "r") || errno != EBADF || pipe(fd)) return 71;
    FILE *reader = fdopen(fd[0], "r"), *writer = fdopen(fd[1], "w");
    if (!reader || !writer || fileno(reader) != fd[0]) return 72;
    char buf[5];
    if (setvbuf(writer, buf, _IOLBF, sizeof buf) || fputs("42!\n", writer)) return 73;
    if (fscanf(reader, "%d", &number) != 1 || number != 42 ||
        fgetc(reader) != '!' || fgetc(reader) != '\n') return 74;
    if (fclose(writer) || fgetc(reader) != EOF || !feof(reader) || ferror(reader) ||
        fclose(reader)) return 75;
    if (pipe(fd) || close(fd[0])) return 76;
    writer = fdopen(fd[1], "w");
    if (!writer || fputs("x", writer) || fflush(writer) != EOF || !ferror(writer) ||
        fclose(writer) != EOF) return 77;
    return 0;
}

static int check_heap(void) {
    void *first = malloc(16), *middle = malloc(64), *last = malloc(16);
    if (!first || !middle || !last) return 31;
    free(middle);
    void *reused = malloc(64);
    if (reused != middle) return 32;
    free(first); free(reused); free(last);
    errno = 0;
    if (calloc(SIZE_MAX, 2) || errno != ENOMEM) return 33;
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

static FILE *record;
static void first(void) { fputs("first", record); }
static void second(void) { fputs("second", record); }

int main(int argc, char **argv) {
    if (argc != 1 || !argv || !argv[0] || argv[1]) return 100;
#ifdef __CFOS__
    if (strcmp(argv[0], "/sd0p1/libc.c") && strcmp(argv[0], "/tmp/libc.elf")) return 101;
    if (strlen(__DATE__) != 11 || !isalpha(__DATE__[0]) || __DATE__[7] != '2' ||
        strlen(__TIME__) != 8 || !isdigit(__TIME__[0]) || __TIME__[2] != ':') return 103;
#else
    if (strcmp(argv[0], "/sd1p1/libtest.elf")) return 101;
#endif
    assert(LONG_MAX == INT64_MAX);
    int error = check_strings();
    if (!error) error = check_utilities();
    if (!error) error = check_format();
    if (!error) error = check_heap();
    if (!error) error = check_streams("/tmp/io.dat");
    if (!error) error = check_streams(DATA "/io.dat");
    if (!error) error = check_context();
    if (!error) error = check_pipe();
    if (error) {
        printf("libc-test failed: %d\n", error);
        return error;
    }
    (void)cfos_gettime_ms();
    printf("libc-test: strings, numbers, heap, streams, directories, environment, UTC OK (pid %d, %s)\n",
           getpid(), argv[0]);
    record = fopen("/tmp/at-exit", "w");
    if (!record || atexit(first) || atexit(second)) return 102;
    return 0;
}
