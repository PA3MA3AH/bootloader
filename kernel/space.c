#include "space.h"
#include "pmm.h"
#include <stddef.h>

struct address_space { uint64_t root[512]; };
_Static_assert(sizeof(address_space_t) == PMM_PAGE_SIZE, "PML4 page");
static int clone_tree(address_space_t *dst, const address_space_t *src,
                      const uint64_t *table, unsigned level, uint64_t base);
#define PRIVATE_SLOT (USER_BASE >> 39)
#define ADDRESS 0x000ffffffffff000ULL
#define TABLE_FLAGS (VMM_PRESENT | VMM_WRITE | VMM_USER)

static void *new_page(void) {
    uint64_t *p = pmm_alloc_page();
    if (p) for (unsigned i = 0; i < 512; ++i) p[i] = 0;
    return p;
}

static uint64_t *page(uint64_t entry) {
    return (void *)(entry & ADDRESS);
}

static int active(const address_space_t *s) {
    uint64_t cr3;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    return (cr3 & ADDRESS) == (uintptr_t)s;
}

uint64_t space_root(const address_space_t *s) {
    return (uintptr_t)s;
}

address_space_t *space_create(void) {
    const uint64_t *kernel = (void *)vmm_kernel_root();
    if (!vmm_has_nx() || !kernel || kernel[PRIVATE_SLOT]) return NULL;
    address_space_t *s = new_page();
    if (s) for (unsigned i = 0; i < 512; ++i) s->root[i] = kernel[i] & ~VMM_USER;
    return s;
}

static int clone_tree(address_space_t *dst, const address_space_t *src,
                      const uint64_t *table, unsigned level, uint64_t base) {
    for (unsigned i = 0; i < 512; ++i) {
        uint64_t entry = table[i];
        if (!(entry & VMM_PRESENT)) continue;
        if (level == 1) {
            uint64_t va = base + (uint64_t)i * USER_PAGE;
            uint64_t flags;
            if (!space_alias(src, va, &flags)) return 0;
            uint64_t perm = (flags & VMM_WRITE) ? USER_RW :
                            (flags & VMM_NO_EXEC) ? USER_RO : USER_RX;
            if (!space_map(dst, va, perm)) return 0;
            const uint8_t *s = space_alias(src, va, NULL);
            uint8_t *d = space_alias(dst, va, NULL);
            if (!s || !d) return 0;
            for (unsigned n = 0; n < USER_PAGE; ++n) d[n] = s[n];
        } else {
            uint64_t step = 1ULL << (12 + 9 * (level - 1));
            if (!clone_tree(dst, src, page(entry), level - 1,
                            base + (uint64_t)i * step)) return 0;
        }
    }
    return 1;
}

address_space_t *space_clone(const address_space_t *src) {
    if (!src) return NULL;
    address_space_t *dst = space_create();
    if (!dst) return NULL;
    uint64_t entry = src->root[PRIVATE_SLOT];
    if (entry && !clone_tree(dst, src, page(entry), 3, USER_BASE)) {
        space_destroy(dst);
        return NULL;
    }
    return dst;
}

/* Only the private subtree is owned. Shared kernel mappings outlive us. */
static void free_tree(uint64_t *p, unsigned depth) {
    if (depth) for (unsigned i = 0; i < 512; ++i)
        if (p[i] & VMM_PRESENT) free_tree(page(p[i]), depth - 1);
    pmm_free_page(p);
}

int space_destroy(address_space_t *s) {
    if (!s || active(s)) return 0;
    if (s->root[PRIVATE_SLOT]) free_tree(page(s->root[PRIVATE_SLOT]), 3);
    pmm_free_page(s);
    return 1;
}

void *space_alias(const address_space_t *s, uint64_t va, uint64_t *flags) {
    if (!s || va < USER_BASE || va >= USER_END) return NULL;
    const uint64_t *table = s->root;
    for (unsigned shift = 39; ; shift -= 9) {
        uint64_t e = table[(va >> shift) & 511];
        if ((e & (VMM_PRESENT | VMM_USER)) != (VMM_PRESENT | VMM_USER)) return NULL;
        if (shift == 12) {
            if (flags) *flags = e & ~ADDRESS;
            return (void *)((e & ADDRESS) + (va & 4095));
        }
        table = page(e);
    }
}

/* Single owning task per space. On allocation failure remove only the
 * tables created by this call, preserving neighbouring mappings. */
static int update(address_space_t *s, uint64_t va, uint64_t flags, int add) {
    if (!s || va < USER_BASE || va >= USER_END || (va & 4095)) return 0;
    uint64_t *table = s->root, *links[3];
    unsigned level = 0, first = 3;
    for (; level < 3; ++level) {
        uint64_t *e = &table[(va >> (39 - 9 * level)) & 511];
        links[level] = e;
        if (!*e) {
            if (!add) return 0;
            void *child = new_page();
            if (!child) goto rollback;
            if (first == 3) first = level;
            *e = (uintptr_t)child | TABLE_FLAGS;
        }
        table = page(*e);
    }
    uint64_t *leaf = &table[(va >> 12) & 511];
    if (add) {
        if (*leaf) return 0;
        void *data = new_page();
        if (!data) goto rollback;
        *leaf = (uintptr_t)data | VMM_PRESENT | VMM_USER | flags;
    } else {
        if (!*leaf) return 0;
        void *old = page(*leaf);
        *leaf = 0;
        if (active(s)) __asm__ volatile ("invlpg (%0)" :: "r"(va) : "memory");
        pmm_free_page(old);
        while (level) {
            for (unsigned i = 0; i < 512; ++i) if (table[i]) return 1;
            *links[--level] = 0;
            pmm_free_page(table);
            if (level) table = page(*links[level-1]);
        }
    }
    return 1;
rollback:
    while (level > first) {
        uint64_t *link = links[--level];
        pmm_free_page(page(*link));
        *link = 0;
    }
    return 0;
}

int space_map(address_space_t *s, uint64_t va, uint64_t flags) {
    if (flags != USER_RX && flags != USER_RO && flags != USER_RW) return 0;
    return update(s, va, flags, 1);
}

int space_unmap(address_space_t *s, uint64_t va) {
    return update(s, va, 0, 0);
}

int space_stack(address_space_t *s) {
    if (space_alias(s, USER_STACK_GUARD, NULL) || space_alias(s, USER_STACK_TOP, NULL))
        return 0;
    for (uint64_t va = USER_STACK_LOW; va < USER_STACK_TOP; va += USER_PAGE) {
        if (space_map(s, va, USER_RW)) continue;
        while (va > USER_STACK_LOW) space_unmap(s, va -= USER_PAGE);
        return 0;
    }
    return 1;
}

/* Eager allocation. A failed growth leaves the old break and every old
 * page intact. A partial page that remains after shrinking is scrubbed. */
int space_resize_heap(address_space_t *s, uint64_t old, uint64_t target) {
    if (!s || old < USER_HEAP_BASE || old > USER_HEAP_END ||
        target < USER_HEAP_BASE || target > USER_HEAP_END) return 0;
    uint64_t from = (old + USER_PAGE - 1) & ~(USER_PAGE - 1);
    uint64_t end = (target + USER_PAGE - 1) & ~(USER_PAGE - 1);
    for (uint64_t va = from; va < end; va += USER_PAGE) {
        if (space_map(s, va, USER_RW)) continue;
        while (va > from) space_unmap(s, va -= USER_PAGE);
        return 0;
    }
    if (target < old && target != end) {
        uint8_t *tail = space_alias(s, target, NULL);
        if (!tail) return 0;
        for (uint64_t i = 0; i < end - target; ++i) tail[i] = 0;
    }
    for (uint64_t va = end; va < from; va += USER_PAGE) space_unmap(s, va);
    return 1;
}
