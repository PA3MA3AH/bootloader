#ifndef CFOS_MMAN_H
#define CFOS_MMAN_H
#include <unistd.h>
#define PROT_READ CF_PROT_READ
#define PROT_WRITE CF_PROT_WRITE
#define MAP_PRIVATE CF_MAP_PRIVATE
#define MAP_SHARED CF_MAP_SHARED
#define MAP_ANONYMOUS CF_MAP_ANONYMOUS
#define MAP_FAILED ((void *)-1)
void *mmap(void *addr, size_t size, int prot, int flags, int fd, off_t offset);
int munmap(void *addr, size_t size);
#endif
