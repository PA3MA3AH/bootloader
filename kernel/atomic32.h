#ifndef CFOS_ATOMIC32_H
#define CFOS_ATOMIC32_H
#ifdef __TINYC__
#include <stdint.h>
/* The kernel only uses aligned 32-bit counters and DMA descriptors here.
 * On x86, aligned loads/stores plus compiler barriers give acquire/release. */
static inline uint32_t acquire32(const volatile uint32_t *p) {
    uint32_t v = *p;
    __asm__ volatile ("" ::: "memory");
    return v;
}
static inline void release32(volatile uint32_t *p, uint32_t v) {
    __asm__ volatile ("" ::: "memory");
    *p = v;
}
static inline uint32_t add32(volatile uint32_t *p, uint32_t delta) {
    uint32_t old = delta;
    __asm__ volatile ("lock xaddl %0,(%1)" : "+r"(old) : "r"(p) : "memory","cc");
    return old + delta;
}
#define __atomic_load_n(p,m) acquire32(p)
#define __atomic_store_n(p,v,m) release32(p,v)
#define __atomic_add_fetch(p,v,m) add32(p,v)
#define __atomic_sub_fetch(p,v,m) add32(p,-(v))
#endif
#endif
