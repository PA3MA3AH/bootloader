/* Declarations for programs compiled by cc.elf (x86-64 LP64).
 * Keep these in sync with tcc_bind_symbols, not the compiler's own libc. */
extern const char cfos_math_header[];
static const char *runtime_header(const char *path)
{
    static const struct { const char *path, *source; } headers[] = {
        {"/cfos/math.h", cfos_math_header},
        {"/cfos/stdarg.h",
         "#ifndef CF_STDARG\n#define CF_STDARG\ntypedef __builtin_va_list va_list;\n"
         "#define va_start __builtin_va_start\n#define va_arg __builtin_va_arg\n"
         "#define va_end __builtin_va_end\n#define va_copy __builtin_va_copy\n#endif\n"},
        {"/cfos/unistd.h",
         "#ifndef CF_UNISTD\n#define CF_UNISTD\n#include <stddef.h>\n"
         "typedef long ssize_t; int getpid(void); int close(int);\n"
         "ssize_t read(int,void *,size_t); ssize_t write(int,const void *,size_t);\n#endif\n"},
        {"/cfos/fcntl.h",
         "#ifndef CF_FCNTL\n#define CF_FCNTL\n#define O_RDONLY 1\n#define O_WRONLY 2\n"
         "#define O_RDWR 4\n#define O_CREAT 8\n#define O_APPEND 16\n#define O_TRUNC 32\n"
         "#define O_EXCL 64\nint open(const char *,int,...);\n#endif\n"},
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
         "#define UINT8_MAX 255\n#define UINT16_MAX 65535\n#define UINT32_MAX 4294967295U\n"
         "#define UINT64_MAX 18446744073709551615UL\n#define SIZE_MAX UINT64_MAX\n#endif\n"},
        {"/cfos/stdbool.h",
         "#ifndef CF_BOOL\n#define CF_BOOL\n#define bool _Bool\n#define true 1\n#define false 0\n#endif\n"},
        {"/cfos/stdio.h",
         "#ifndef CF_STDIO\n#define CF_STDIO\n#include <stddef.h>\n#define EOF (-1)\n"
         "int printf(const char *, ...); int puts(const char *); int putchar(int);\n"
         "int snprintf(char *, size_t, const char *, ...);\n#endif\n"},
        {"/cfos/stdlib.h",
         "#ifndef CF_STDLIB\n#define CF_STDLIB\n#include <stddef.h>\n"
         "#define EXIT_SUCCESS 0\n#define EXIT_FAILURE 1\n"
         "void *malloc(size_t); void *calloc(size_t,size_t); void free(void *); void *realloc(void *,size_t);\n"
         "int atoi(const char *); long strtol(const char *,char **,int);\n"
         "long long strtoll(const char *,char **,int); double strtod(const char *,char **);\n"
         "void qsort(void *,size_t,size_t,int (*)(const void *,const void *));\n#endif\n"},
        {"/cfos/string.h",
         "#ifndef CF_STRING\n#define CF_STRING\n#include <stddef.h>\n"
         "size_t strlen(const char *); int strcmp(const char *,const char *);\n"
         "int strncmp(const char *,const char *,size_t); char *strcpy(char *,const char *);\n"
         "char *strncpy(char *,const char *,size_t); char *strstr(const char *,const char *);\n"
         "char *strchr(const char *,int); char *strrchr(const char *,int);\n"
         "int memcmp(const void *,const void *,size_t); void *memset(void *,int,size_t);\n"
         "void *memcpy(void *,const void *,size_t); void *memmove(void *,const void *,size_t);\n#endif\n"},
    };
    for (unsigned i = 0; i < sizeof(headers)/sizeof(*headers); ++i)
        if (!strcmp(path, headers[i].path)) return headers[i].source;
    return NULL;
}
