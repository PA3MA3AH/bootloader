#ifndef ELF_H
#define ELF_H

#include "efi.h"

#define ELF64_MAGIC_0 0x7F
#define ELF64_MAGIC_1 'E'
#define ELF64_MAGIC_2 'L'
#define ELF64_MAGIC_3 'F'

#define ELFCLASS64 2
#define ELFDATA2LSB 1

#define ET_EXEC 2
#define ET_DYN  3

#define EM_X86_64 62

#define PT_NULL    0
#define PT_LOAD    1

#define PF_X 1
#define PF_W 2
#define PF_R 4
#define KERNEL_LINK_ADDRESS 0x01800000ULL
#define KERNEL_MAX_SIZE (64ULL << 20)

typedef struct {
    UINT8  e_ident[16];
    UINT16 e_type;
    UINT16 e_machine;
    UINT32 e_version;
    UINT64 e_entry;
    UINT64 e_phoff;
    UINT64 e_shoff;
    UINT32 e_flags;
    UINT16 e_ehsize;
    UINT16 e_phentsize;
    UINT16 e_phnum;
    UINT16 e_shentsize;
    UINT16 e_shnum;
    UINT16 e_shstrndx;
} ELF64_EHDR;

typedef struct {
    UINT32 p_type;
    UINT32 p_flags;
    UINT64 p_offset;
    UINT64 p_vaddr;
    UINT64 p_paddr;
    UINT64 p_filesz;
    UINT64 p_memsz;
    UINT64 p_align;
} ELF64_PHDR;

typedef struct {
    UINT64 image_base;
    UINT64 image_end;
    UINT64 entry_point;
    UINT64 loadable_segments;
    VOID *file_buffer;
} ELF_LOAD_RESULT;

typedef struct {
    EFI_PHYSICAL_ADDRESS phys_base;
    UINT64 size;
} INITRD_LOAD_RESULT;

EFI_STATUS prepare_kernel_elf(
    EFI_HANDLE image_handle,
    EFI_SYSTEM_TABLE *st,
    CHAR16 *kernel_path,
    ELF_LOAD_RESULT *result
);
void install_kernel_elf(EFI_SYSTEM_TABLE *, ELF_LOAD_RESULT *, UINT64 reserved_size);


EFI_STATUS start_efi_loader(EFI_HANDLE image, EFI_SYSTEM_TABLE *st,
                            EFI_HANDLE volume, CHAR16 *path);

EFI_STATUS load_linux_efi_from_path(
    EFI_HANDLE image_handle,
    EFI_SYSTEM_TABLE *st,
    CHAR16 *kernel_path
);

EFI_STATUS load_initrd_from_path(
    EFI_HANDLE image_handle,
    EFI_SYSTEM_TABLE *st,
    CHAR16 *initrd_path,
    INITRD_LOAD_RESULT *result
);

#endif
