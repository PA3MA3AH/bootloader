/* Compiler-specific x86-64 LP64 headers. In both modes the public CFOS
 * headers come from /cfos/include in the embedded SDK. */
extern const char cfos_math_header[];
static const char *runtime_header(const char *path)
{
    static const struct { const char *path, *source; } headers[] = {
        {"/cfos/math.h", cfos_math_header},
        {"/cfos/stdarg.h",
         "#ifndef CF_STDARG\n#define CF_STDARG\ntypedef __builtin_va_list va_list;\n"
         "#define va_start __builtin_va_start\n#define va_arg __builtin_va_arg\n"
         "#define va_end __builtin_va_end\n#define va_copy __builtin_va_copy\n#endif\n"},
        {"/cfos/stddef.h",
         "#ifndef CF_STDDEF\n#define CF_STDDEF\n"
         "typedef unsigned long size_t; typedef long ptrdiff_t;\n"
         "#define NULL ((void *)0)\n"
         "#define offsetof(T,m) ((size_t)&((T *)0)->m)\n#endif\n"},
        {"/cfos/stdint.h",
         "#ifndef CF_STDINT\n#define CF_STDINT\n"
         "typedef signed char int8_t; typedef unsigned char uint8_t;\n"
         "typedef short int16_t; typedef unsigned short uint16_t;\n"
         "typedef int int32_t; typedef unsigned int uint32_t;\n"
         "typedef long int64_t, intptr_t; typedef unsigned long uint64_t, uintptr_t;\n"
         "typedef long intmax_t; typedef unsigned long uintmax_t;\n"
         "#define INT8_MAX 127\n#define INT16_MAX 32767\n#define INT32_MAX 2147483647\n"
         "#define INT64_MAX 9223372036854775807L\n#define INT8_MIN (-127-1)\n"
         "#define INT16_MIN (-32767-1)\n#define INT32_MIN (-INT32_MAX-1)\n"
         "#define INT64_MIN (-INT64_MAX-1L)\n#define INTPTR_MAX INT64_MAX\n"
         "#define INTPTR_MIN INT64_MIN\n#define UINTPTR_MAX UINT64_MAX\n"
         "#define INTMAX_MAX INT64_MAX\n#define UINTMAX_MAX UINT64_MAX\n#define INTMAX_MIN INT64_MIN\n"
         "#define INT64_C(x) x##L\n#define UINT64_C(x) x##UL\n#define UINT32_C(x) x##U\n"
         "#define UINT8_MAX 255\n#define UINT16_MAX 65535\n#define UINT32_MAX 4294967295U\n"
         "#define UINT64_MAX 18446744073709551615UL\n#define SIZE_MAX UINT64_MAX\n#endif\n"},
        {"/cfos/stdbool.h",
         "#ifndef CF_BOOL\n#define CF_BOOL\n#define bool _Bool\n#define true 1\n#define false 0\n#endif\n"},
        {"/cfos/limits.h",
         "#ifndef CF_LIMITS\n#define CF_LIMITS\n#include <stdint.h>\n"
         "#define CHAR_BIT 8\n#define CHAR_MIN INT8_MIN\n#define CHAR_MAX INT8_MAX\n"
         "#define SCHAR_MIN INT8_MIN\n#define SCHAR_MAX INT8_MAX\n#define UCHAR_MAX UINT8_MAX\n"
         "#define SHRT_MIN INT16_MIN\n#define SHRT_MAX INT16_MAX\n#define USHRT_MAX UINT16_MAX\n"
         "#define INT_MIN INT32_MIN\n#define INT_MAX INT32_MAX\n#define UINT_MAX UINT32_MAX\n"
         "#define LONG_MIN INT64_MIN\n#define LONG_MAX INT64_MAX\n#define ULONG_MAX UINT64_MAX\n"
         "#define LLONG_MIN (-LLONG_MAX-1LL)\n#define LLONG_MAX 9223372036854775807LL\n"
         "#define ULLONG_MAX 18446744073709551615ULL\n#endif\n"},
    };
    for (unsigned i = 0; i < sizeof(headers)/sizeof(*headers); ++i)
        if (!strcmp(path, headers[i].path)) return headers[i].source;
    return NULL;
}
