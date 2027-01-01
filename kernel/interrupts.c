#include "interrupts.h"
#include "idt.h"
#include "panic.h"
#include "pic.h"
#include "pit.h"
#include "exceptions.h"
#include "sched.h"
#include "syscall.h"
#include "gdt.h"
#include "space.h"
#include "process.h"
#include <stddef.h>
#include <stdint.h>

extern void *isr_stub_table[256];

static irq_handler_t irq_handlers[16];
static unsigned irq_depth;
enum { MESSAGE_BASE = 64, MESSAGE_COUNT = 32 };
static irq_handler_t messages[MESSAGE_COUNT];
static volatile uint32_t *lapic;

/* Keep the PIC and PIT for ISA. Use the boot CPU's xAPIC for PCI messages. */
int irq_message(irq_handler_t handler, uint32_t *target) {
    if (!handler || !target) return 0;
    if (!lapic) {
        uint32_t a,b,c,d;
        __asm__ volatile ("cpuid" : "=a"(a),"=b"(b),"=c"(c),"=d"(d) : "a"(1));
        if (!(d & (1u<<9))) return 0;
        __asm__ volatile ("rdmsr" : "=a"(a),"=d"(d) : "c"(0x1b));
        if ((a & 0xc00) != 0x800 || d || !(a & ~4095u)) return 0;
        uintptr_t base = a & ~4095u;
        vmm_map_page(base,base,VMM_WRITE | VMM_PCD | VMM_PWT);
        lapic = (void *)base;
        lapic[0xf0/4] |= 0x1ff;
        lapic[0x80/4] = 0;
    }
    for (unsigned i = 0; i < MESSAGE_COUNT; ++i) if (!messages[i]) {
        messages[i] = handler;
        *target = 0xfee00000u | ((lapic[0x20/4] >> 24) << 12);
        return MESSAGE_BASE + i;
    }
    return 0;
}

INTERRUPT_FRAME *interrupt_current_frame(void) {
    task_t *t = task_get_current();
    return t ? t->syscall_frame : NULL;
}

const void *interrupt_frame_fx(const INTERRUPT_FRAME *frame) {
    return frame ? (const uint8_t *)frame - 512 : NULL;
}

void interrupt_reset_frame_fx(INTERRUPT_FRAME *frame) {
    if (!frame) return;
    uint8_t *fx = (uint8_t *)frame - 512;
    for (unsigned i = 0; i < 512; ++i) fx[i] = 0;
    fx[0] = 0x7f;
    fx[1] = 0x03; /* x87 control word 0x037f */
    fx[24] = 0x80;
    fx[25] = 0x1f; /* MXCSR 0x1f80 */
}

int irq_in_handler(void) {
    return irq_depth != 0;
}

void interrupts_set_console(CONSOLE *con) {
    exceptions_set_console(con);
}

void interrupts_enable(void) {
    __asm__ __volatile__("sti");
}

void interrupts_disable(void) {
    __asm__ __volatile__("cli");
}

void irq_register_handler(uint8_t irq, irq_handler_t handler) {
    if (irq < 16) {
        irq_handlers[irq] = handler;
    }
}

void irq_unregister_handler(uint8_t irq) {
    if (irq < 16) {
        irq_handlers[irq] = 0;
    }
}

void irq_mask(uint8_t irq) {
    pic_irq_mask(irq);
}

void irq_unmask(uint8_t irq) {
    pic_irq_unmask(irq);
}

void timer_init(uint32_t hz) {
    pit_init(hz);
}

void timer_start(uint32_t hz) {
    pit_start(hz);
}

void timer_stop(void) {
    uint64_t flags = irq_save();
    pit_stop();
    sched_cancel_sleepers();
    irq_restore(flags);
}

uint64_t timer_ticks(void) {
    return pit_ticks();
}

uint32_t timer_hz(void) {
    return pit_hz();
}

void interrupts_init(void) {
    int i;

    /* The interrupt stubs use FXSAVE64 on every entry. */
    uint64_t cr0, cr4;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    cr0 &= ~((1ULL << 2) | (1ULL << 3)); /* EM, TS */
    cr4 |= (1ULL << 9) | (1ULL << 10);   /* OSFXSR, OSXMMEXCPT */
    /* No per-task FS/GS bases or extended XSAVE state in this ABI. */
    cr4 &= ~((1ULL << 16) | (1ULL << 18)); /* FSGSBASE, OSXSAVE */
    __asm__ volatile ("mov %0, %%cr0; mov %1, %%cr4" :: "r"(cr0), "r"(cr4) : "memory");

    idt_init();

    for (i = 0; i < 16; i++) {
        irq_handlers[i] = 0;
    }

    for (i = 0; i < 256; i++) {
        idt_set_gate((uint8_t)i, (uint64_t)(uintptr_t)isr_stub_table[i], 0x8E);
    }
    idt_set_gate(SYSCALL_VECTOR, (uintptr_t)isr_stub_table[SYSCALL_VECTOR], 0xEE);
    /* No fast-entry stubs: do not inherit firmware's SYSCALL/SYSENTER. */
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xc0000080U));
    __asm__ volatile ("wrmsr" :: "c"(0xc0000080U), "a"(lo & ~1U), "d"(hi) : "memory");
    __asm__ volatile ("wrmsr" :: "c"(0x174U), "a"(0), "d"(0) : "memory");

    pic_remap_all_masked();

    /*
     * Только каскад PIC оставляем доступным.
     * IRQ0 включается при запуске планировщика.
     */
    pic_irq_unmask(2);

    idt_load();
}

void interrupt_dispatch(INTERRUPT_FRAME *frame) {
    uint64_t vec;

    if (!frame) {
        panic_set_stage("interrupt dispatch");
        panic("interrupt_dispatch received NULL frame");
    }

    vec = frame->vector;
    if (vec >= MESSAGE_BASE && vec < MESSAGE_BASE + MESSAGE_COUNT && lapic) {
        irq_handler_t handler = messages[vec-MESSAGE_BASE];
        ++irq_depth;
        if (handler) handler();
        --irq_depth;
        lapic[0xb0/4] = 0;
    }

    if ((frame->cs & 3) == 3 && vec >= 32) {
        task_t *self = task_get_current();
        if (!self || !self->space) panic("Unexpected user interrupt");
        /* Never IRET from CPL0 to an invalid stack or instruction pointer.
         * A user can change RSP before either INT or a timer interrupt. */
        if (frame->cs != GDT_USER_CS || frame->ss != GDT_USER_DS ||
            frame->rsp < USER_BASE || frame->rsp >= USER_END ||
            frame->rip < USER_BASE || frame->rip >= USER_END) {
            if (vec < 48) pic_send_eoi((uint8_t)(vec - 32));
            sys_exit(141);
            panic("Invalid user return");
        }
        if (vec == SYSCALL_VECTOR) {
            self->syscall_frame = frame;
            interrupts_enable();
            frame->rax = syscall_dispatch(frame->rax, frame->rdi, frame->rsi, frame->rdx,
                                          frame->r10, frame->r8, frame->r9);
            interrupts_disable();
            self->syscall_frame = NULL;
            if (self->pending_signal) process_deliver_signal(self, frame);
            return;
        }
    }

    if (vec < 32) {
        if (vec == 14 && (frame->cs & 3) == 3) {
            uint64_t addr;
            __asm__ volatile ("mov %%cr2,%0" : "=r"(addr));
            task_t *t = task_get_current();
            if (t && frame->error_code == 7 && space_cow(t->space, addr)) return;
            if (t && (frame->error_code == 4 || frame->error_code == 6) &&
                space_grow_stack(t->space, addr, frame->rsp)) return;
        }
        handle_exception(frame);
    }

    if (vec >= 32 && vec < 48) {
        uint8_t irq = (uint8_t)(vec - 32);

        if (irq == 0) {
            pit_handle_irq();
        }

        if (irq_handlers[irq]) {
            ++irq_depth;
            irq_handlers[irq]();
            --irq_depth;
        }

        /* This stack may not return through IRET until a later quantum. */
        pic_send_eoi(irq);
        if (irq == 0) sched_tick();
        if ((frame->cs & 3) == 3) {
            task_t *self = task_get_current();
            if (self && self->pending_signal) process_deliver_signal(self, frame);
        }
        return;
    }
}
