#ifndef CFOS_USERCOPY_H
#define CFOS_USERCOPY_H
#include "space.h"
#include <stddef.h>

int user_range(const address_space_t *s, uint64_t va, size_t n, int write);
int copy_from_user(const address_space_t *s, void *dst, uint64_t src, size_t n);
int copy_to_user(const address_space_t *s, uint64_t dst, const void *src, size_t n);
int copy_user_string(const address_space_t *s, char *dst, size_t capacity, uint64_t src);

#endif
