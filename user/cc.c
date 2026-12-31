#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include "../kernel/tcc/libtcc.h"
#include "../kernel/tcc/math/rename.h"

extern long long tcc_strtoll(const char *, char **, int);
extern double tcc_strtod(const char *, char **);
extern void tcc_qsort(void *, size_t, size_t, int (*)(const void *, const void *));

static TCCState *g_tcc = NULL;

void *cfos_run_alloc(size_t size) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

void cfos_run_free(void *ptr, size_t size) { munmap(ptr, size); }

int mprotect(void *ptr, size_t len, int prot) {
    if (prot != (PROT_READ | 4)) return -1;
    return __cfos_syscall(SYS_SEAL_RX, (uintptr_t)ptr, len, 0, 0, 0, 0);
}

static void tcc_error_cb(void *opaque, const char *msg) {
    (void)opaque;
    write(2, msg, strlen(msg));
    write(2, "\n", 1);
}

/* --------------------------------------------------------------------------
 * Bind only user-space functions.
 * -------------------------------------------------------------------------- */

static void tcc_bind_symbols(TCCState *s) {
#define BIND(fn) tcc_add_symbol(s, #fn, fn)
    BIND(printf); BIND(snprintf); BIND(putchar); BIND(puts);
    BIND(malloc); BIND(free); BIND(realloc); BIND(calloc);
    BIND(memcmp); BIND(memset); BIND(memcpy); BIND(memmove);
    BIND(strcmp); BIND(strncmp); BIND(strlen); BIND(strcpy); BIND(strncpy);
    BIND(strstr); BIND(strchr); BIND(strrchr); BIND(atoi); BIND(strtol);
    BIND(read); BIND(write); BIND(open); BIND(close); BIND(getpid);
#undef BIND
    tcc_add_symbol(s, "strtoll", tcc_strtoll);
    tcc_add_symbol(s, "strtod", tcc_strtod);
    tcc_add_symbol(s, "qsort", tcc_qsort);

    /* Match <math.h> in the in-memory include directory. */
    tcc_add_symbol(s, "fabs", fabs);
    tcc_add_symbol(s, "fmod", fmod);
    tcc_add_symbol(s, "floor", floor);
    tcc_add_symbol(s, "ceil", ceil);
    tcc_add_symbol(s, "sqrt", sqrt);
    tcc_add_symbol(s, "pow", pow);
    tcc_add_symbol(s, "log", log);
    tcc_add_symbol(s, "log10", log10);
    tcc_add_symbol(s, "exp", exp);
    tcc_add_symbol(s, "expm1", expm1);
    tcc_add_symbol(s, "sin", sin);
    tcc_add_symbol(s, "cos", cos);
    tcc_add_symbol(s, "tan", tan);
    tcc_add_symbol(s, "asin", asin);
    tcc_add_symbol(s, "acos", acos);
    tcc_add_symbol(s, "atan", atan);
    tcc_add_symbol(s, "atan2", atan2);
    tcc_add_symbol(s, "sinh", sinh);
    tcc_add_symbol(s, "cosh", cosh);
    tcc_add_symbol(s, "tanh", tanh);
    tcc_add_symbol(s, "isnan", isnan);
    tcc_add_symbol(s, "isinf", isinf);
}

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

static int init(void) {
    tcc_set_realloc(realloc);
    g_tcc = tcc_new();
    if (!g_tcc) return -1;

    tcc_set_error_func(g_tcc, NULL, tcc_error_cb);
    if (tcc_set_options(g_tcc, "-nostdlib -nostdinc") < 0 ||
        tcc_add_sysinclude_path(g_tcc, "/cfos") < 0 ||
        tcc_set_output_type(g_tcc, TCC_OUTPUT_MEMORY) < 0) {
        tcc_delete(g_tcc);
        g_tcc = NULL;
        return -1;
    }

    /* tcc_predefs and tccdefs_.h already supply the ABI and __INT64_TYPE__. */
    tcc_define_symbol(g_tcc, "__INTMAX_TYPE__", "long");
    tcc_define_symbol(g_tcc, "__UINTMAX_TYPE__", "unsigned long");
    tcc_define_symbol(g_tcc, "__UINT64_TYPE__", "unsigned long");
    tcc_define_symbol(g_tcc, "__INT32_TYPE__", "int");
    tcc_define_symbol(g_tcc, "__UINT32_TYPE__", "unsigned int");
    tcc_define_symbol(g_tcc, "__INT16_TYPE__", "short");
    tcc_define_symbol(g_tcc, "__UINT16_TYPE__", "unsigned short");
    tcc_define_symbol(g_tcc, "__INT8_TYPE__", "signed char");
    tcc_define_symbol(g_tcc, "__UINT8_TYPE__", "unsigned char");

    tcc_bind_symbols(g_tcc);

    return 0;
}

static int read_text(const char *path, char **data, size_t limit) {
    struct stat st;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int ok = !fstat(fd, &st) && st.st_type == CFOS_TYPE_FILE && st.st_size <= limit;
    char *buf = ok ? malloc(st.st_size + 1) : NULL;
    ok = buf && read(fd, buf, st.st_size) == (ssize_t)st.st_size;
    close(fd);
    if (!ok) { free(buf); return -1; }
    buf[st.st_size] = 0;
    *data = buf;
    return st.st_size;
}

int cfos_read_header(const char *path, char **data) {
    return read_text(path, data, 65536);
}
void cfos_release_header(char *data) { free(data); }

int main(int argc, char **argv, char **envp) {
    if (argc < 2) { puts("usage: cc FILE.c [args...]"); return 2; }
    /* Accept the existing F5 syntax in sh as well. */
    char joined[CFOS_PATH_MAX];
    const char *part = argv[1] + (argv[1][0] == '/');
    if (argc >= 3 && !strncmp(part, "sd", 2) && !strchr(part, '/')) {
        struct stat st;
        int n = snprintf(joined, sizeof(joined), "/%s", part);
        if (n > 0 && (size_t)n < sizeof(joined) && !stat(joined, &st) &&
            st.st_type == CFOS_TYPE_DIR) {
            n = snprintf(joined, sizeof(joined), "/%s/%s", part, argv[2] + (argv[2][0] == '/'));
            if (n < 0 || (size_t)n >= sizeof(joined)) return 2;
            ++argv;
            --argc;
            argv[1] = joined;
        }
    }
    char *source;
    if (read_text(argv[1], &source, 1U << 20) <= 0) {
        printf("cc: cannot read %s (empty or over 1 MiB?)\n", argv[1]);
        return 1;
    }
    char *dir = strdup(argv[1]);
    if (!dir || init()) return 1;
    char *slash = strrchr(dir, '/');
    if (slash) slash[slash == dir] = 0;
    if (tcc_add_include_path(g_tcc, slash ? dir : ".") < 0 ||
        tcc_compile_string(g_tcc, source) || tcc_relocate(g_tcc)) return 1;
    free(dir);
    free(source);
    int (*entry)(int, char **, char **) = tcc_get_symbol(g_tcc, "main");
    if (!entry) entry = tcc_get_symbol(g_tcc, "kernel_entry");
    if (!entry) { puts("cc: missing main"); return 1; }
    int result = entry(argc - 1, argv + 1, envp);
    tcc_delete(g_tcc);
    return result;
}
