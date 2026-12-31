#ifndef CFOS_STDLIB_H
#define CFOS_STDLIB_H

#include <stddef.h>
#include <unistd.h>

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1

void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);
long strtol(const char *s, char **end, int base);
int atoi(const char *s);
int abs(int value);
void exit(int status) __attribute__((noreturn));

#endif
