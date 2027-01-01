#include "usercopy.h"
#include "interrupts.h"

static size_t chunk(uint64_t va, size_t n) {
    size_t left = USER_PAGE - va % USER_PAGE;
    return n < left ? n : left;
}

/* Mapping changes are restricted while workers share an address space.
 * Never dereference a raw user pointer. */
int user_range(const address_space_t *s, uint64_t va, size_t n, int write) {
    if (!n) return 1;
    if (!s || va < USER_BASE || va >= USER_END || n > USER_END - va) return 0;
    while (n) {
        /* A join can reclaim another thread's stack between pages. Keep
         * the walk and any COW conversion together on this CPU. */
        uint64_t flags, irq = irq_save();
        int valid = space_alias(s, va, &flags) &&
            (!write || (flags & VMM_WRITE) || ((flags & USER_COW) && space_cow(s,va)));
        irq_restore(irq);
        if (!valid) return 0;
        size_t count = chunk(va, n);
        va += count;
        n -= count;
    }
    return 1;
}

static int transfer(const address_space_t *s, uint64_t va, uint8_t *buf, size_t n, int write) {
    if ((!buf && n) || !user_range(s, va, n, write)) return 0;
    while (n) {
        uint64_t flags = irq_save();
        uint64_t perm;
        uint8_t *alias = space_alias(s, va, &perm);
        if (!alias || (write && !(perm & VMM_WRITE))) { irq_restore(flags); return 0; }
        size_t count = chunk(va, n);
        for (size_t i = 0; i < count; ++i) {
            if (write) alias[i] = buf[i];
            else buf[i] = alias[i];
        }
        irq_restore(flags);
        buf += count;
        va += count;
        n -= count;
    }
    return 1;
}

int copy_from_user(const address_space_t *s, void *dst, uint64_t src, size_t n) {
    return transfer(s, src, dst, n, 0);
}

int copy_to_user(const address_space_t *s, uint64_t dst, const void *src, size_t n) {
    return transfer(s, dst, (uint8_t *)src, n, 1);
}

int copy_user_string(const address_space_t *s, char *dst, size_t capacity, uint64_t src) {
    if (!dst) return 0;
    while (capacity) {
        uint64_t flags = irq_save();
        const char *alias = space_alias(s, src, NULL);
        if (!alias) { irq_restore(flags); return 0; }
        size_t count = chunk(src, capacity);
        for (size_t i = 0; i < count; ++i)
            if (!(*dst++ = alias[i])) { irq_restore(flags); return 1; }
        irq_restore(flags);
        src += count;
        capacity -= count;
    }
    return 0;
}
