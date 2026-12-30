/* make test-vmm [TEST_RAM_MIB=1024|8192|16385]
 * Run with the actual OVMF map and kernel CR3, before the PIT starts. */
#include "../kernel/io.h"
#include "../kernel/kheap.h"
#include "../kernel/memory_map.h"
#include "../kernel/pmm.h"
#include "../kernel/sched.h"
#include "../kernel/vmm.h"

#define HIGH (1ULL << 32)
#define PAGE PMM_PAGE_SIZE

static void print(const char *msg) {
    while (*msg) outb(0xe9, *msg++);
}

static void hex(uint64_t value) {
    print("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        outb(0xe9, "0123456789abcdef"[(value >> shift) & 15]);
}

static _Noreturn void finish(const char *msg, uint8_t status) {
    print(msg);
    outb(0xf4, status);
    for (;;) __asm__ volatile ("cli; hlt");
}

#define CHECK(expr) do { if (!(expr)) finish("FAIL: " #expr "\n", 17); } while (0)

static const BOOT_INFO *boot;
extern void __real_vmm_init(const BOOT_INFO *);
void __wrap_vmm_init(const BOOT_INFO *info) {
    boot = info;
    __real_vmm_init(info);
}

static void test_page(uint64_t addr) {
    uint64_t before = pmm_free_pages();
    void *page = pmm_alloc_page_in_range(addr, addr + PAGE);
    CHECK((uintptr_t)page == addr && pmm_free_pages() == before - 1);
    CHECK(!pmm_alloc_page_in_range(addr, addr + PAGE));
    CHECK(vmm_translate(addr) == addr && vmm_translate(addr + PAGE - 1) == addr + PAGE - 1);
    volatile uint64_t *words = page;
    for (unsigned i = 0; i < PAGE / 8; ++i) words[i] = ~addr ^ i;
    for (unsigned i = 0; i < PAGE / 8; ++i) CHECK(words[i] == (~addr ^ i));
    pmm_free_page(page);
    CHECK(pmm_free_pages() == before);
    print(" read/write/free ");
    hex(addr);
    print("\n");
}

static void high_worker(void) {
    volatile uint64_t marker = 0x1122334455667788ULL;
    task_t *self = task_get_current();
    CHECK((uintptr_t)&marker >= self->stack_base && (uintptr_t)&marker < self->kernel_stack);
    CHECK(self->stack_base >= HIGH);
    task_yield();
    CHECK(marker == 0x1122334455667788ULL);
}

static void test_high_stack(void) {
    /* Advance the ordinary PMM search into high RAM without writing to
     * every physical page. Record reservations so we can return them all. */
    uint64_t before = pmm_free_pages();
    void **held = kmalloc((HIGH / PAGE) * sizeof(*held));
    CHECK(held);
    unsigned n = 0;
    do {
        CHECK(n < HIGH / PAGE);
        held[n] = pmm_alloc_page();
        CHECK(held[n]);
        ++n;
    } while ((uintptr_t)held[n - 1] < HIGH);

    task_t *task = task_create("high-stack", (uintptr_t)high_worker, 1, 0);
    CHECK(task && task->stack_base >= HIGH);
    print(" task stack ");
    hex(task->stack_base);
    print("\n");
    uint32_t tid = task->tid;
    sched_add_task(task);
    task_yield();
    CHECK(task->state == TASK_STATE_READY);
    task_yield();
    CHECK(!task_get_by_tid(tid));
    while (n) pmm_free_page(held[--n]);
    kfree(held);
    CHECK(pmm_free_pages() == before);
}

static void test_split(uint64_t addr) {
    /* Remap one 4 KiB page in the middle of a 2 MiB identity mapping.
     * Both physical pages belong to this test. */
    void *a = pmm_alloc_page_in_range(addr, addr + PAGE);
    void *b = pmm_alloc_page_in_range(addr + PAGE, addr + 2 * PAGE);
    CHECK(a && b);
    volatile uint64_t *first = a, *second = b;
    *first = 123;
    *second = 456;
    vmm_map_page(addr, (uintptr_t)b, VMM_WRITE);
    CHECK(vmm_translate(addr + 31) == (uintptr_t)b + 31);
    CHECK(*first == 456);
    *first = 789;
    CHECK(*second == 789);
    vmm_unmap_page(addr);
    CHECK(!vmm_translate(addr));
    CHECK(vmm_translate(addr - 1) == addr - 1);
    CHECK(vmm_translate(addr + PAGE) == addr + PAGE);
    vmm_map_page(addr, addr, VMM_WRITE);
    CHECK(*first == 123 && *second == 789);
    pmm_free_page(a);
    pmm_free_page(b);
}

extern void __real_syscall_init(void);
void __wrap_syscall_init(void) {
    __real_syscall_init();
    CHECK(boot && memory_map_valid(boot));
    CHECK(vmm_translate(HIGH - 1) == HIGH - 1);
    CHECK(vmm_translate(boot->kernel_phys_base) == boot->kernel_phys_base);
    CHECK(vmm_translate(boot->framebuffer_base) == boot->framebuffer_base);
    uint64_t limit = pmm_managed_pages() * PAGE;
    print("PMM end: ");
    hex(limit);
    print("\n");
    uint64_t expected = 0;
    for (uint64_t i = 0; i < boot->memory_map_size / boot->memory_descriptor_size; ++i) {
        const KERNEL_EFI_MEMORY_DESCRIPTOR *d = memory_descriptor(boot, i);
        if (d->type != EFI_CONVENTIONAL_MEMORY || !d->number_of_pages) continue;
        uint64_t end = d->physical_start + d->number_of_pages * PAGE;
        if (end > expected) expected = end;
        for (uint64_t p = d->physical_start; p < end; p += PAGE)
            CHECK(vmm_translate(p + 1) == p + 1);
    }
    CHECK(expected == limit);
    CHECK(!pmm_alloc_page_in_range(0, PAGE));
    CHECK(!pmm_alloc_page_in_range(limit, limit + PAGE));
    CHECK(!pmm_alloc_page_in_range(1, HIGH));
    CHECK(!pmm_alloc_pages(UINT64_MAX));
    if (TEST_RAM_MIB > 4096) CHECK(limit > HIGH);
    if (limit > HIGH) {
        /* Q35 remaps RAM displaced by PCI above the nominal RAM size. */
        CHECK(limit > (uint64_t)TEST_RAM_MIB * 1024 * 1024);
        CHECK(!vmm_translate(limit));
        test_page(HIGH);
        test_page(limit - PAGE);
        test_high_stack();
        test_split(HIGH + PAGE);
        finish("PASS: UEFI RAM, high pages and task stack, 2 MiB split, remap, unmap and restore\n", 16);
    }
    CHECK(!pmm_alloc_page_in_range(HIGH, HIGH + PAGE));
    CHECK(!vmm_translate(HIGH));
    void *low = pmm_alloc_page();
    CHECK(low && (uintptr_t)low < HIGH);
    pmm_free_page(low);
    test_page((uintptr_t)low);
    finish("PASS: low RAM only, no spurious high mappings\n", 16);
}
