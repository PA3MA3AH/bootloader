/* make test-task-switch: execute the real switch in ring 0, without a timer. */
#include "../kernel/io.h"
#include "../kernel/pmm.h"
#include "../kernel/sched.h"

static task_t boot;
static task_t *a, *b;
static volatile unsigned visits_a, visits_b;
static _Alignas(4096) uint64_t other_pml4[512];

static _Noreturn void finish(const char *msg, uint8_t status) {
    while (*msg) outb(0xe9, *msg++);
    outb(0xf4, status);
    for (;;) __asm__ volatile ("cli; hlt");
}

#define CHECK(expr) do { if (!(expr)) finish("FAIL: " #expr "\n", 17); } while (0)

static uint64_t cr3(void) {
    uint64_t value;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(value));
    return value;
}

static int irq_enabled(void) {
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0" : "=r"(flags));
    return (flags >> 9) & 1;
}

/* Capture the stack pointer before any compiler-generated prologue. */
__attribute__((naked)) static void entry(void) {
    __asm__("mov %rsp, %rdi; jmp worker");
}

__attribute__((used)) static void worker(uintptr_t sp) {
    task_t *self = task_get_current();
    CHECK(self == a || self == b);
    CHECK(sp == self->kernel_stack - 8 && (sp & 15) == 8);
    volatile uint64_t cookie = self->tid;
    CHECK((uintptr_t)&cookie >= self->stack_base && (uintptr_t)&cookie < sp);
    CHECK(irq_enabled() == (self == a));
    CHECK(cr3() == self->context.cr3);
    task_destroy(self);
    CHECK(task_get_by_tid(self->tid) == self);

    for (unsigned i = 0; i < 1000; ++i) {
        if (self == a) {
            CHECK(visits_b == i);
            ++visits_a;
        } else {
            CHECK(visits_a == i + 1);
            ++visits_b;
        }
        register uint64_t marker __asm__("r12") = (uintptr_t)self + i;
        __asm__ volatile ("" : "+r"(marker));
        task_switch(self, self == a ? b : a);
        __asm__ volatile ("" : "+r"(marker));
        CHECK(marker == (uintptr_t)self + i);
        CHECK(cookie == self->tid && task_get_current() == self);
        CHECK(irq_enabled() == (self == a));
        CHECK(cr3() == self->context.cr3);
    }
    /* Return normally through task_return_asm -> sys_exit -> boot. */
    task_set_state(&boot, TASK_STATE_READY);
    sched_add_task(&boot);
}

/* Only the test kernel redirects this call, after task_init and sched_init. */
extern void __real_syscall_init(void);
void __wrap_syscall_init(void) {
    __real_syscall_init();
    uint64_t initial_cr3 = cr3();
    uint64_t pages = pmm_free_pages();
    CHECK(!irq_enabled());
    CHECK(!task_create("null", 0, 1, 0));
    CHECK(!task_create("user", (uintptr_t)entry, 0, 0));
    a = task_create("A", (uintptr_t)entry, 1, 0);
    b = task_create("B", (uintptr_t)entry, 1, 0);
    CHECK(a && b && a->stack_base != b->stack_base);
    uint32_t a_id = a->tid, b_id = b->tid;

    /* Same mappings, different CR3. B runs with interrupts masked. */
    for (unsigned i = 0; i < 512; ++i)
        other_pml4[i] = ((uint64_t *)(initial_cr3 & ~0xfffULL))[i];
    b->context.cr3 = (uintptr_t)other_pml4;
    b->context.rflags &= ~(1ULL << 9);
    task_set_current(&boot);
    task_switch(&boot, a);
    CHECK(task_get_current() == &boot && !irq_enabled() && cr3() == initial_cr3);
    CHECK(visits_a == 1000 && visits_b == 1000);
    CHECK(!task_get_by_tid(a_id) && task_get_by_tid(b_id) == b);
    task_switch(&boot, b);
    CHECK(task_get_current() == &boot && !irq_enabled() && cr3() == initial_cr3);
    CHECK(!task_get_by_tid(b_id));
    CHECK(pmm_free_pages() == pages);
    finish("PASS: 2000 switches, stacks, R12, IF, CR3, both returns and stack release\n", 16);
}
