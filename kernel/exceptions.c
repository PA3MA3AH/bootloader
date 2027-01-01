#include "exceptions.h"
#include "klog.h"
#include "panic.h"
#include "crashlog.h"
#include "sched.h"
#include "syscall.h"
#include <stdint.h>
#include <stddef.h>

static CONSOLE *g_console = 0;

static uint64_t read_cr2(void) {
    uint64_t value;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(value));
    return value;
}

static const char *exception_name(uint64_t vec) {
    switch (vec) {
        case 14: return "Page Fault";
        case 13: return "General Protection Fault";
        case 6:  return "Invalid Opcode";
        case 0:  return "Divide Error";
        case 3:  return "Breakpoint";
        case 8:  return "Double Fault";
        default: return "Unknown Exception";
    }
}

static void dump_page_fault_details(uint64_t error_code, uint64_t cr2) {
    if (!g_console) return;

    console_printf(g_console, "\n=== PAGE FAULT ANALYSIS ===\n");
    console_printf(g_console, "fault addr (CR2): %p\n", (void*)cr2);

    console_printf(g_console, "type: ");

    if (error_code & 0x1)
        console_printf(g_console, "protection violation");
    else
        console_printf(g_console, "non-present page");

    console_printf(g_console, "\naccess: ");

    if (error_code & 0x2)
        console_printf(g_console, "write");
    else
        console_printf(g_console, "read");

    console_printf(g_console, "\nmode: ");

    if (error_code & 0x4)
        console_printf(g_console, "user");
    else
        console_printf(g_console, "kernel");

    if (error_code & 0x8)
        console_printf(g_console, "\nRSVD bit violation");

    if (error_code & 0x10)
        console_printf(g_console, "\ninstruction fetch");

    console_printf(g_console, "\n===========================\n");

    crashlog_set_action("page fault", "invalid memory access");
}

static void analyze_common_faults(uint64_t addr) {
    if (!g_console) return;

    if (addr == 0) {
        console_printf(g_console, "HINT: NULL pointer dereference\n");
    }

    if (addr < 0x1000) {
        console_printf(g_console, "HINT: low memory access (likely bug)\n");
    }

    if (addr >= 0x80000000ULL && addr < 0x100000000ULL) {
        console_printf(g_console, "HINT: high memory (MMIO / framebuffer?)\n");
    }
}

void exceptions_set_console(CONSOLE *con) {
    g_console = con;
}

__attribute__((noreturn))
void handle_exception(INTERRUPT_FRAME *frame) {
    /* Capture the fault address before logging can disturb CR2. */
    uint64_t addr = frame && frame->vector == 14 ? read_cr2() : 0;

    /* NMI, double fault and machine check are system-wide failures. */
    if (frame && (frame->cs & 3) == 3 && frame->vector != 2 &&
        frame->vector != 8 && frame->vector != 18) {
        task_t *self = task_get_current();
        if (self && self->space) {
            klog_user_fault(frame->vector);
            klog(exception_name(frame->vector));
            if (g_console)
                console_printf(g_console, "\n[user %u] %s (%u) rip=%p error=%p cr2=%p\n",
                               self->tid, exception_name(frame->vector), (unsigned)frame->vector,
                               (void *)frame->rip, (void *)frame->error_code, (void *)addr);
            sys_exit(128 + frame->vector);
            panic("User exception: task exit returned");
        }
    }

    panic_set_stage("cpu exception");

    if (!frame) {
        panic("NULL exception frame");
    }

    uint64_t vec = frame->vector;

    if (g_console) {
        console_printf(g_console, "\n*** CPU EXCEPTION ***\n");
        console_printf(g_console, "vector: %u\n", (unsigned int)vec);
        console_printf(g_console, "name:   %s\n", exception_name(vec));

        console_printf(g_console, "rip:    %p\n", (void*)frame->rip);
        console_printf(g_console, "rsp:    %p\n", (void*)frame->rsp);
        console_printf(g_console, "rbp:    %p\n", (void*)frame->rbp);
        console_printf(g_console, "cs: %x  ss: %x  rflags: %p\n",
                       (unsigned)frame->cs, (unsigned)frame->ss, (void*)frame->rflags);
        console_printf(g_console, "error:  %p\n", (void*)frame->error_code);
    }

    if (vec == 14) {
        dump_page_fault_details(frame->error_code, addr);
        analyze_common_faults(addr);

        panicf("PAGE FAULT at %p", (void*)addr);
    }

    panicf("Unhandled CPU exception %u (%s)",
           (unsigned int)vec,
           exception_name(vec));
}
