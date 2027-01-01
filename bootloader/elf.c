#include "elf.h"

static UINTN StrLen(const CHAR16 *s) {
    UINTN i = 0;

    if (!s) {
        return 0;
    }

    while (s[i]) {
        i++;
    }

    return i;
}

static void memzero_local(VOID *ptr, UINTN size) {
    UINT8 *p = (UINT8*)ptr;

    for (UINTN i = 0; i < size; i++) {
        p[i] = 0;
    }
}

static void memcpy_local(VOID *dst, const VOID *src, UINTN size) {
    UINT8 *d = (UINT8*)dst;
    const UINT8 *s = (const UINT8*)src;

    for (UINTN i = 0; i < size; i++) {
        d[i] = s[i];
    }
}

static EFI_STATUS open_root_dir(
    EFI_HANDLE image_handle,
    EFI_SYSTEM_TABLE *st,
    EFI_FILE_PROTOCOL **out_root
) {
    EFI_LOADED_IMAGE_PROTOCOL *loaded_image = 0;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
    EFI_FILE_PROTOCOL *root = 0;

    if (!st || !st->BootServices || !out_root) {
        return EFI_INVALID_PARAMETER;
    }

    *out_root = 0;

    EFI_STATUS status = st->BootServices->HandleProtocol(
        image_handle,
        &EFI_LOADED_IMAGE_PROTOCOL_GUID,
        (VOID**)&loaded_image
    );

    if (status != EFI_SUCCESS || !loaded_image) {
        return status != EFI_SUCCESS ? status : EFI_LOAD_ERROR;
    }

    status = st->BootServices->HandleProtocol(
        loaded_image->DeviceHandle,
        &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID,
        (VOID**)&fs
    );

    if (status != EFI_SUCCESS || !fs) {
        return status != EFI_SUCCESS ? status : EFI_LOAD_ERROR;
    }

    status = fs->OpenVolume(fs, &root);
    if (status != EFI_SUCCESS || !root) {
        return status != EFI_SUCCESS ? status : EFI_LOAD_ERROR;
    }

    *out_root = root;
    return EFI_SUCCESS;
}

static EFI_STATUS get_file_size(
    EFI_SYSTEM_TABLE *st,
    EFI_FILE_PROTOCOL *file,
    UINT64 *out_file_size
) {
    UINTN info_size = 0;
    EFI_FILE_INFO *info = 0;

    if (!st || !st->BootServices || !file || !out_file_size) {
        return EFI_INVALID_PARAMETER;
    }

    *out_file_size = 0;

    EFI_STATUS status = file->GetInfo(file, &EFI_FILE_INFO_GUID, &info_size, 0);
    if (status != EFI_BUFFER_TOO_SMALL || info_size == 0) {
        return status;
    }

    status = st->BootServices->AllocatePool(EfiLoaderData, info_size, (VOID**)&info);
    if (status != EFI_SUCCESS || !info) {
        return status != EFI_SUCCESS ? status : EFI_OUT_OF_RESOURCES;
    }

    status = file->GetInfo(file, &EFI_FILE_INFO_GUID, &info_size, info);
    if (status != EFI_SUCCESS) {
        st->BootServices->FreePool(info);
        return status;
    }

    *out_file_size = info->FileSize;
    st->BootServices->FreePool(info);

    return EFI_SUCCESS;
}

static int validate_elf64(ELF64_EHDR *eh) {
    if (!eh) {
        return 0;
    }

    if (eh->e_ident[0] != ELF64_MAGIC_0 ||
        eh->e_ident[1] != ELF64_MAGIC_1 ||
        eh->e_ident[2] != ELF64_MAGIC_2 ||
        eh->e_ident[3] != ELF64_MAGIC_3) {
        return 0;
    }

    if (eh->e_ident[4] != ELFCLASS64) {
        return 0;
    }

    if (eh->e_ident[5] != ELFDATA2LSB) {
        return 0;
    }

    if (eh->e_machine != EM_X86_64) {
        return 0;
    }

    if (eh->e_phentsize != sizeof(ELF64_PHDR)) {
        return 0;
    }

    if (eh->e_type != ET_EXEC || eh->e_version != 1 || eh->e_ehsize != sizeof(*eh)) {
        return 0;
    }

    return 1;
}

EFI_STATUS prepare_kernel_elf(
    EFI_HANDLE image_handle,
    EFI_SYSTEM_TABLE *st,
    CHAR16 *kernel_path,
    ELF_LOAD_RESULT *result
) {
    if (!st || !st->BootServices || !kernel_path || !result) {
        return EFI_INVALID_PARAMETER;
    }

    result->image_base = 0;
    result->image_end = 0;
    result->entry_point = 0;
    result->loadable_segments = 0;

    EFI_FILE_PROTOCOL *root = 0;
    EFI_FILE_PROTOCOL *kernel = 0;

    EFI_STATUS status = open_root_dir(image_handle, st, &root);
    if (status != EFI_SUCCESS || !root) {
        return status;
    }

    status = root->Open(root, &kernel, kernel_path, EFI_FILE_MODE_READ, 0);
    if (status != EFI_SUCCESS || !kernel) {
        root->Close(root);
        return status != EFI_SUCCESS ? status : EFI_NOT_FOUND;
    }

    UINT64 file_size64 = 0;
    status = get_file_size(st, kernel, &file_size64);
    if (status != EFI_SUCCESS) {
        kernel->Close(kernel);
        root->Close(root);
        return status;
    }

    if (file_size64 < sizeof(ELF64_EHDR) || file_size64 > KERNEL_MAX_SIZE) {
        kernel->Close(kernel);
        root->Close(root);
        return EFI_LOAD_ERROR;
    }

    UINTN file_size = (UINTN)file_size64;
    VOID *file_buffer = 0;

    status = st->BootServices->AllocatePool(
        EfiLoaderData,
        file_size,
        &file_buffer
    );

    if (status != EFI_SUCCESS || !file_buffer) {
        kernel->Close(kernel);
        root->Close(root);
        return status != EFI_SUCCESS ? status : EFI_OUT_OF_RESOURCES;
    }

    UINTN read_size = file_size;
    status = kernel->Read(kernel, &read_size, file_buffer);

    kernel->Close(kernel);
    root->Close(root);

    if (status != EFI_SUCCESS || read_size != file_size) {
        st->BootServices->FreePool(file_buffer);
        return EFI_LOAD_ERROR;
    }

    ELF64_EHDR *eh = (ELF64_EHDR*)file_buffer;
    if (!validate_elf64(eh)) {
        st->BootServices->FreePool(file_buffer);
        return EFI_LOAD_ERROR;
    }

    if (eh->e_phoff < sizeof(*eh) || (eh->e_phoff & 7) || eh->e_phoff > file_size64 ||
        eh->e_phnum > 128 || eh->e_phnum > (file_size64 - eh->e_phoff) / sizeof(ELF64_PHDR)) {
        st->BootServices->FreePool(file_buffer);
        return EFI_LOAD_ERROR;
    }

    ELF64_PHDR *phdrs = (ELF64_PHDR*)((UINT8*)file_buffer + eh->e_phoff);

    UINT64 low = ~0ULL;
    UINT64 high = 0;
    UINT64 segments = 0;
    int executable = 0;

    for (UINT16 i = 0; i < eh->e_phnum; i++) {
        ELF64_PHDR *ph = &phdrs[i];

        if (ph->p_type != PT_LOAD) continue;
        if (ph->p_offset > file_size64 || ph->p_filesz > file_size64 - ph->p_offset ||
            ph->p_filesz > ph->p_memsz || ph->p_paddr != ph->p_vaddr ||
            ph->p_paddr < KERNEL_LINK_ADDRESS ||
            ph->p_paddr >= KERNEL_LINK_ADDRESS + KERNEL_MAX_SIZE ||
            ph->p_memsz > KERNEL_LINK_ADDRESS + KERNEL_MAX_SIZE - ph->p_paddr) {
            st->BootServices->FreePool(file_buffer);
            return EFI_LOAD_ERROR;
        }
        if (!ph->p_memsz) continue;
        for (UINT16 j = 0; j < i; ++j) {
            ELF64_PHDR *prev = phdrs + j;
            if (prev->p_type == PT_LOAD && prev->p_memsz &&
                prev->p_paddr < ph->p_paddr + ph->p_memsz &&
                ph->p_paddr < prev->p_paddr + prev->p_memsz) {
                st->BootServices->FreePool(file_buffer);
                return EFI_LOAD_ERROR;
            }
        }
        if ((ph->p_flags & PF_X) && eh->e_entry >= ph->p_paddr &&
            eh->e_entry - ph->p_paddr < ph->p_filesz) executable = 1;

        if (ph->p_paddr < low) {
            low = ph->p_paddr;
        }

        if (ph->p_paddr + ph->p_memsz > high) {
            high = ph->p_paddr + ph->p_memsz;
        }

        segments++;
    }

    if (!segments || !executable || low != KERNEL_LINK_ADDRESS) {
        st->BootServices->FreePool(file_buffer);
        return EFI_LOAD_ERROR;
    }

    result->image_base = low;
    result->image_end = high;
    result->entry_point = eh->e_entry;
    result->loadable_segments = segments;
    result->file_buffer = file_buffer;
    return EFI_SUCCESS;
}

/* Keep the validated snapshot allocated while planning the memory map.
 * The firmware cannot allocate its pages to the destination as well. */
void install_kernel_elf(EFI_SYSTEM_TABLE *st, ELF_LOAD_RESULT *result, UINT64 reserved_size) {
    VOID *file_buffer = result->file_buffer;
    ELF64_EHDR *eh = file_buffer;
    ELF64_PHDR *phdrs = (ELF64_PHDR*)((UINT8*)file_buffer + eh->e_phoff);
    memzero_local((VOID*)(UINTN)result->image_base, (UINTN)reserved_size);

    for (UINT16 i = 0; i < eh->e_phnum; i++) {
        ELF64_PHDR *ph = &phdrs[i];

        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) {
            continue;
        }

        VOID *src = (UINT8*)file_buffer + ph->p_offset;
        VOID *dst = (VOID*)(UINTN)ph->p_paddr;

        if (ph->p_filesz > 0) {
            memcpy_local(dst, src, (UINTN)ph->p_filesz);
        }

    }
    st->BootServices->FreePool(file_buffer);
    result->file_buffer = 0;
}

/* --------------------------------------------------------------------------
 * Linux EFI stub loader
 * -------------------------------------------------------------------------- */

#define EFI_DP_TYPE_END                 0x7F
#define EFI_DP_SUBTYPE_END_ENTIRE       0xFF
#define EFI_DP_TYPE_MEDIA               0x04
#define EFI_DP_SUBTYPE_MEDIA_FILEPATH   0x04

static UINTN char16_len_local(const CHAR16 *s) {
    UINTN n = 0;

    if (!s) {
        return 0;
    }

    while (s[n]) {
        n++;
    }

    return n;
}

static UINTN device_path_node_len(const EFI_DEVICE_PATH_PROTOCOL *node) {
    return (UINTN)node->Length[0] | ((UINTN)node->Length[1] << 8);
}

static int device_path_is_end(const EFI_DEVICE_PATH_PROTOCOL *node) {
    return node->Type == EFI_DP_TYPE_END &&
           node->SubType == EFI_DP_SUBTYPE_END_ENTIRE;
}

static UINTN device_path_size_with_end(const EFI_DEVICE_PATH_PROTOCOL *path) {
    UINTN total = 0;
    const EFI_DEVICE_PATH_PROTOCOL *node = path;

    if (!path) {
        return 0;
    }

    for (;;) {
        UINTN len = device_path_node_len(node);
        if (len < sizeof(EFI_DEVICE_PATH_PROTOCOL)) {
            return 0;
        }

        total += len;

        if (device_path_is_end(node)) {
            break;
        }

        node = (const EFI_DEVICE_PATH_PROTOCOL*)((const UINT8*)node + len);
    }

    return total;
}

static EFI_STATUS build_file_device_path(
    EFI_SYSTEM_TABLE *st,
    EFI_HANDLE volume,
    CHAR16 *kernel_path,
    EFI_DEVICE_PATH_PROTOCOL **out_path
) {
    EFI_DEVICE_PATH_PROTOCOL *parent_path = 0;
    EFI_STATUS status;
    UINTN parent_size;
    UINTN parent_without_end;
    UINTN path_chars;
    UINTN file_node_size;
    UINTN end_node_size;
    UINTN total_size;
    UINT8 *buffer = 0;
    EFI_DEVICE_PATH_PROTOCOL *file_node;
    EFI_DEVICE_PATH_PROTOCOL *end_node;
    CHAR16 *dst_name;

    if (!st || !st->BootServices || !volume || !kernel_path || !out_path) {
        return EFI_INVALID_PARAMETER;
    }

    *out_path = 0;

    status = st->BootServices->HandleProtocol(
        volume,
        &EFI_DEVICE_PATH_PROTOCOL_GUID,
        (VOID**)&parent_path
    );

    if (status != EFI_SUCCESS || !parent_path) {
        return status != EFI_SUCCESS ? status : EFI_LOAD_ERROR;
    }

    parent_size = device_path_size_with_end(parent_path);
    if (parent_size < sizeof(EFI_DEVICE_PATH_PROTOCOL)) {
        return EFI_LOAD_ERROR;
    }

    parent_without_end = parent_size - sizeof(EFI_DEVICE_PATH_PROTOCOL);
    path_chars = char16_len_local(kernel_path);

    file_node_size =
        sizeof(EFI_DEVICE_PATH_PROTOCOL) +
        ((path_chars + 1) * sizeof(CHAR16));

    end_node_size = sizeof(EFI_DEVICE_PATH_PROTOCOL);
    total_size = parent_without_end + file_node_size + end_node_size;

    status = st->BootServices->AllocatePool(EfiLoaderData, total_size, (VOID**)&buffer);
    if (status != EFI_SUCCESS || !buffer) {
        return status != EFI_SUCCESS ? status : EFI_OUT_OF_RESOURCES;
    }

    memcpy_local(buffer, parent_path, parent_without_end);

    file_node = (EFI_DEVICE_PATH_PROTOCOL*)(buffer + parent_without_end);
    file_node->Type = EFI_DP_TYPE_MEDIA;
    file_node->SubType = EFI_DP_SUBTYPE_MEDIA_FILEPATH;
    file_node->Length[0] = (UINT8)(file_node_size & 0xFF);
    file_node->Length[1] = (UINT8)((file_node_size >> 8) & 0xFF);

    dst_name = (CHAR16*)((UINT8*)file_node + sizeof(EFI_DEVICE_PATH_PROTOCOL));
    for (UINTN i = 0; i < path_chars; i++) {
        dst_name[i] = kernel_path[i];
    }
    dst_name[path_chars] = 0;

    end_node = (EFI_DEVICE_PATH_PROTOCOL*)((UINT8*)file_node + file_node_size);
    end_node->Type = EFI_DP_TYPE_END;
    end_node->SubType = EFI_DP_SUBTYPE_END_ENTIRE;
    end_node->Length[0] = (UINT8)(end_node_size & 0xFF);
    end_node->Length[1] = (UINT8)((end_node_size >> 8) & 0xFF);

    *out_path = (EFI_DEVICE_PATH_PROTOCOL*)buffer;
    return EFI_SUCCESS;
}

static EFI_STATUS start_image(EFI_HANDLE image, EFI_SYSTEM_TABLE *st,
                              EFI_HANDLE volume, CHAR16 *path, CHAR16 *options) {
    EFI_BOOT_SERVICES *bs = st->BootServices;
    EFI_DEVICE_PATH_PROTOCOL *device_path = 0;
    EFI_STATUS status = build_file_device_path(st, volume, path, &device_path);
    if (status != EFI_SUCCESS) return status;
    EFI_HANDLE child = 0;
    status = bs->LoadImage(0, image, device_path, 0, 0, &child);
    bs->FreePool(device_path);
    if (status != EFI_SUCCESS || !child) {
        if (child) bs->UnloadImage(child);
        return status ? status : EFI_LOAD_ERROR;
    }
    if (options) {
        EFI_LOADED_IMAGE_PROTOCOL *loaded = 0;
        status = bs->HandleProtocol(child, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (VOID **)&loaded);
        if (status || !loaded) {
            bs->UnloadImage(child);
            return status ? status : EFI_LOAD_ERROR;
        }
        loaded->LoadOptions = options;
        loaded->LoadOptionsSize = (UINT32)((StrLen(options) + 1) * sizeof(CHAR16));
    }
    return bs->StartImage(child, 0, 0);
}

EFI_STATUS start_efi_loader(EFI_HANDLE image, EFI_SYSTEM_TABLE *st,
                            EFI_HANDLE volume, CHAR16 *path) {
    return start_image(image, st, volume, path, 0);
}

EFI_STATUS load_linux_efi_from_path(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *st,
                                    CHAR16 *kernel_path) {
    EFI_LOADED_IMAGE_PROTOCOL *self = 0;
    EFI_STATUS status = st->BootServices->HandleProtocol(
        image_handle, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (VOID **)&self);
    if (status || !self) return status ? status : EFI_LOAD_ERROR;
    /*
     * Current QEMU disk order:
     *   /dev/sda = disk.img   (FAT32 test disk)
     *   /dev/sdb = esp.img    (EFI System Partition)
     *   /dev/sdc = root.img   (Arch ext4 rootfs)
     */
    static CHAR16 *cmdline =
        L"initrd=\\EFI\\COREFORGE\\KERNELS\\initramfs-linux.img root=/dev/sdc rw console=ttyS0 loglevel=7";

    return start_image(image_handle, st, self->DeviceHandle, kernel_path, cmdline);
}

/* --------------------------------------------------------------------------
 * Initrd / initramfs loader
 * -------------------------------------------------------------------------- */

EFI_STATUS load_initrd_from_path(
    EFI_HANDLE image_handle,
    EFI_SYSTEM_TABLE *st,
    CHAR16 *initrd_path,
    INITRD_LOAD_RESULT *result
) {
    if (!st || !st->BootServices || !initrd_path || !result) {
        return EFI_INVALID_PARAMETER;
    }

    result->phys_base = 0;
    result->size = 0;

    if (initrd_path[0] == 0) {
        return EFI_NOT_FOUND;
    }

    EFI_FILE_PROTOCOL *root = 0;
    EFI_FILE_PROTOCOL *file = 0;

    EFI_STATUS status = open_root_dir(image_handle, st, &root);
    if (status != EFI_SUCCESS || !root) {
        return status;
    }

    status = root->Open(root, &file, initrd_path, EFI_FILE_MODE_READ, 0);
    if (status != EFI_SUCCESS || !file) {
        root->Close(root);
        return status != EFI_SUCCESS ? status : EFI_NOT_FOUND;
    }

    UINT64 file_size64 = 0;
    status = get_file_size(st, file, &file_size64);
    if (status != EFI_SUCCESS) {
        file->Close(file);
        root->Close(root);
        return status;
    }

    if (file_size64 == 0) {
        file->Close(file);
        root->Close(root);
        return EFI_LOAD_ERROR;
    }

    UINTN page_count = (UINTN)((file_size64 + 0xFFF) / 0x1000);
    EFI_PHYSICAL_ADDRESS phys = 0;

    status = st->BootServices->AllocatePages(
        AllocateAnyPages,
        EfiLoaderData,
        page_count,
        &phys
    );

    if (status != EFI_SUCCESS) {
        file->Close(file);
        root->Close(root);
        return status;
    }

    UINTN read_size = (UINTN)file_size64;
    status = file->Read(file, &read_size, (VOID*)(UINTN)phys);

    file->Close(file);
    root->Close(root);

    if (status != EFI_SUCCESS || read_size != (UINTN)file_size64) {
        return EFI_LOAD_ERROR;
    }

    result->phys_base = phys;
    result->size = file_size64;

    return EFI_SUCCESS;
}
