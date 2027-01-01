#ifndef INTERRUPTS_H
#define INTERRUPTS_H

#include <stddef.h>
#include <stdint.h>
#include "console.h"

/* Low to high addresses at the RSP passed by isr_common_stub.
 * PUSH_REGS pushes RAX last. FXSAVE lives below this frame. */
typedef struct {
    uint64_t rax, rbx, rcx, rdx, rbp, rdi, rsi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;

    uint64_t vector;
    uint64_t error_code;

    /* 64-bit interrupt gates save SS:RSP even without a privilege change. */
    uint64_t rip, cs, rflags, rsp, ss;
} INTERRUPT_FRAME;

_Static_assert(offsetof(INTERRUPT_FRAME, rax) == 0 &&
               offsetof(INTERRUPT_FRAME, r15) == 112 &&
               offsetof(INTERRUPT_FRAME, vector) == 120 &&
               offsetof(INTERRUPT_FRAME, error_code) == 128 &&
               offsetof(INTERRUPT_FRAME, rip) == 136 &&
               offsetof(INTERRUPT_FRAME, rsp) == 160 &&
               sizeof(INTERRUPT_FRAME) == 176, "x86-64 ISR stack layout");

typedef void (*irq_handler_t)(void);

/* Syscall frame of the current INT 0x80 dispatch, valid inside handlers. */
INTERRUPT_FRAME *interrupt_current_frame(void);
/* Saved user FXSAVE64 image belonging to an isr_common_stub frame. */
const void *interrupt_frame_fx(const INTERRUPT_FRAME *frame);
void interrupt_reset_frame_fx(INTERRUPT_FRAME *frame);

void interrupts_set_console(CONSOLE *con);
void interrupts_init(void);
void interrupts_enable(void);
void interrupts_disable(void);

/* Nestable critical sections on the single boot CPU. */
static inline uint64_t irq_save(void) {
    uint64_t flags;
    __asm__ volatile ("pushfq; cli; popq %0" : "=r"(flags) :: "memory");
    return flags;
}

static inline void irq_restore(uint64_t flags) {
    if (flags & (1ULL << 9)) __asm__ volatile ("sti" ::: "memory");
}

void irq_register_handler(uint8_t irq, irq_handler_t handler);
void irq_unregister_handler(uint8_t irq);
int irq_in_handler(void);
int irq_message(irq_handler_t handler, uint32_t *target);

/* Backward-compatible IRQ mask helpers. */
void irq_mask(uint8_t irq);
void irq_unmask(uint8_t irq);

/* Backward-compatible timer API. */
void timer_init(uint32_t hz);
void timer_start(uint32_t hz);
void timer_stop(void);
uint64_t timer_ticks(void);
uint32_t timer_hz(void);

void interrupt_dispatch(INTERRUPT_FRAME *frame);

#endif
