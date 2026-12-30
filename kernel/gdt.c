#include "gdt.h"
#include <stddef.h>

/* The long-mode TSS descriptor occupies two consecutive slots. */
typedef struct {
    gdt_entry_t segments[GDT_ENTRY_TSS];
    tss_entry_t tss_desc;
} gdt_table_t;

_Static_assert(sizeof(gdt_entry_t) == 8 && sizeof(tss_entry_t) == 16, "GDT descriptor sizes");
_Static_assert(offsetof(gdt_table_t, tss_desc) == GDT_TSS, "TSS selector");
_Static_assert(sizeof(gdt_table_t) == 56 && sizeof(gdt_ptr_t) == 10, "GDT layout");
_Static_assert(sizeof(tss_t) == 104 && offsetof(tss_t, rsp0) == 4 &&
               offsetof(tss_t, iomap_base) == 102, "64-bit TSS layout");

/* Writable: the CPU sets the accessed bits and LTR marks the TSS busy. */
static _Alignas(16) gdt_table_t gdt = {
    .segments = {
        [GDT_ENTRY_KERNEL_CS] = { .limit_low = 0xffff, .access = 0x9a, .granularity = 0xaf },
        [GDT_ENTRY_KERNEL_DS] = { .limit_low = 0xffff, .access = 0x92, .granularity = 0xcf },
        [GDT_ENTRY_USER_CS]   = { .limit_low = 0xffff, .access = 0xfa, .granularity = 0xaf },
        [GDT_ENTRY_USER_DS]   = { .limit_low = 0xffff, .access = 0xf2, .granularity = 0xcf },
    },
    .tss_desc = { .limit_low = sizeof(tss_t) - 1 },
};

/* No I/O bitmap: its offset is beyond the TSS limit. */
static _Alignas(16) volatile tss_t tss = { .iomap_base = sizeof(tss_t) };

extern void gdt_load(const gdt_ptr_t *gdtr, uint64_t cs, uint64_t ds, uint64_t tr);

void gdt_init(uint64_t kernel_stack_top) {
    const uintptr_t base = (uintptr_t)&tss;
    const gdt_ptr_t gdtr = { .limit = sizeof(gdt) - 1, .base = (uintptr_t)&gdt };

    tss_set_kernel_stack(kernel_stack_top);
    gdt.tss_desc.base_low = (uint16_t)base;
    gdt.tss_desc.base_mid = (uint8_t)(base >> 16);
    gdt.tss_desc.base_high = (uint8_t)(base >> 24);
    gdt.tss_desc.base_upper = (uint32_t)(base >> 32);
    gdt.tss_desc.access = 0x89; /* Present, DPL 0, available 64-bit TSS. */

    gdt_load(&gdtr, GDT_KERNEL_CS, GDT_KERNEL_DS, GDT_TSS);
}

void tss_set_kernel_stack(uint64_t stack) {
    tss.rsp0 = stack;
}

uint64_t tss_kernel_stack(void) {
    return tss.rsp0;
}
