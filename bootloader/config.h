#ifndef CONFIG_H
#define CONFIG_H

#include "efi.h"

#define MAX_ENTRIES 8

typedef enum {
    BOOT_ENTRY_TYPE_ELF = 1,
    BOOT_ENTRY_TYPE_LINUX_EFI = 2,
    BOOT_ENTRY_TYPE_LOADER = 3,
} BOOT_ENTRY_TYPE;

typedef struct {
    BOOT_ENTRY_TYPE type;
    CHAR16 name[64];
    CHAR16 kernel_path[128];
    CHAR16 initrd_path[128];
    EFI_HANDLE volume;
    UINTN volume_number;
} BOOT_ENTRY;

typedef struct {
    UINTN entry_count;
    UINTN default_entry;
    UINTN timeout;
    BOOT_ENTRY entries[MAX_ENTRIES];
} BOOT_CONFIG;

/* Returns whether the user should be prompted. Always supplies a default. */
int prepare_boot_menu(
    EFI_HANDLE image,
    EFI_SYSTEM_TABLE *st,
    BOOT_CONFIG *config
);

#endif
