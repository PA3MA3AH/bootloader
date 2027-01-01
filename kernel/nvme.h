#ifndef CFOS_NVME_H
#define CFOS_NVME_H
#include <stdint.h>
int nvme_init(void);
uint64_t nvme_interrupts(void);
#endif
