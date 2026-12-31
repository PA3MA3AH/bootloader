#include "vmm.h"
#include "pmm.h"
#include "panic.h"
#include "memory_map.h"
#include "interrupts.h"

#define PAGE_SIZE_4K   0x1000ULL
#define PAGE_SIZE_2M   0x200000ULL
#define ENTRIES_PER_PT 512ULL
#define VMM_LARGE      (1ULL << 7)
#define VMM_ADDR_MASK_4K 0x000FFFFFFFFFF000ULL
#define VMM_ADDR_MASK_2M 0x000FFFFFFFE00000ULL
#define LOW_END          (1ULL << 32)

static uint64_t *g_pml4 = 0;
static int nx;

int vmm_has_nx(void) { return nx; }

static void enable_protection(void) {
    uint64_t cr0;
    __asm__ volatile ("mov %%cr0,%0" : "=r"(cr0));
    __asm__ volatile ("mov %0,%%cr0" :: "r"(cr0 | (1ULL << 16)) : "memory");
    uint32_t a, b, c, d;
    __asm__ volatile ("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000001U));
    if (!(d & (1U << 20))) return;
    __asm__ volatile ("rdmsr" : "=a"(a), "=d"(d) : "c"(0xc0000080U));
    __asm__ volatile ("wrmsr" :: "a"(a | (1U << 11)), "d"(d), "c"(0xc0000080U) : "memory");
    nx = 1;
}

uint64_t vmm_kernel_root(void) {
    return (uintptr_t)g_pml4;
}

static inline void write_cr3(uint64_t val) {
    __asm__ volatile("mov %0, %%cr3" :: "r"(val) : "memory");
}

/* PAT slot 4 (bit 7 on a 4 KiB leaf) is reserved for the GOP aperture.
 * Neither ordinary RAM nor device MMIO uses this slot. Single CPU, IF=0. */
static uint64_t framebuffer_flags(void) {
    uint32_t a,b,c,d;
    __asm__ volatile ("cpuid" : "=a"(a),"=b"(b),"=c"(c),"=d"(d) : "a"(1));
    if (!(d & (1u<<16))) return VMM_WRITE | VMM_PCD | VMM_PWT;
    __asm__ volatile ("rdmsr" : "=a"(a),"=d"(d) : "c"(0x277u));
    if ((d & 255) != 1) {
        uint64_t cr0, cr4;
        __asm__ volatile ("mov %%cr0,%0; mov %%cr4,%1" : "=r"(cr0),"=r"(cr4));
        uint64_t uncached = (cr0 | (1ULL<<30)) & ~(1ULL<<29);
        __asm__ volatile ("mov %0,%%cr0; wbinvd; mov %1,%%cr4" ::
                          "r"(uncached),"r"(cr4 & ~(1ULL<<7)) : "memory");
        write_cr3((uintptr_t)g_pml4);
        __asm__ volatile ("wrmsr; wbinvd" ::
                          "a"(a),"d"((d & ~255u) | 1),"c"(0x277u) : "memory");
        write_cr3((uintptr_t)g_pml4);
        __asm__ volatile ("mov %0,%%cr4; mov %1,%%cr0" :: "r"(cr4),"r"(cr0) : "memory");
    }
    return VMM_WRITE | (1ULL<<7);
}

static inline void invlpg(uint64_t addr) {
    __asm__ volatile("invlpg (%0)" :: "r"(addr) : "memory");
}

static uint64_t *alloc_table_zeroed(void) {
    uint64_t *tbl = (uint64_t*)pmm_alloc_page();
    if (!tbl) {
        panic("VMM: out of memory allocating page table");
    }

    for (uint64_t i = 0; i < ENTRIES_PER_PT; i++) {
        tbl[i] = 0;
    }

    return tbl;
}

static uint64_t table_entry_flags(uint64_t flags) {
    uint64_t out = VMM_PRESENT;

    if (flags & VMM_WRITE) out |= VMM_WRITE;
    /* PWT/PCD on a non-leaf control caching of the table itself. */

    return out;
}

static uint64_t *entry_to_table(uint64_t entry) {
    return (uint64_t*)(uintptr_t)(entry & VMM_ADDR_MASK_4K);
}

static uint64_t *get_or_create_table(uint64_t *table, uint64_t index, uint64_t flags) {
    if (!(table[index] & VMM_PRESENT)) {
        uint64_t *new_table = alloc_table_zeroed();
        table[index] = ((uint64_t)(uintptr_t)new_table & VMM_ADDR_MASK_4K) | table_entry_flags(flags | VMM_WRITE);
    }

    return entry_to_table(table[index]);
}

static void split_large_pde(uint64_t *pd, uint64_t pd_index) {
    uint64_t entry = pd[pd_index];

    if (!(entry & VMM_PRESENT)) {
        panic("VMM: split_large_pde on non-present entry");
    }

    if (!(entry & VMM_LARGE)) {
        return;
    }

    uint64_t base  = entry & VMM_ADDR_MASK_2M;
    uint64_t flags = entry & ~VMM_ADDR_MASK_2M;
    uint64_t *pt   = alloc_table_zeroed();

    uint64_t pte_flags = flags & ~VMM_LARGE;

    for (uint64_t i = 0; i < ENTRIES_PER_PT; i++) {
        uint64_t phys = base + i * PAGE_SIZE_4K;
        pt[i] = (phys & VMM_ADDR_MASK_4K) | (pte_flags & ~VMM_LARGE);
    }

    pd[pd_index] = ((uint64_t)(uintptr_t)pt & VMM_ADDR_MASK_4K) | table_entry_flags(flags | VMM_WRITE);
}

static void map_4k(uint64_t virt, uint64_t phys, uint64_t flags) {
    uint64_t pml4_i = (virt >> 39) & 0x1FFULL;
    uint64_t pdpt_i = (virt >> 30) & 0x1FFULL;
    uint64_t pd_i   = (virt >> 21) & 0x1FFULL;
    uint64_t pt_i   = (virt >> 12) & 0x1FFULL;

    uint64_t *pdpt = get_or_create_table(g_pml4, pml4_i, flags);
    uint64_t *pd   = get_or_create_table(pdpt, pdpt_i, flags);

    if ((pd[pd_i] & VMM_PRESENT) && (pd[pd_i] & VMM_LARGE)) {
        split_large_pde(pd, pd_i);
    }

    uint64_t *pt = get_or_create_table(pd, pd_i, flags);
    pt[pt_i] = (phys & VMM_ADDR_MASK_4K) | (flags | VMM_PRESENT);
}

/* Build a page-aligned half-open range under the firmware's current CR3.
 * Use small pages at descriptor edges so we never round into a RAM hole. */
static void identity_range(uint64_t addr, uint64_t end) {
    if (end > BOOT_IDENTITY_LIMIT) panic("VMM: RAM outside lower canonical half");
    while (addr < end) {
        if ((addr & (PAGE_SIZE_2M - 1)) || end - addr < PAGE_SIZE_2M) {
            map_4k(addr, addr, VMM_WRITE);
            addr += PAGE_SIZE_4K;
            continue;
        }
        uint64_t *pdpt = get_or_create_table(g_pml4, addr >> 39, VMM_WRITE);
        uint64_t *pd = get_or_create_table(pdpt, (addr >> 30) & 511, VMM_WRITE);
        pd[(addr >> 21) & 511] = addr | VMM_PRESENT | VMM_WRITE | VMM_LARGE;
        addr += PAGE_SIZE_2M;
    }
}

void vmm_init(const BOOT_INFO *info) {
    if (!memory_map_valid(info) || !pmm_managed_pages())
        panic("VMM: invalid memory map or PMM unavailable");
    g_pml4 = alloc_table_zeroed();
    /* Keep the existing low kernel, VGA, PCI and MMIO mappings. Above
     * 4 GiB follow the same final UEFI descriptors as the allocator. */
    identity_range(0, LOW_END);
    uint64_t count = info->memory_map_size / info->memory_descriptor_size;
    for (uint64_t i = 0; i < count; ++i) {
        const KERNEL_EFI_MEMORY_DESCRIPTOR *d = memory_descriptor(info, i);
        if (d->type != EFI_CONVENTIONAL_MEMORY &&
            d->type != EFI_LOADER_CODE && d->type != EFI_LOADER_DATA &&
            d->type != EFI_ACPI_RECLAIM_MEMORY && d->type != EFI_ACPI_MEMORY_NVS)
            continue;
        uint64_t end = d->physical_start + d->number_of_pages * PAGE_SIZE_4K;
        if (end <= LOW_END || !d->number_of_pages) continue;
        identity_range(d->physical_start < LOW_END ? LOW_END : d->physical_start, end);
    }

    /* GOP memory may be a high PCI BAR absent from the UEFI RAM map. */
    uint64_t fb = info->framebuffer_base;
    if (fb >= BOOT_IDENTITY_LIMIT || info->framebuffer_size > BOOT_IDENTITY_LIMIT - fb)
        panic("VMM: invalid framebuffer range");
    uint64_t fb_end = fb + info->framebuffer_size;
    if (info->framebuffer_size) {
        uint64_t flags = framebuffer_flags();
        for (uint64_t page = fb & VMM_ADDR_MASK_4K; page < fb_end; page += PAGE_SIZE_4K)
            map_4k(page, page, flags);
    }
    write_cr3((uintptr_t)g_pml4);
    enable_protection();
}

void vmm_map_page(uint64_t virt, uint64_t phys, uint64_t flags) {
    uint64_t state = irq_save();
    map_4k(virt, phys, flags & ~VMM_USER);
    invlpg(virt);
    irq_restore(state);
}

static void unmap_4k(uint64_t virt) {
    uint64_t pml4_i = (virt >> 39) & 0x1FFULL;
    uint64_t pdpt_i = (virt >> 30) & 0x1FFULL;
    uint64_t pd_i   = (virt >> 21) & 0x1FFULL;
    uint64_t pt_i   = (virt >> 12) & 0x1FFULL;

    if (!(g_pml4[pml4_i] & VMM_PRESENT)) {
        return;
    }

    uint64_t *pdpt = entry_to_table(g_pml4[pml4_i]);
    if (!(pdpt[pdpt_i] & VMM_PRESENT)) {
        return;
    }

    uint64_t *pd = entry_to_table(pdpt[pdpt_i]);
    if (!(pd[pd_i] & VMM_PRESENT)) {
        return;
    }

    if (pd[pd_i] & VMM_LARGE) {
        split_large_pde(pd, pd_i);
    }

    uint64_t *pt = entry_to_table(pd[pd_i]);
    pt[pt_i] = 0;
    invlpg(virt);
}

void vmm_unmap_page(uint64_t virt) {
    uint64_t state = irq_save();
    unmap_4k(virt);
    irq_restore(state);
}

uint64_t vmm_translate(uint64_t virt) {
    uint64_t pml4_i = (virt >> 39) & 0x1FFULL;
    uint64_t pdpt_i = (virt >> 30) & 0x1FFULL;
    uint64_t pd_i   = (virt >> 21) & 0x1FFULL;
    uint64_t pt_i   = (virt >> 12) & 0x1FFULL;

    if (!g_pml4 || !(g_pml4[pml4_i] & VMM_PRESENT)) {
        return 0;
    }

    uint64_t *pdpt = entry_to_table(g_pml4[pml4_i]);
    if (!(pdpt[pdpt_i] & VMM_PRESENT)) {
        return 0;
    }

    uint64_t *pd = entry_to_table(pdpt[pdpt_i]);
    if (!(pd[pd_i] & VMM_PRESENT)) {
        return 0;
    }

    if (pd[pd_i] & VMM_LARGE) {
        return (pd[pd_i] & VMM_ADDR_MASK_2M) | (virt & (PAGE_SIZE_2M - 1));
    }

    uint64_t *pt = entry_to_table(pd[pd_i]);
    if (!(pt[pt_i] & VMM_PRESENT)) {
        return 0;
    }

    return (pt[pt_i] & VMM_ADDR_MASK_4K) | (virt & (PAGE_SIZE_4K - 1));
}

void vmm_map_range(uint64_t virt, uint64_t phys, uint64_t size, uint64_t flags) {
    if (size == 0) {
        return;
    }

    if (size - 1 > UINT64_MAX - virt || size - 1 > UINT64_MAX - phys)
        panic("VMM: range overflow");
    uint64_t last = (virt + size - 1) & ~(PAGE_SIZE_4K - 1);
    uint64_t cur_v = virt & ~(PAGE_SIZE_4K - 1);
    uint64_t cur_p = phys & VMM_ADDR_MASK_4K;

    for (;;) {
        vmm_map_page(cur_v, cur_p, flags);
        if (cur_v == last) break;
        cur_v += PAGE_SIZE_4K;
        cur_p += PAGE_SIZE_4K;
    }
}
