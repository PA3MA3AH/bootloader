#include "check.h"
#include "../kernel/space.h"
#include "../kernel/klog.h"
#include "../kernel/gdt.h"
#include "../kernel/interrupts.h"
#include "../kernel/pmm.h"
#include "../kernel/sched.h"
#include "../kernel/syscall.h"

static volatile unsigned observed;
static volatile unsigned ticks[2];
static unsigned expected, error;
extern void __real_interrupt_dispatch(INTERRUPT_FRAME *);
void __wrap_interrupt_dispatch(INTERRUPT_FRAME *f) {
    if (f->vector == 32 && (f->cs & 3) == 3) {
        task_t *self = task_get_current();
        unsigned id = self->name[0] - 'A';
        CHECK(id < 2 && self->kernel_stack == tss_kernel_stack());
        CHECK((uintptr_t)f + sizeof(*f) == self->kernel_stack);
        /* Only the test wrapper ends each CPU-bound loop, after three
         * user-mode IRQs. The kernel performs the real preemption. */
        if (++ticks[id] == 3) f->rip = USER_BASE + 2;
    }
    if (f->vector < 32) {
        task_t *self = task_get_current();
        CHECK(f->cs == GDT_USER_CS && f->ss == GDT_USER_DS && f->vector == expected);
        CHECK(f->error_code == error);
        if (expected == 6) {
            CHECK(f->rsp == USER_STACK_TOP - 8 && f->rip == USER_BASE + 2);
            CHECK(*(uint64_t *)space_alias(self->space, f->rsp, NULL) == 42);
            CHECK(!f->rax && !f->rbx && !f->rdi && !f->r15 && (f->rflags & 0x3200) == 0x200);
        }
        CHECK((uintptr_t)f + sizeof(*f) == self->kernel_stack);
        CHECK(self->kernel_stack == tss_kernel_stack() && !self->is_kernel_task);
        ++observed;
    }
    __real_interrupt_dispatch(f);
}

static void preempt(void) {
    uint64_t before = pmm_free_pages();
    uint32_t ids[2];
    for (unsigned i = 0; i < 2; ++i) {
        address_space_t *s = space_create();
        CHECK(s && space_map(s, USER_BASE, USER_RX) && space_stack(s));
        uint8_t *p = space_alias(s, USER_BASE, NULL);
        p[0] = 0xeb; p[1] = 0xfe; /* jmp $ */
        p[2] = 0xcd; p[3] = 0x80; /* exit(0) */
        task_t *t = task_create_user(i ? "B" : "A", s, USER_BASE);
        CHECK(t);
        ids[i] = t->tid;
        t->time_slice = 1;
        sched_add_task(t);
    }
    timer_start(100);
    sched_start();
    task_yield();
    CHECK(ticks[0] == 1 && ticks[1] == 1);
    while (task_get_by_tid(ids[0]) || task_get_by_tid(ids[1])) task_yield();
    CHECK(ticks[0] >= 3 && ticks[1] >= 3 && pmm_free_pages() == before);
}

static void run(const uint8_t *code, unsigned n, unsigned vector, unsigned err) {
    expected = vector;
    error = err;
    observed = 0;
    uint64_t before = pmm_free_pages();
    address_space_t *s = space_create();
    CHECK(s && space_map(s, USER_BASE, USER_RX));
    CHECK(!task_create_user("no stack", s, USER_BASE));
    CHECK(space_stack(s) && !task_create_user("NX", s, USER_STACK_LOW));
    uint8_t *p = space_alias(s, USER_BASE, NULL);
    for (unsigned i = 0; i < n; ++i) p[i] = code[i];
    task_t *t = task_create_user("user", s, USER_BASE);
    CHECK(t);
    sched_add_task(t);
    task_yield();
    CHECK(observed == (vector != 0) && pmm_free_pages() == before);
    static unsigned faults, pages;
    uint64_t total, pf;
    unsigned last;
    klog_fault_stats(&total,&pf,&last);
    faults += vector != 0;
    pages += vector == 14;
    CHECK(faults == total && pages == pf && (!vector || last == vector));
}

static volatile unsigned probes;
static uint64_t probe(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    uint64_t flags = irq_save();
    CHECK(flags & 512);
    irq_restore(flags);
    CHECK(a == 1 && b == 2 && c == 3 && d == 4 && e == 5 && f == 6);
    ++probes;
    return 42;
}

extern const uint8_t calls[], calls_end[];
__asm__(".pushsection .rodata\n"
        "calls: mov $1,%edi; mov $2,%esi; mov $3,%edx; mov $4,%r10d; mov $5,%r8d; mov $6,%r9d\n"
        "mov $255,%eax; int $0x80; cmp $42,%rax; jne 1f\n"
        "mov $256,%eax; int $0x80; cmp $-1,%rax; jne 1f\n"
        "mov $5,%eax; int $0x80; test %rax,%rax; jle 1f\n"
        "xor %eax,%eax; xor %edi,%edi; int $0x80; 1: ud2\n"
        "calls_end: .popsection\n");

void __wrap_syscall_init(void) {
    __real_syscall_init();
    run((uint8_t[]){0x6a,42, 0x0f,0x0b}, 4, 6, 0); /* push 42; ud2 */
    run((uint8_t[]){0xfa}, 1, 13, 0); /* cli */
    run((uint8_t[]){0x8b,0x00}, 2, 14, 5); /* read supervisor page zero */
    run((uint8_t[]){0x89,0x05,0xfa,0xff,0xff,0xff}, 6, 14, 7); /* write RX */
    run((uint8_t[]){0x50,0xff,0xe4}, 3, 14, 21); /* push rax; jmp rsp (NX) */
    run((uint8_t[]){0x8b,0x04,0x24}, 3, 14, 4); /* top guard */
    syscall_register(255, probe);
    run(calls, (uintptr_t)calls_end - (uintptr_t)calls, 0, 0);
    CHECK(probes == 1);
    preempt();
    finish("PASS: Ring 3, TSS, isolated #UD/#GP/#PF, INT 80, six arguments, getpid, exit, user PIT preemption\n", 16);
}
