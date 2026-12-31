#ifndef CFOS_USERELF_H
#define CFOS_USERELF_H
#include "space.h"
#include <stddef.h>

/* Static x86-64 ET_EXEC. Caller owns the prepared space on success. */
address_space_t *elf_prepare(const void *image, size_t size, uint64_t *entry);
address_space_t *elf_load(const char *path, uint64_t *entry);
address_space_t *elf_load_exec(const char *path, uint64_t *entry, int *root_helper);

#endif
