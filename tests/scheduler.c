/* make test-scheduler: real PIT, IRQ stubs, scheduler and task exits in QEMU. */
#include "../kernel/interrupts.h"
#include "../kernel/gdt.h"
#include "../kernel/io.h"
#include "../kernel/kheap.h"
#include "../kernel/pmm.h"
#include "../kernel/sched.h"
#include "../kernel/syscall.h"

static task_t *boot, *workers[3];
static uint32_t ids[3];
static volatile unsigned pos;
static char order[64];
static volatile uint64_t ticks;
static volatile int wake_boot;

static _Noreturn void finish(const char *msg, uint8_t status) {
    while (*msg) outb(0xe9, *msg++);
    outb(0xf4, status);
    for (;;) __asm__ volatile ("cli; hlt");
}

#define CHECK(expr) do { if (!(expr)) finish("FAIL: " #expr "\n", 17); } while (0)

static void record(void) {
    task_t *self = task_get_current();
    CHECK(self->state == TASK_STATE_RUNNING);
    CHECK(self->kernel_stack && tss_kernel_stack() == self->kernel_stack);
    CHECK(pos < sizeof(order));
    order[pos++] = self->name[0];
}

static void cooperative(void) {
    record();
    task_t *self = task_get_current();
    CHECK(syscall_dispatch(SYS_GETPID, 0, 0, 0, 0, 0, 0) == self->tid);
    if (self == workers[2]) sched_block_current();
    else CHECK(syscall_dispatch(SYS_YIELD, 0, 0, 0, 0, 0, 0) == 0);
    CHECK(task_get_current() == self);
    record();
    task_yield();
    if (self->tid == ids[0]) {
        syscall_dispatch(SYS_EXIT, 7, 0, 0, 0, 0, 0);
        finish("FAIL: SYS_EXIT returned\n", 17);
    }
}

static void irq0(void) {
    ++ticks;
    /* A C IRQ handler is allowed to clobber caller-saved XMM registers. */
    __asm__ volatile ("pxor %%xmm15, %%xmm15" ::: "xmm15");
    if (wake_boot && task_get_current() == sched_idle_task()) {
        wake_boot = 0;
        sched_unblock_task(boot);
    }
}

static void busy(void) {
    uintptr_t id = (uintptr_t)task_get_current();
    for (unsigned i = 0; i < 12; ++i) {
        interrupts_disable();
        volatile uintptr_t *word = kmalloc(sizeof(*word));
        void *page = pmm_alloc_page();
        CHECK(word && page);
        *word = id;
        record();
        /* No calls or yields while spinning. Only IRQ0 can switch tasks. */
        uint64_t start = ticks, restored;
        __asm__ volatile (
            "movq %1, %%xmm15; sti; 1: pause; cmpq %2, %3; je 1b; cli;"
            "movq %%xmm15, %0"
            : "=r"(restored) : "r"(id), "r"(start), "m"(ticks)
            : "xmm15", "memory", "cc");
        CHECK(restored == id && *word == id);
        kfree((void *)word);
        pmm_free_page(page);
    }
}

static void launch(void (*entry)(void)) {
    pos = 0;
    for (unsigned i = 0; i < 3; ++i) {
        workers[i] = task_create((const char *[]){"A","B","C"}[i], (uintptr_t)entry, 1, 0);
        CHECK(workers[i]);
        ids[i] = workers[i]->tid;
        workers[i]->time_slice = 1;
        /* Begin the timed round with all three tasks at the same boundary. */
        if (entry == busy) workers[i]->context.rflags &= ~(1ULL << 9);
        sched_add_task(workers[i]);
        sched_add_task(workers[i]);
    }
    for (unsigned i = 0; i < 3; ++i)
        CHECK(task_get_by_tid(workers[i]->tid) == workers[i]);
    CHECK(task_get_by_tid(boot->tid) == boot);
}

static void check_reaped(unsigned rounds) {
    CHECK(pos == rounds * 3);
    for (unsigned i = 0; i < pos; ++i) CHECK(order[i] == "ABC"[i % 3]);
    for (unsigned i = 0; i < 3; ++i) CHECK(!task_get_by_tid(ids[i]));
}

static void short_lived(void) {
    CHECK(!task_get_by_tid(ids[0]) || task_get_current()->tid == ids[0]);
    if (task_get_current()->tid == ids[1]) sys_exit(42);
}

extern void __real_syscall_init(void);
void __wrap_syscall_init(void) {
    __real_syscall_init();
    boot = task_get_current();
    CHECK(boot && boot->state == TASK_STATE_RUNNING);
    uint64_t pages = pmm_free_pages();
    KHEAP_STATS before, after;
    kheap_get_stats(&before);
    sched_add_task(boot);
    task_yield();
    CHECK(task_get_current() == boot);
    launch(cooperative);
    task_yield();
    CHECK(pos == 3 && workers[2]->state == TASK_STATE_BLOCKED);
    sched_unblock_task(workers[2]);
    sched_unblock_task(workers[2]);
    task_yield();
    task_yield();
    check_reaped(2);
    CHECK(pmm_free_pages() == pages);

    /* Exit directly onto a fresh stack, including reuse of freed storage. */
    for (unsigned round = 0; round < 128; ++round) {
        launch(short_lived);
        task_yield();
        check_reaped(0);
        CHECK(pmm_free_pages() == pages);
    }

    irq_register_handler(0, irq0);
    timer_start(100);
    sched_start();
    wake_boot = 1;
    sched_block_current();
    CHECK(!wake_boot && task_get_current() == boot);
    launch(busy);
    boot->time_slice = 1;
    interrupts_enable();
    while (pos < 36) __asm__ volatile ("pause");
    interrupts_disable();
    task_yield();
    check_reaped(12);
    CHECK(boot->kernel_stack && tss_kernel_stack() == boot->kernel_stack);
    CHECK(ticks >= 36 && pmm_free_pages() == pages);
    kheap_get_stats(&after);
    CHECK(before.free_bytes == after.free_bytes && before.used_bytes == after.used_bytes);
    finish("PASS: FIFO, syscalls, block/wake, idle, PIT, SSE, 384 automatic reaps, heap and pages\n", 16);
}
