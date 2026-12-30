#ifndef CFOS_USER_H
#define CFOS_USER_H

#include <stdint.h>
#include <stddef.h>
#include <cfos_abi.h>

long __cfos_syscall(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3,
                    uint64_t a4, uint64_t a5, uint64_t a6);

#endif
