/* Exercise TinyCC's include path, literal parser, linker and generated code. */
#include "../kernel/console.h"
#include "../kernel/io.h"
#include "../kernel/kheap.h"

#include "../kernel/process.h"
#include "../kernel/vfs.h"
#include "../kernel/pmm.h"
extern void __real_syscall_init(void);

static void print(const char *s) {
    while (*s) outb(0xe9, *s++);
}

static _Noreturn void finish(const char *msg, uint8_t status) {
    print(msg);
    outb(0xf4, status);
    for (;;) __asm__ volatile ("cli; hlt");
}
#define CHECK(expr) do { if (!(expr)) finish("FAIL: " #expr "\n", 17); } while (0)

static const char program[] =
    "#include <math.h>\n"
    "#include <math.h>\n"
    "int main(void) {\n"
    "  if (sqrt(16) != 4 || pow(2, 8) != 256 || pow(-2, 3) != -8) return 1;\n"
    "  if (floor(-2.1) != -3 || ceil(-2.1) != -2 || fmod(-5.5, 2) != -1.5) return 2;\n"
    "  if (fabs(sin(M_PI_2)-1) > 1e-14 || cos(0) != 1 || fabs(tan(M_PI_4)-1) > 1e-14) return 3;\n"
    "  if (asin(1) != M_PI_2 || acos(-1) != M_PI || atan(1) != M_PI_4) return 4;\n"
    "  if (atan2(-1, 0) != -M_PI_2 || atan2(0, -1) != M_PI) return 5;\n"
    "  if (fabs(log(exp(2))-2) > 1e-14 || log10(1000) != 3 || expm1(0) != 0) return 6;\n"
    "  if (fabs(tanh(1) - sinh(1)/cosh(1)) > 1e-14 || cosh(0) != 1) return 7;\n"
    "  if (!isnan(sqrt(-1)) || !isinf(log(0)) || !isnan(NAN) || !isinf(INFINITY)) return 8;\n"
    "  if (1e-3 != 0.001 || 1.25e+2 != 125 || 0x1.8p+2 != 6 || 2.5e-1f != 0.25) return 9;\n"
    "  if (pow(2,-1074) != 5e-324 || 5e-324 == 0) return 10;\n"
    "  return 0;\n"
    "}\n";

/* Check the x86-64 immediate-width decisions on both sides of INT32_MIN/MAX.
 * A volatile operand keeps the compiler from folding the expressions. */
static const char integer_program[] =
    "static int a = 17, b = 23;\n"
    "static int *refs[3] = { [2] = &a, [0] = &b, [2] = &b };\n"
    "int main(void) {\n"
    "  volatile long long x = 1;\n"
    "  struct { signed int s:5; unsigned int u:7; } bits = { -9, 97 };\n"
    "  if (x + 2147483647LL != 2147483648LL) return 1;\n"
    "  if (x + 2147483648LL != 2147483649LL) return 2;\n"
    "  if (x + -2147483648LL != -2147483647LL) return 3;\n"
    "  if (x + -2147483649LL != -2147483648LL) return 4;\n"
    "  if ((x | -1LL) != -1LL || (x & -1LL) != 1) return 5;\n"
    "  if ((x | 0xffffffffLL) != 4294967295LL) return 6;\n"
    "  if (bits.s != -9 || bits.u != 97) return 7;\n"
    "  if (refs[0] != &b || refs[1] || refs[2] != &b) return 8;\n"
    "  __asm__ volatile (\"addq $-128, %0; addq $128, %0\" : \"+r\" (x));\n"
    "  return x != 1 ? 9 : 0;\n"
    "}\n";

static void check_program(const char *source, const char *name, unsigned expected) {
    const char *argv[] = {"/cc.elf", "/tmp/test.c", NULL};
    int fd = vfs_open(argv[1], VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    unsigned n = 0;
    while (source[n]) ++n;
    CHECK(fd >= 0 && vfs_write(fd, source, n) == n && vfs_close(fd));
    uint64_t pages = pmm_free_pages();
    if (source == program) {
        const char *args[] = {argv[0], argv[1], "-lm", "-o", "/tmp/math.elf", NULL};
        unsigned code, cc = process_spawn_argv(args[0], args, 5);
        CHECK(cc && process_wait(cc, &code) && !code);
        unsigned exe = process_spawn(args[4]);
        CHECK(exe && process_wait(exe, &code) && !code);
        CHECK(vfs_unlink(args[4]) && pmm_free_pages() == pages);
    }
    unsigned pid = process_spawn_argv(argv[0], argv, 2), result;
    CHECK(pid && process_wait(pid, &result));
    CHECK(pmm_free_pages() == pages && vfs_unlink(argv[1]));
    if (result != expected) {
        print("FAIL: ");
        print(name);
        print(" case ");
        outb(0xe9, '0' + result / 100);
        outb(0xe9, '0' + result / 10 % 10);
        outb(0xe9, '0' + result % 10);
        finish("\n", 17);
    }
}

void __wrap_syscall_init(void) {
    __real_syscall_init();
    KHEAP_STATS before, after;
    kheap_get_stats(&before);
    check_program(program, "math", 0);
    check_program("#include <stdio.h>\n#include <stdio.h>\n#include <string.h>\n"
                  "#include <stdint.h>\n#include <stdlib.h>\n#include <stdbool.h>\n"
                  "int main(void){ char *s = malloc(16); uint32_t n=42; bool ok=true;\n"
                  "if (!s) return 1; snprintf(s,16,\"%s%d\",\"Hi\",n);\n"
                  "ok = !strcmp(s,\"Hi42\") && printf(\"%s %d\",s,-2)==7;\n"
                  "puts(s); putchar('!'); free(s); return !ok; }", "standard headers", 0);
    check_program(integer_program, "integer", 0);
    check_program("#include <math.h>\nint main(void) { return sqrt(; }", "invalid", 1);
    check_program("#include <math.h>\nint kernel_entry(void) { return sqrt(81); }", "retry", 9);
    check_program("int main(){unsigned short cs; __asm__ volatile(\"mov %%cs,%0\":\"=r\"(cs));"
                  "return cs&3;}", "privilege", 3);
    check_program("int main(){*(volatile char *)main=0; return 0;}", "RX", 142);
    kheap_get_stats(&after);
    CHECK(before.used_bytes == after.used_bytes && before.free_bytes == after.free_bytes);
    finish("PASS: TinyCC <math.h>, 22 functions, literals, signed immediates, bitfields, "
           "relocations, inline asm, error recovery, recompile and heap\n", 16);
}
