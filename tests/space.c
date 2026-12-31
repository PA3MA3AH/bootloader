#include "check.h"
#include "../kernel/space.h"
#include "../kernel/pmm.h"
#include "../kernel/usercopy.h"
#include "../kernel/kheap.h"
#include "../kernel/klog.h"

static volatile int budget = -1;
extern void *__real_pmm_alloc_page(void);
void *__wrap_pmm_alloc_page(void) {
    if (!budget) return NULL;
    if (budget > 0) --budget;
    return __real_pmm_alloc_page();
}

static void activate(uint64_t root) {
    __asm__ volatile ("mov %0, %%cr3" :: "r"(root) : "memory");
}

void __wrap_syscall_init(void) {
    __real_syscall_init();
    for (int i = 0; i < KLOG_CAPACITY; ++i) klog("x");
    klog("end");
    char tail[5];
    CHECK(klog_tail(tail, sizeof(tail)) == 5 && tail[0] == '\n' &&
          tail[1] == 'e' && tail[3] == 'd' && tail[4] == '\n');
    KHEAP_STATS start, end;
    kheap_get_stats(&start);
    CHECK(!kmalloc(SIZE_MAX) && !kcalloc(SIZE_MAX, 2) && !kcalloc(1, SIZE_MAX));
    uint8_t *keep = kmalloc(32);
    CHECK(keep);
    keep[0] = 123;
    CHECK(!krealloc(keep, SIZE_MAX) && keep[0] == 123);
    uint8_t *large = kmalloc(4096);
    CHECK(large);
    large[0] = 42;
    CHECK(krealloc(large, 64) == large);
    kheap_get_stats(&end);
    CHECK(end.used_bytes <= start.used_bytes + 160);
    CHECK(krealloc(large, 4000) == large && large[0] == 42);
    kfree(large);
    kfree(keep);
    kheap_get_stats(&end);
    CHECK(start.free_bytes == end.free_bytes && start.allocation_count == end.allocation_count);
    uint64_t before = pmm_free_pages();
    address_space_t *a = space_create(), *b = space_create();
    CHECK(a && b && a != b);
    CHECK(vmm_has_nx() && !space_map(a, USER_BASE, VMM_WRITE));
    CHECK(space_map(a, USER_BASE, USER_RW) && space_map(b, USER_BASE, USER_RW));
    CHECK(!space_map(a, USER_BASE, USER_RW) && !space_map(a, 0, USER_RW));
    CHECK(!space_map(a, USER_END, 0) && !space_map(a, USER_BASE + 1, 0));
    CHECK(space_map(b, USER_END - USER_PAGE, USER_RX));
    CHECK(space_map(b, USER_END - 2*USER_PAGE, USER_RO));
    uint64_t flags;
    CHECK(space_alias(b, USER_END-1, &flags) && flags == (VMM_PRESENT | VMM_USER));
    CHECK(space_alias(b, USER_END-4097, &flags) && flags == (VMM_PRESENT | VMM_USER | USER_RO));
    CHECK(space_alias(b, USER_BASE, &flags) && flags == (VMM_PRESENT | VMM_USER | USER_RW));
    CHECK(!space_alias(b, (uintptr_t)b, NULL));
    CHECK(!space_seal_rx(a, USER_BASE, USER_PAGE));
    CHECK(space_map(a, USER_MAP_BASE, USER_RW));
    CHECK(!space_seal_rx(a, USER_MAP_BASE, 2 * USER_PAGE));
    CHECK(copy_to_user(a, USER_MAP_BASE, "code", 4));
    CHECK(space_seal_rx(a, USER_MAP_BASE, USER_PAGE));
    CHECK(!space_seal_rx(a, USER_MAP_BASE, USER_PAGE));
    CHECK(!copy_to_user(a, USER_MAP_BASE, "data", 4));
    CHECK(space_alias(a, USER_MAP_BASE, &flags) && !(flags & USER_RW));
    CHECK(space_unmap(a, USER_MAP_BASE));
    CHECK(!(((uint64_t *)space_root(b))[0] & VMM_USER));
    CHECK(space_stack(a) && !space_stack(a));
    CHECK(!space_alias(a, USER_STACK_GUARD, NULL) && !space_alias(a, USER_STACK_TOP, NULL));
    CHECK(space_alias(a, USER_STACK_TOP - 1, &flags) && (flags & USER_RW) == USER_RW);
    CHECK(space_alias(a, USER_STACK_LOW, NULL) && !space_stack(b));
    char buf[5];
    uint64_t cross = USER_STACK_LOW + USER_PAGE - 2;
    CHECK(copy_to_user(a, cross, "abcd", 5) && copy_from_user(a, buf, cross, 5));
    CHECK(buf[0] == 'a' && buf[3] == 'd' && !buf[4]);
    CHECK(copy_user_string(a, buf, 5, cross) && !copy_user_string(a, buf, 4, cross));
    CHECK(!copy_to_user(b, USER_END - 5, "abcd", 5));
    CHECK(!copy_to_user(a, USER_STACK_TOP - 1, "abcd", 5));
    CHECK(!*(char *)space_alias(a, USER_STACK_TOP - 1, NULL));
    CHECK(!user_range(a, USER_BASE, UINT64_MAX, 0) && !user_range(a, (uintptr_t)b, 1, 0));
    CHECK(!copy_user_string(a, buf, sizeof(buf), USER_STACK_GUARD));
    uint64_t base = USER_HEAP_BASE, free = pmm_free_pages();
    CHECK(!space_resize_heap(a, base, base - 1) && !space_resize_heap(a, base, USER_HEAP_END + 1));
    for (int i = 0; i < 5; ++i) {
        budget = i;
        CHECK(!space_resize_heap(a, base, base + 3*USER_PAGE));
        CHECK(!space_alias(a, base, NULL) && pmm_free_pages() == free);
    }
    budget = -1;
    CHECK(space_resize_heap(a, base, base + 3*USER_PAGE));
    CHECK(space_resize_heap(a, base + 3*USER_PAGE, base));
    CHECK(pmm_free_pages() == free);
    for (int i = 0; i < 6; ++i) {
        budget = i;
        CHECK(!space_clone(a) && pmm_free_pages() == free);
    }
    budget = -1;
    address_space_t *clone = space_clone(a);
    CHECK(clone && space_alias(a, USER_BASE, NULL) == space_alias(clone, USER_BASE, NULL));
    budget = 0;
    CHECK(!copy_to_user(clone, USER_BASE, "X", 1));
    budget = -1;
    CHECK(copy_to_user(clone, USER_BASE, "X", 1));
    CHECK(*(char *)space_alias(clone, USER_BASE, NULL) == 'X' &&
          !*(char *)space_alias(a, USER_BASE, NULL));
    CHECK(space_destroy(clone) && pmm_free_pages() == free);
    CHECK(space_cow(a, USER_BASE) && pmm_free_pages() == free);
    volatile uint64_t *p = (void *)USER_BASE;
    activate(space_root(a));
    CHECK(!space_destroy(a) && *p == 0);
    *p = 123;
    activate(space_root(b));
    CHECK(*p == 0);
    *p = 456;
    activate(space_root(a));
    CHECK(*p == 123 && *(uint64_t *)space_alias(b, USER_BASE, NULL) == 456);
    CHECK(space_unmap(a, USER_BASE) && !space_unmap(a, USER_BASE));
    CHECK(space_map(a, USER_BASE, USER_RW) && !*p);
    activate(vmm_kernel_root());
    CHECK(!vmm_translate(USER_BASE) && space_destroy(a) && space_destroy(b));
    CHECK(before == pmm_free_pages());
    finish("PASS: private CR3, same VA, W^X, user copies, heap rollback on OOM, reclamation\n", 16);
}
