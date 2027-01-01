#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include "../kernel/tcc/libtcc.h"
#include "../kernel/tcc/math/rename.h"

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

static void tcc_bind_math(TCCState *s) {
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

/* libtcc expects allocations to succeed, including during linking when no
 * compiler longjmp target is active. Fail this process before saving output. */
static void *compiler_realloc(void *old, size_t size) {
    if (!size) { free(old); return NULL; }
    void *p = realloc(old, size);
    if (!p) {
        tcc_error_cb(NULL, "cc: out of memory");
        _exit(1);
    }
    return p;
}

static int init(int mode) {
    tcc_set_realloc(compiler_realloc);
    g_tcc = tcc_new();
    if (!g_tcc) return -1;

    tcc_set_error_func(g_tcc, NULL, tcc_error_cb);
    if (tcc_set_options(g_tcc, "-nostdlib -nostdinc -Wl,-nostdlib -fno-asynchronous-unwind-tables") < 0 ||
        (mode == TCC_OUTPUT_EXE &&
         tcc_set_options(g_tcc, "-static -Wl,-Ttext=0x7f8000200000") < 0) ||
        tcc_add_sysinclude_path(g_tcc, "/cfos/include") < 0 ||
        tcc_add_sysinclude_path(g_tcc, "/cfos") < 0 ||
        tcc_set_output_type(g_tcc, mode) < 0) {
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

    tcc_define_symbol(g_tcc, "__CFOS__", "1");
    if (mode == TCC_OUTPUT_MEMORY) tcc_bind_math(g_tcc);

    return 0;
}

static int run(int argc, char **argv, char **envp) {
    if (!argc) return 2;
    if (init(TCC_OUTPUT_MEMORY) || tcc_add_file(g_tcc, argv[0]) ||
        tcc_add_file(g_tcc, "/cfos/lib/libc.a") || tcc_relocate(g_tcc))
        return 1;
    int (*entry)(int, char **, char **) = tcc_get_symbol(g_tcc, "main");
    if (!entry) entry = tcc_get_symbol(g_tcc, "kernel_entry");
    if (!entry) { puts("cc: missing main"); return 1; }
    /* No crt0 in memory mode. Initialise the linked copy of libc and run
     * its exit handlers while the relocated code and buffers are still live. */
    char ***env = tcc_get_symbol(g_tcc, "environ");
    void (*finish)(void) = tcc_get_symbol(g_tcc, "__cfos_finish");
    if (env) *env = envp;
    int status = entry(argc, argv, envp);
    if (finish) finish();
    return status;
}

static int usage(void) {
    puts("usage: cc [-run] FILE.c [args...]\n"
         "       cc -shared FILE.c -o FILE.so\n"
         "       cc -kernel LIST -o KERNEL.ELF\n"
         "       cc -c FILE.c [-I dir] [-o FILE.o]\n"
         "       cc FILE.c|FILE.o ... [-I dir] [-L dir] [-lname] -o FILE.elf");
    return 2;
}

/* Freestanding link, no user startup or libc. One input path per line
 * avoids expanding the kernel's process argument limit. */
static int build_kernel(const char *manifest, const char *output) {
    if (init(TCC_OUTPUT_EXE) ||
        tcc_set_options(g_tcc, "-Wl,-Ttext=0x1800000,-e=kernel_main") < 0) return 1;
    FILE *list = fopen(manifest, "r");
    if (!list) { perror(manifest); return 1; }
    char file[CFOS_PATH_MAX];
    int files = 0, ok = 1;
    while (fgets(file, sizeof file, list)) {
        size_t n = strcspn(file, "\r\n");
        if (!file[n] && !feof(list)) { ok = 0; break; }
        file[n] = 0;
        if (!n || file[0] == '#') continue;
        if (!strncmp(file,"-I",2) && n > 2) {
            if (tcc_add_include_path(g_tcc,file+2) < 0) { ok = 0; break; }
            continue;
        }
        const char *ext = strrchr(file, '.');
        if (++files > 256 || !ext || (strcmp(ext, ".c") && strcmp(ext, ".o")) ||
            tcc_add_file(g_tcc, file)) {
            fprintf(stderr, "cc: cannot build %s\n", file);
            ok = 0;
            break;
        }
    }
    if (ferror(list)) ok = 0;
    if (fclose(list) || !files || !ok) return 1;
    return tcc_output_file(g_tcc, output) != 0;
}

static int build(int argc, char **argv) {
    struct option { char kind; const char *value; } opts[16];
    int count = 0, files = 0, object = 0, libs = 0, shared = 0;
    const char *out = NULL, *src = NULL;
    char derived[CFOS_PATH_MAX];
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!strcmp(arg, "-c")) { object = 1; continue; }
        if (!strcmp(arg, "-shared")) { shared = 1; continue; }
        char kind = 0;
        if (arg[0] == '-') {
            kind = arg[1];
            if (!kind || !strchr("oILl", kind)) return usage();
            arg += 2;
            if (!*arg && ++i < argc) arg = argv[i];
            if (!*arg || *arg == '-') return usage();
            if (kind == 'o') {
                if (out) return usage();
                out = arg;
                continue;
            }
            if (kind == 'l') ++libs;
        } else {
            ++files;
            src = arg;
        }
        if (count == 16) return usage();
        opts[count++] = (struct option){kind, arg};
    }
    if (!files || (object && (files != 1 || libs)) || (shared && (object || libs))) return usage();
    if (object) {
        const char *ext = strrchr(src, '.');
        if (!ext || (strcmp(ext, ".c") && strcmp(ext, ".C"))) return usage();
        if (!out) {
            const char *base = strrchr(src, '/');
            base = base ? base + 1 : src;
            if (strlen(base) >= sizeof derived) return usage();
            strcpy(derived, base);
            derived[strlen(base)-1] = 'o';
            out = derived;
        }
    }
    if (!out) out = shared ? "a.so" : "a.elf";
    if (init(object ? TCC_OUTPUT_OBJ : shared ? TCC_OUTPUT_DLL : TCC_OUTPUT_EXE)) return 1;
    for (int i = 0; i < count; ++i) {
        if (opts[i].kind == 'I' && tcc_add_include_path(g_tcc, opts[i].value)) return 1;
        if (opts[i].kind == 'L' && tcc_add_library_path(g_tcc, opts[i].value)) return 1;
    }
    if (!object && !shared && (tcc_add_library_path(g_tcc, "/cfos/lib") ||
                    tcc_add_file(g_tcc, "/cfos/lib/crt0.o"))) return 1;
    for (int i = 0; i < count; ++i) {
        const char *arg = opts[i].value;
        if (!opts[i].kind && tcc_add_file(g_tcc, arg)) return 1;
        if (opts[i].kind == 'l' && tcc_add_library(g_tcc, arg)) return 1;
    }
    if (!object && !shared && tcc_add_file(g_tcc, "/cfos/lib/libc.a")) return 1;
    return tcc_output_file(g_tcc, out) != 0;
}

int main(int argc, char **argv, char **envp) {
    if (argc < 2) return usage();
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
    int result;
    if (!strcmp(argv[1], "-kernel"))
        result = argc == 5 && !strcmp(argv[3], "-o") ? build_kernel(argv[2], argv[4]) : usage();
    else if (!strcmp(argv[1], "-run")) result = run(argc - 2, argv + 2, envp);
    else {
        int compile = argv[1][0] == '-';
        for (int i = 2; i < argc; ++i)
            if (!strcmp(argv[i],"-shared") ||
                (argv[i][0] == '-' && argv[i][1] && strchr("coILl", argv[i][1]))) compile = 1;
        result = compile ? build(argc, argv) : run(argc - 1, argv + 1, envp);
    }
    if (g_tcc) tcc_delete(g_tcc);
    return result;
}
