#ifndef MEMORY_MAP_H
#define MEMORY_MAP_H

#include <stdint.h>
#include "../common/bootinfo.h"
#include "console.h"

/* Firmware can append fields: always step by memory_descriptor_size. */
typedef struct {
    uint32_t type;
    uint32_t pad;
    uint64_t physical_start;
    uint64_t virtual_start;
    uint64_t number_of_pages;
    uint64_t attribute;
} KERNEL_EFI_MEMORY_DESCRIPTOR;

#define EFI_LOADER_CODE           1
#define EFI_LOADER_DATA           2
#define EFI_CONVENTIONAL_MEMORY   7
#define EFI_ACPI_RECLAIM_MEMORY   9
#define EFI_ACPI_MEMORY_NVS      10

static inline const KERNEL_EFI_MEMORY_DESCRIPTOR *
memory_descriptor(const BOOT_INFO *info, uint64_t i) {
    return (const KERNEL_EFI_MEMORY_DESCRIPTOR *)(uintptr_t)
        (info->memory_map + i * info->memory_descriptor_size);
}

int memory_map_valid(const BOOT_INFO *info);
const char *memory_type_name(uint32_t type);
void dump_memory_map(CONSOLE *con, BOOT_INFO *boot_info);

#endif
