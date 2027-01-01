#ifndef CFOS_SPACE_H
#define CFOS_SPACE_H

#include "vmm.h"

/* One private PML4 slot, above the kernel's low identity mappings. */
#define USER_BASE (255ULL << 39)
#define USER_END  (256ULL << 39)
#define USER_PAGE 4096ULL
#define USER_HEAP_BASE (USER_BASE + (1ULL << 30))
#define USER_HEAP_END (USER_HEAP_BASE + (64ULL << 20))
#define USER_MAP_BASE (USER_BASE + (2ULL << 30))
#define USER_MAP_END (USER_MAP_BASE + (64ULL << 20))
#define USER_RX 0ULL
#define USER_RO VMM_NO_EXEC
#define USER_RW (VMM_WRITE | VMM_NO_EXEC)
#define USER_STACK_TOP (USER_END - USER_PAGE)
#define USER_STACK_LOW (USER_STACK_TOP - 16 * USER_PAGE)
#define USER_STACK_GUARD (USER_STACK_LOW - USER_PAGE)
#define USER_STACK_LIMIT (USER_STACK_TOP - (1ULL << 20))

typedef struct address_space address_space_t;
int space_grow_stack(address_space_t *s, uint64_t address, uint64_t rsp);
address_space_t *space_create(void);
/* Private page tables with shared frames. Bit 9 marks logically writable pages. */
#define USER_COW (1ULL << 9)
#define USER_SHARED (1ULL << 10)
address_space_t *space_clone(address_space_t *space);
int space_cow(const address_space_t *space, uint64_t va);
uint64_t space_root(const address_space_t *space);
int space_destroy(address_space_t *space);
int space_map(address_space_t *space, uint64_t va, uint64_t flags);
int space_unmap(address_space_t *space, uint64_t va);
int space_seal_rx(address_space_t *space, uint64_t start, uint64_t size);
int space_seal_ro(address_space_t *space, uint64_t start, uint64_t size);
int space_stack(address_space_t *space);
int space_resize_heap(address_space_t *space, uint64_t old, uint64_t target);
/* Kernel alias of an owned page, including the offset within the page. */
void *space_alias(const address_space_t *space, uint64_t va, uint64_t *flags);

#endif
