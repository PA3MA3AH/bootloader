#ifndef CFOS_TCC_SYS_MMAN_H
#define CFOS_TCC_SYS_MMAN_H

#include <stddef.h>

#define PROT_READ  1
#define PROT_WRITE 2
#define PROT_EXEC  4

/* The existing tcc_libc.c stub does not change page permissions. */
int mprotect(void *addr, size_t len, int prot);

#endif
