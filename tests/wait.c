/* make test-wait: kernel tasks, software ticks with IF clear, then real IRQ0. */
#include "../kernel/interrupts.h"
#include "../kernel/io.h"
#include "../kernel/pmm.h"
#include "../kernel/sched.h"
#include "../kernel/syscall.h"

static _Noreturn void finish(const char *msg, uint8_t status) {
    while (*msg) outb(0xe9, *msg++);
    outb(0xf4, status);
    for (;;) __asm__ volatile ("cli; hlt");
}
#define CHECK(expr) do { if (!(expr)) finish("FAIL: " #expr "\n", 17); } while (0)

static wait_queue_t queue;
static volatile unsigned n, idle_ticks;
static char order[8];

static void record(void) {
    task_t *self = task_get_current();
    CHECK(!self->waiting_on && self->state == TASK_STATE_RUNNING && n < sizeof(order));
    order[n++] = self->name[0];
}

static void waiter(void) {
    uint64_t flags = irq_save();
    CHECK(sched_wait_locked(&queue));
    irq_restore(flags);
    record();
}

static void nap(void) {
    char name = task_get_current()->name[0];
    uint32_t ms = name == 'A' ? 21 : name == 'D' ? 1 : 20;
    CHECK(!syscall_dispatch(SYS_SLEEP, ms, 0, 0, 0, 0, 0));
    record();
}

static void interrupted(void) {
    CHECK(sys_sleep(1000) == UINT64_MAX);
    record();
}

static task_t *launch(char name, void (*fn)(void)) {
    char label[] = {name, 0};
    task_t *t = task_create(label, (uintptr_t)fn, 1, 0);
    CHECK(t);
    t->context.rflags &= ~(1ULL << 9);
    sched_add_task(t);
    return t;
}

static void irq0(void) {
    CHECK(irq_in_handler() && !sched_sleep_ms(1) && !sched_wait_locked(&queue));
    if (task_get_current() == sched_idle_task()) ++idle_ticks;
    if (queue.head) CHECK(sched_wake_one(&queue));
}

extern void __real_syscall_init(void);
void __wrap_syscall_init(void) {
    __real_syscall_init();
    uint64_t pages = pmm_free_pages();
    CHECK(sys_sleep(1) == UINT64_MAX && !sched_wake_one(&queue));
    task_t *a = launch('A', waiter);
    task_t *b = launch('B', waiter);
    launch('C', waiter);
    task_t *d = launch('D', waiter);
    CHECK(!sys_sleep(0));
    CHECK(!n && queue.head == a && queue.tail == d);
    task_destroy(b);
    CHECK(sched_wake_one(&queue));
    sched_unblock_task(a);
    task_yield();
    CHECK(n == 1 && order[0] == 'A');
    sched_wake_all(&queue);
    task_yield();
    CHECK(n == 3 && order[1] == 'C' && order[2] == 'D' && !queue.head && !queue.tail);

    timer_start(100);
    sched_start();
    n = 0;
    for (char c = 'A'; c <= 'D'; ++c) launch(c, nap);
    task_yield();
    CHECK(!n);
    sched_tick(); task_yield();
    CHECK(n == 1 && order[0] == 'D');
    sched_tick(); task_yield();
    CHECK(n == 3 && order[1] == 'B' && order[2] == 'C');
    sched_tick(); task_yield();
    CHECK(n == 4 && order[3] == 'A');
    launch('E', interrupted);
    task_yield();
    timer_stop();
    task_yield();
    CHECK(n == 5 && order[4] == 'E' && !sched_sleep_ms(1));

    irq_register_handler(0, irq0);
    timer_start(100);
    CHECK(sched_wait_locked(&queue)); /* idle receives IRQ0 and wakes boot */
    CHECK(!queue.head && idle_ticks);
    uint64_t start = timer_ticks();
    CHECK(sched_sleep_ms(21) && timer_ticks() - start >= 3);
    CHECK(!irq_in_handler() && pmm_free_pages() == pages);
    finish("PASS: FIFO, wake one/all, cancellation, sleep deadlines, SYS_SLEEP, idle and IRQ0\n", 16);
}
