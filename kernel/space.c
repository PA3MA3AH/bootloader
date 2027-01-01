#include "space.h"
#include "pmm.h"
#include "interrupts.h"
#include "kheap.h"
#include <stddef.h>

struct address_space { uint64_t root[512]; };
_Static_assert(sizeof(address_space_t) == PMM_PAGE_SIZE, "PML4 page");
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

/* Count extra owners only. Sparse groups avoid sizing a bitmap for all RAM.
 * The scheduler can preempt fork, so each count change is IRQ-atomic. */
typedef struct refs {
    uintptr_t group;
    struct refs *next;
    unsigned total;
    uint16_t extra[512];
} refs_t;
static refs_t *groups[256];

static refs_t **lookup_refs(uintptr_t frame) {
    uintptr_t group = frame >> 21;
    refs_t **link = &groups[group % 256];
    while (*link && (*link)->group != group) link = &(*link)->next;
    return link;
}

static int share_page(uint64_t *frame) {
    uint64_t flags = irq_save();
    refs_t **link = lookup_refs((uintptr_t)frame);
    if (!*link) {
        *link = kcalloc(1, sizeof(refs_t));
        if (!*link) { irq_restore(flags); return 0; }
        (*link)->group = (uintptr_t)frame >> 21;
    }
    ++(*link)->extra[((uintptr_t)frame >> 12) & 511];
    ++(*link)->total;
    irq_restore(flags);
    return 1;
}

static void release_page(void *frame) {
    uint64_t flags = irq_save();
    refs_t **link = lookup_refs((uintptr_t)frame);
    refs_t *r = *link;
    unsigned index = ((uintptr_t)frame >> 12) & 511;
    if (r && r->extra[index]) {
        --r->extra[index];
        if (!--r->total) { *link = r->next; kfree(r); }
    } else pmm_free_page(frame);
    irq_restore(flags);
}

int space_cow(const address_space_t *s, uint64_t va) {
    if (!s || va < USER_BASE || va >= USER_END) return 0;
    const uint64_t *table = s->root;
    for (unsigned shift = 39; shift > 12; shift -= 9) {
        uint64_t e = table[(va >> shift) & 511];
        if (!(e & VMM_PRESENT)) return 0;
        table = page(e);
    }
    uint64_t *leaf = (uint64_t *)table + ((va >> 12) & 511);
    uint64_t flags = irq_save();
    if (!(*leaf & USER_COW)) {
        int writable = (*leaf & VMM_WRITE) != 0;
        irq_restore(flags);
        return writable;
    }
    uint64_t *old = page(*leaf);
    refs_t *r = *lookup_refs((uintptr_t)old);
    uint64_t *data = old;
    if (r && r->extra[((uintptr_t)old >> 12) & 511]) {
        data = pmm_alloc_page();
        if (!data) { irq_restore(flags); return 0; }
        for (unsigned i = 0; i < 512; ++i) data[i] = old[i];
        release_page(old);
    }
    *leaf = (uintptr_t)data | TABLE_FLAGS | VMM_NO_EXEC;
    if (active(s)) __asm__ volatile ("invlpg (%0)" :: "r"(va) : "memory");
    irq_restore(flags);
    return 1;
}

static int clone_tree(uint64_t *dst, uint64_t *table, unsigned level) {
    for (unsigned i = 0; i < 512; ++i) {
        uint64_t entry = table[i];
        if (!(entry & VMM_PRESENT)) continue;
        if (level == 1) {
            if (!share_page(page(entry))) return 0;
            if ((entry & (VMM_WRITE | USER_SHARED)) == VMM_WRITE)
                table[i] = (entry & ~VMM_WRITE) | USER_COW;
            dst[i] = table[i];
        } else {
            uint64_t *child = new_page();
            if (!child) return 0;
            dst[i] = (uintptr_t)child | TABLE_FLAGS;
            if (!clone_tree(child, page(entry), level - 1)) return 0;
        }
    }
    return 1;
}

address_space_t *space_clone(address_space_t *src) {
    if (!src) return NULL;
    address_space_t *dst = space_create();
    if (!dst) return NULL;
    uint64_t entry = src->root[PRIVATE_SLOT];
    if (entry) {
        uint64_t *child = new_page();
        if (!child) { space_destroy(dst); return NULL; }
        dst->root[PRIVATE_SLOT] = (uintptr_t)child | TABLE_FLAGS;
        int ok = clone_tree(child, page(entry), 3);
        /* Discard stale writable TLB entries, including after partial failure. */
        if (active(src)) __asm__ volatile ("mov %0, %%cr3" :: "r"(src) : "memory");
        if (!ok) { space_destroy(dst); return NULL; }
    }
    return dst;
}

/* Only the private subtree is owned. Shared kernel mappings outlive us. */
static void free_tree(uint64_t *p, unsigned depth) {
    if (!depth) { release_page(p); return; }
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

/* One-way RW/NX -> RX for private mmap pages only. Reject shared COW
 * leaves and validate the entire range before changing any permission. */
static int seal(address_space_t *s, uint64_t start, uint64_t size, int executable) {
    if (!size || start < USER_MAP_BASE || start >= USER_MAP_END ||
        size > USER_MAP_END - start || ((start | size) & (USER_PAGE - 1))) return 0;
    for (uint64_t va = start; va < start + size; va += USER_PAGE) {
        uint64_t flags;
        if (!space_alias(s, va, &flags) ||
            (flags & (USER_RW | USER_COW | USER_SHARED)) != USER_RW)
            return 0;
    }
    for (uint64_t va = start; va < start + size; va += USER_PAGE) {
        uint64_t *table = s->root;
        for (unsigned shift = 39; shift > 12; shift -= 9)
            table = page(table[(va >> shift) & 511]);
        table[(va >> 12) & 511] &= ~(VMM_WRITE | (executable ? VMM_NO_EXEC : 0));
        if (active(s)) __asm__ volatile ("invlpg (%0)" :: "r"(va) : "memory");
    }
    return 1;
}

int space_seal_rx(address_space_t *s, uint64_t start, uint64_t size) {
    return seal(s,start,size,1);
}
int space_seal_ro(address_space_t *s, uint64_t start, uint64_t size) {
    return seal(s,start,size,0);
}

/* On allocation failure remove only the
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
        release_page(old);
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
    if (flags != USER_RX && flags != USER_RO && flags != USER_RW &&
        flags != (USER_RW | USER_SHARED)) return 0;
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

/* RSP may skip several pages in a function prologue. Grow down to RSP,
 * accounting for the x86-64 red zone. Keep the page below the limit absent. */
int space_grow_stack(address_space_t *s, uint64_t address, uint64_t rsp) {
    if (!s || rsp < USER_STACK_LIMIT || rsp >= USER_STACK_TOP ||
        address < USER_STACK_LIMIT || address >= USER_STACK_LOW ||
        address < rsp - 128 || space_alias(s, address, NULL)) return 0;
    uint64_t first = (address < rsp ? address : rsp) & ~(USER_PAGE - 1);
    uint64_t stop = first;
    while (stop < USER_STACK_LOW && !space_alias(s, stop, NULL)) stop += USER_PAGE;
    if (!space_alias(s, stop, NULL)) return 0;
    for (uint64_t va = first; va < stop; va += USER_PAGE) {
        if (space_map(s, va, USER_RW)) continue;
        while (va > first) space_unmap(s, va -= USER_PAGE);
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
        uint64_t flags;
        if (!space_alias(s, target, &flags) ||
            ((flags & USER_COW) && !space_cow(s, target))) return 0;
        uint8_t *tail = space_alias(s, target, NULL);
        if (!tail) return 0;
        for (uint64_t i = 0; i < end - target; ++i) tail[i] = 0;
    }
    for (uint64_t va = end; va < from; va += USER_PAGE) space_unmap(s, va);
    return 1;
}
