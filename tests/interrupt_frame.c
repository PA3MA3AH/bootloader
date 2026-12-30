/* make test-interrupt-frame: real 64-bit IDT gates, both ISR stack layouts.
 * Only this test kernel intercepts the expected faults instead of panicking. */
#include "../kernel/interrupts.h"
#include "../kernel/gdt.h"
#include "../kernel/io.h"
#include "../kernel/vmm.h"

static _Noreturn void finish(const char *msg, uint8_t status) {
    while (*msg) outb(0xe9, *msg++);
    outb(0xf4, status);
    for (;;) __asm__ volatile ("cli; hlt");
}
#define CHECK(expr) do { if (!(expr)) finish("FAIL: " #expr "\n", 17); } while (0)

static volatile unsigned seen;
volatile uintptr_t before_rsp, after_rsp;
extern char fault_site[], resume_site[];
extern void probe_frame(void);

/* Preserve the SysV callee-saved registers. The stack is deliberately 8 mod
 * 16 at INT3: the saved RSP must be the value before hardware alignment.
 * INT3 returns directly to a write to an unmapped page. Checking the same
 * registers twice also verifies POP_REGS and the first IRETQ. */
__asm__(
    ".text\n"
    "probe_frame:\n"
    "push %rbx; push %rbp; push %r12; push %r13; push %r14; push %r15\n"
    "mov %rsp, before_rsp(%rip)\n"
    "mov $0x400000000000, %rax; mov $2, %ebx; mov $3, %ecx; mov $4, %edx\n"
    "mov $5, %ebp; mov $6, %edi; mov $7, %esi; mov $8, %r8d\n"
    "mov $9, %r9d; mov $10, %r10d; mov $11, %r11d; mov $12, %r12d\n"
    "mov $13, %r13d; mov $14, %r14d; mov $15, %r15d\n"
    "stc; int3\n"
    "fault_site: movb $0, (%rax)\n"
    "resume_site: mov %rsp, after_rsp(%rip)\n"
    "pop %r15; pop %r14; pop %r13; pop %r12; pop %rbp; pop %rbx; ret\n"
);

void __wrap_interrupt_dispatch(INTERRUPT_FRAME *f) {
    CHECK(f->vector == (seen == 0 ? 3u : 14u) && seen < 2);
    CHECK(f->error_code == (seen == 0 ? 0u : 2u));
    CHECK(f->rip == (uintptr_t)fault_site && (f->rflags & 1));
    CHECK(f->cs == GDT_KERNEL_CS && f->ss == GDT_KERNEL_DS);
    CHECK(f->rsp == before_rsp && (f->rsp & 15) == 8);
    CHECK(f->rax == (1ULL << 46) && f->rbx == 2 && f->rcx == 3 && f->rdx == 4);
    CHECK(f->rbp == 5 && f->rdi == 6 && f->rsi == 7);
    CHECK(f->r8 == 8 && f->r9 == 9 && f->r10 == 10 && f->r11 == 11);
    CHECK(f->r12 == 12 && f->r13 == 13 && f->r14 == 14 && f->r15 == 15);
    if (seen) {
        uintptr_t cr2;
        __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
        CHECK(cr2 == f->rax);
        f->rip = (uintptr_t)resume_site;
    }
    ++seen;
}

void __wrap_syscall_init(void) {
    CHECK(!vmm_translate(1ULL << 46));
    probe_frame();
    CHECK(seen == 2 && after_rsp == before_rsp);
    finish("PASS: INT3 and #PF, 15 GPRs, RIP, CS, flags, RSP, SS, error, CR2, IRETQ\n", 16);
}
