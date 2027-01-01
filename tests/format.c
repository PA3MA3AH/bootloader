/* Compare the freestanding formatter with the host's C locale under sanitizers. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <stdarg.h>
#include <unistd.h>

static int reference(char *buf, size_t cap, const char *fmt, int prec, double v) {
    return snprintf(buf, cap, fmt, prec, v);
}
#define vsnprintf cf_vsnprintf
#define snprintf cf_snprintf
#define vsprintf cf_vsprintf
#define sprintf cf_sprintf
#define printf cf_printf
#define vprintf cf_vprintf
#define fprintf cf_fprintf
#define vfprintf cf_vfprintf
#define puts cf_puts
#define putchar cf_putchar
#include "../user/lib/stdio.c"

int main(void) {
    const char *formats[] = {"%+020.*f", "%#.*e", "%.*g", "%#.*G", "%-30.*E"};
    uint64_t bits = 1;
    for (unsigned i = 0; i < 2000; ++i) {
        double d;
        memcpy(&d, &bits, sizeof d);
        unsigned precision = i < 10 ? 1074 : i % 23;
        size_t cap = i % 2 ? i % 19 + 1 : 1500;
        char a[1500], b[1500];
        for (unsigned j = 0; j < sizeof formats/sizeof *formats; ++j) {
            int na = reference(a, cap, formats[j], precision, d);
            int nb = snprintf(b, cap, formats[j], precision, d);
            if (na != nb || strcmp(a, b)) {
                dprintf(2, "%s %a prec=%u: expected %s (%d), got %s (%d)\n",
                        formats[j], d, precision, a, na, b, nb);
                return 1;
            }
        }
        bits = bits * 6364136223846793005ULL + 1;
    }
    dprintf(1, "PASS: 10000 binary64 formatting comparisons with host libc\n");
    return 0;
}
