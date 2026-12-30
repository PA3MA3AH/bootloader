/* Compare the freestanding kernel objects with the host's libm. */
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int tcc_errno;
extern int tcc_math_isnan(double), tcc_math_isinf(double);
extern long double tcc_scan_float(const char *, char **, int);

#define UNARY(X) X(fabs) X(floor) X(ceil) X(sqrt) X(log) X(log10) X(exp) X(expm1) \
                 X(sin) X(cos) X(tan) X(asin) X(acos) X(atan) X(sinh) X(cosh) X(tanh)
#define BINARY(X) X(fmod) X(pow) X(atan2)
#define DECL1(name) extern double tcc_math_##name(double);
#define DECL2(name) extern double tcc_math_##name(double, double);
UNARY(DECL1)
BINARY(DECL2)

static unsigned checks, max_ulp;

static void compare(const char *name, double x, double y, double actual, double ref,
                    unsigned tolerance) {
    ++checks;
    if (isnan(ref) && isnan(actual)) return;
    if (ref == actual && signbit(ref) == signbit(actual)) return;
    /* ULP distance is monotone for finite values of the same sign. */
    if (isfinite(ref) && isfinite(actual) && ref && actual &&
        signbit(ref) == signbit(actual)) {
        union { double d; uint64_t bits; } a = {actual}, b = {ref};
        uint64_t diff = a.bits > b.bits ? a.bits - b.bits : b.bits - a.bits;
        if (diff <= tolerance) {
            if (diff > max_ulp) max_ulp = diff;
            return;
        }
    }
    fprintf(stderr, "%s(%a, %a): got %a, expected %a\n", name, x, y, actual, ref);
    exit(1);
}

static void check_pair(double x, double y) {
#define CHECK1(name) compare(#name, x, 0, tcc_math_##name(x), name(x), \
                             (name == fabs || name == floor || name == ceil || name == sqrt) ? 0 : 3);
#define CHECK2(name) compare(#name, x, y, tcc_math_##name(x,y), name(x,y), name == fmod ? 0 : 3);
    UNARY(CHECK1)
    BINARY(CHECK2)
    compare("isnan", x, 0, !!tcc_math_isnan(x), !!isnan(x), 0);
    compare("isinf", x, 0, !!tcc_math_isinf(x), !!isinf(x), 0);
}

static void check_literal(const char *s) {
    for (int prec = 0; prec <= 2; ++prec) {
        char *end, *ref_end;
        long double actual = tcc_scan_float(s, &end, prec);
        long double ref;
        if (prec == 0) actual = (float)actual, ref = strtof(s, &ref_end);
        else if (prec == 1) actual = (double)actual, ref = strtod(s, &ref_end);
        else ref = strtold(s, &ref_end);
        ++checks;
        if (end == ref_end && ((isnan(actual) && isnan(ref)) ||
            (actual == ref && signbit(actual) == signbit(ref)))) continue;
        fprintf(stderr, "prec=%d '%s': %La at %td, expected %La at %td\n",
                prec, s, actual, end-s, ref, ref_end-s);
        exit(1);
    }
}

static double random_double(void) {
    static uint64_t state = 0x123456789abcdef0ULL;
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    union { uint64_t bits; double d; } u = {state};
    return u.d;
}

int main(void) {
    const double edges[] = {
        0., -0., 1., -1., 0.5, -0.5, -1.25, 2., 3., -3., 1.5, 0x1p52, -0x1p64,
        DBL_MIN, -DBL_MIN, DBL_TRUE_MIN, -DBL_TRUE_MIN, DBL_MAX, -DBL_MAX,
        0x1.fffffffffffffp-1, 0x1.0000000000001p0, 0x1.921fb54442d18p0,
        709., 710., -745., -746., 1e100, -1e300, INFINITY, -INFINITY, NAN
    };
    const char *tokens[] = {
        "", "  +", ".5e-2x", "1e+", "1e-3", "-0.0", "0x1.8p+2", "0x.1p-10!",
        "5e-324", "-1e-9000", "1e9999", "1.7976931348623157e308", "1.2e-4300",
        "1.0000000000000000001", "3.1415926535897932384626433832795",
        "nan", "-infinity", "inf!", "nan(payload)", "0x1p-1074"
    };
    for (size_t i = 0; i < sizeof tokens / sizeof *tokens; ++i) check_literal(tokens[i]);
    for (size_t i = 0; i < sizeof edges / sizeof *edges; ++i)
        for (size_t j = 0; j < sizeof edges / sizeof *edges; ++j)
            check_pair(edges[i], edges[j]);
    for (int i = -5000; i <= 5000; ++i) {
        check_pair(i / 5000., i / 37.);
        check_pair(i / 6., i / 199.);
        double x = random_double();
        check_pair(x, random_double());
    }
    printf("PASS: %u math and parsing checks; max difference from libm: %u ULP\n",
           checks, max_ulp);
    return 0;
}
