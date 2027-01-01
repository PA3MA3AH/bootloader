#include "config.h"

static void zero_config(BOOT_CONFIG *config) {
    UINT8 *p = (UINT8*)config;
    for (UINTN i = 0; i < sizeof(BOOT_CONFIG); i++) {
        p[i] = 0;
    }
}

static int ascii_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int ascii_is_digit(char c) {
    return c >= '0' && c <= '9';
}

static void ascii_to_char16(CHAR16 *dst, UINTN dst_cap, const char *src, UINTN src_len) {
    UINTN n = 0;

    if (dst_cap == 0) {
        return;
    }

    while (n + 1 < dst_cap && n < src_len && src[n] != '\0') {
        dst[n] = (CHAR16)(UINT8)src[n];
        n++;
    }

    dst[n] = 0;
}

static EFI_STATUS open_root_dir(
    EFI_HANDLE image_handle,
    EFI_SYSTEM_TABLE *st,
    EFI_FILE_PROTOCOL **out_root
) {
    EFI_LOADED_IMAGE_PROTOCOL *loaded_image = 0;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
    EFI_FILE_PROTOCOL *root = 0;

    EFI_STATUS status = st->BootServices->HandleProtocol(
        image_handle,
        &EFI_LOADED_IMAGE_PROTOCOL_GUID,
        (VOID**)&loaded_image
    );
    if (status != EFI_SUCCESS || !loaded_image) {
        return status;
    }

    status = st->BootServices->HandleProtocol(
        loaded_image->DeviceHandle,
        &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID,
        (VOID**)&fs
    );
    if (status != EFI_SUCCESS || !fs) {
        return status;
    }

    status = fs->OpenVolume(fs, &root);
    if (status != EFI_SUCCESS || !root) {
        return status;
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

    EFI_STATUS status = file->GetInfo(file, &EFI_FILE_INFO_GUID, &info_size, 0);
    if (status != EFI_BUFFER_TOO_SMALL || info_size == 0) {
        return status;
    }

    status = st->BootServices->AllocatePool(EfiLoaderData, info_size, (VOID**)&info);
    if (status != EFI_SUCCESS || !info) {
        return status;
    }

    status = file->GetInfo(file, &EFI_FILE_INFO_GUID, &info_size, info);
    if (status != EFI_SUCCESS) {
        return status;
    }

    *out_file_size = info->FileSize;
    return EFI_SUCCESS;
}

static int ascii_streq(const char *a, const char *b) {
    UINTN i = 0;

    while (a[i] && b[i]) {
        if (a[i] != b[i]) {
            return 0;
        }
        i++;
    }

    return a[i] == 0 && b[i] == 0;
}

static void char16_copy(CHAR16 *dst, UINTN dst_cap, const CHAR16 *src) {
    UINTN i = 0;

    if (!dst || dst_cap == 0) {
        return;
    }

    if (!src) {
        dst[0] = 0;
        return;
    }

    while (i + 1 < dst_cap && src[i]) {
        dst[i] = src[i];
        i++;
    }

    dst[i] = 0;
}

static int file_exists(EFI_FILE_PROTOCOL *root, CHAR16 *path) {
    EFI_FILE_PROTOCOL *file = 0;

    EFI_STATUS status = root->Open(
        root,
        &file,
        path,
        EFI_FILE_MODE_READ,
        0
    );

    if (status != EFI_SUCCESS || !file) {
        return 0;
    }

    file->Close(file);
    return 1;
}

static void trim_ascii_range(const char *buffer, UINTN *start, UINTN *end) {
    while (*start < *end && ascii_is_space(buffer[*start])) {
        (*start)++;
    }

    while (*end > *start && ascii_is_space(buffer[*end - 1])) {
        (*end)--;
    }
}

static EFI_STATUS parse_single_entry_cfg(
    EFI_SYSTEM_TABLE *st,
    EFI_FILE_PROTOCOL *file,
    BOOT_ENTRY *entry
) {
    UINT64 file_size64 = 0;
    EFI_STATUS status = get_file_size(st, file, &file_size64);

    if (status != EFI_SUCCESS) {
        return status;
    }

    if (file_size64 == 0 || file_size64 > 4096) {
        return EFI_INVALID_PARAMETER;
    }

    UINTN file_size = (UINTN)file_size64;
    char *buffer = 0;

    status = st->BootServices->AllocatePool(
        EfiLoaderData,
        file_size + 1,
        (VOID**)&buffer
    );

    if (status != EFI_SUCCESS || !buffer) {
        return status;
    }

    UINTN read_size = file_size;
    status = file->Read(file, &read_size, buffer);
    if (status != EFI_SUCCESS) {
        return status;
    }

    buffer[read_size] = 0;

    entry->type = BOOT_ENTRY_TYPE_ELF;
    entry->name[0] = 0;
    entry->kernel_path[0] = 0;
    entry->initrd_path[0] = 0;

    UINTN i = 0;

    while (i < read_size) {
        while (i < read_size && ascii_is_space(buffer[i])) {
            i++;
        }

        if (i >= read_size) {
            break;
        }

        if (buffer[i] == '#') {
            while (i < read_size && buffer[i] != '\n') {
                i++;
            }
            continue;
        }

        if (i + 5 <= read_size &&
            buffer[i+0] == 'n' &&
            buffer[i+1] == 'a' &&
            buffer[i+2] == 'm' &&
            buffer[i+3] == 'e' &&
            buffer[i+4] == '=') {

            i += 5;

            UINTN start = i;
            while (i < read_size && buffer[i] != '\r' && buffer[i] != '\n') {
                i++;
            }
            UINTN end = i;
            trim_ascii_range(buffer, &start, &end);

            if (end > start) {
                ascii_to_char16(entry->name, 64, &buffer[start], end - start);
            }

            continue;
        }

        if (i + 5 <= read_size &&
            buffer[i+0] == 't' &&
            buffer[i+1] == 'y' &&
            buffer[i+2] == 'p' &&
            buffer[i+3] == 'e' &&
            buffer[i+4] == '=') {

            i += 5;

            UINTN start = i;
            while (i < read_size && buffer[i] != '\r' && buffer[i] != '\n') {
                i++;
            }
            UINTN end = i;
            trim_ascii_range(buffer, &start, &end);

            char type_buf[32];
            UINTN n = 0;
            while (start + n < end && n + 1 < sizeof(type_buf)) {
                type_buf[n] = buffer[start + n];
                n++;
            }
            type_buf[n] = 0;

            if (ascii_streq(type_buf, "elf")) {
                entry->type = BOOT_ENTRY_TYPE_ELF;
            } else if (ascii_streq(type_buf, "linux-efi")) {
                entry->type = BOOT_ENTRY_TYPE_LINUX_EFI;
            }

            continue;
        }

        if (i + 7 <= read_size &&
            buffer[i+0] == 'k' &&
            buffer[i+1] == 'e' &&
            buffer[i+2] == 'r' &&
            buffer[i+3] == 'n' &&
            buffer[i+4] == 'e' &&
            buffer[i+5] == 'l' &&
            buffer[i+6] == '=') {

            i += 7;

            UINTN start = i;
            while (i < read_size && buffer[i] != '\r' && buffer[i] != '\n') {
                i++;
            }
            UINTN end = i;
            trim_ascii_range(buffer, &start, &end);

            if (end > start) {
                ascii_to_char16(entry->kernel_path, 128, &buffer[start], end - start);
            }

            continue;
        }

        if (i + 7 <= read_size &&
            buffer[i+0] == 'i' &&
            buffer[i+1] == 'n' &&
            buffer[i+2] == 'i' &&
            buffer[i+3] == 't' &&
            buffer[i+4] == 'r' &&
            buffer[i+5] == 'd' &&
            buffer[i+6] == '=') {

            i += 7;

            UINTN start = i;
            while (i < read_size && buffer[i] != '\r' && buffer[i] != '\n') {
                i++;
            }
            UINTN end = i;
            trim_ascii_range(buffer, &start, &end);

            if (end > start) {
                ascii_to_char16(entry->initrd_path, 128, &buffer[start], end - start);
            }

            continue;
        }

        while (i < read_size && buffer[i] != '\n') {
            i++;
        }
    }

    if (entry->name[0] == 0 || entry->kernel_path[0] == 0) {
        return EFI_INVALID_PARAMETER;
    }

    return EFI_SUCCESS;
}

static void add_entry_from_cfg_if_kernel_exists(
    EFI_SYSTEM_TABLE *st,
    EFI_FILE_PROTOCOL *root,
    BOOT_CONFIG *config,
    CHAR16 *cfg_path
) {
    if (config->entry_count >= MAX_ENTRIES) {
        return;
    }

    EFI_FILE_PROTOCOL *cfg = 0;

    EFI_STATUS status = root->Open(
        root,
        &cfg,
        cfg_path,
        EFI_FILE_MODE_READ,
        0
    );

    if (status != EFI_SUCCESS || !cfg) {
        return;
    }

    BOOT_ENTRY temp;
    UINT8 *p = (UINT8*)&temp;
    for (UINTN i = 0; i < sizeof(temp); i++) {
        p[i] = 0;
    }

    status = parse_single_entry_cfg(st, cfg, &temp);
    cfg->Close(cfg);

    if (status != EFI_SUCCESS) {
        return;
    }

    if (!file_exists(root, temp.kernel_path)) {
        return;
    }

    BOOT_ENTRY *dst = &config->entries[config->entry_count];
    config->entry_count++;

    dst->type = temp.type;
    char16_copy(dst->name, 64, temp.name);
    char16_copy(dst->kernel_path, 128, temp.kernel_path);
    char16_copy(dst->initrd_path, 128, temp.initrd_path);
}

static void load_dynamic_entries(
    EFI_SYSTEM_TABLE *st,
    EFI_FILE_PROTOCOL *root,
    BOOT_CONFIG *config
) {
    add_entry_from_cfg_if_kernel_exists(
        st,
        root,
        config,
        L"\\EFI\\COREFORGE\\ENTRIES\\COREFORGE.CFG"
    );

    add_entry_from_cfg_if_kernel_exists(
        st,
        root,
        config,
        L"\\EFI\\COREFORGE\\ENTRIES\\LINUX.CFG"
    );
}

static EFI_STATUS load_config(
    EFI_HANDLE image,
    EFI_SYSTEM_TABLE *st,
    BOOT_CONFIG *config
) {
    zero_config(config);
    config->default_entry = 0;
    config->timeout = 3;

    EFI_FILE_PROTOCOL *root = 0;
    EFI_FILE_PROTOCOL *file = 0;

    EFI_STATUS status = open_root_dir(image, st, &root);
    if (status != EFI_SUCCESS) {
        return status;
    }

    load_dynamic_entries(st, root, config);
    
    if (config->entry_count > 0) {
        if (config->default_entry >= config->entry_count) {
            config->default_entry = 0;
        }
    
        return EFI_SUCCESS;
    }

    status = root->Open(
        root,
        &file,
        L"\\EFI\\COREFORGE\\BOOT.CFG",
        EFI_FILE_MODE_READ,
        0
    );
    
    if (status != EFI_SUCCESS || !file) {
        file = 0;
    
        status = root->Open(
            root,
            &file,
            L"\\EFI\\BOOT\\BOOT.CFG",
            EFI_FILE_MODE_READ,
            0
        );
    
        if (status != EFI_SUCCESS || !file) {
            return status;
        }
    }

    UINT64 file_size64 = 0;
    status = get_file_size(st, file, &file_size64);
    if (status != EFI_SUCCESS) {
        return status;
    }

    if (file_size64 == 0 || file_size64 > 65535) {
        return EFI_INVALID_PARAMETER;
    }

    UINTN file_size = (UINTN)file_size64;
    char *buffer = 0;

    status = st->BootServices->AllocatePool(
        EfiLoaderData,
        file_size + 1,
        (VOID**)&buffer
    );
    if (status != EFI_SUCCESS || !buffer) {
        return status;
    }

    UINTN read_size = file_size;
    status = file->Read(file, &read_size, buffer);
    if (status != EFI_SUCCESS) {
        return status;
    }

    if (read_size > file_size) {
        return EFI_INVALID_PARAMETER;
    }

    buffer[read_size] = '\0';

    UINTN i = 0;
    BOOT_ENTRY *current = 0;

    while (i < read_size) {
        while (i < read_size && ascii_is_space(buffer[i])) {
            i++;
        }

        if (i >= read_size) {
            break;
        }

        if (buffer[i] == '#') {
            while (i < read_size && buffer[i] != '\n') {
                i++;
            }
            continue;
        }

        if (i + 8 <= read_size &&
            buffer[i+0] == 'd' &&
            buffer[i+1] == 'e' &&
            buffer[i+2] == 'f' &&
            buffer[i+3] == 'a' &&
            buffer[i+4] == 'u' &&
            buffer[i+5] == 'l' &&
            buffer[i+6] == 't' &&
            buffer[i+7] == '=') {

            i += 8;

            UINTN value = 0;
            while (i < read_size && ascii_is_digit(buffer[i])) {
                value = value * 10 + (UINTN)(buffer[i] - '0');
                i++;
            }

            config->default_entry = value;
            continue;
        }

        if (i + 8 <= read_size &&
            buffer[i+0] == 't' &&
            buffer[i+1] == 'i' &&
            buffer[i+2] == 'm' &&
            buffer[i+3] == 'e' &&
            buffer[i+4] == 'o' &&
            buffer[i+5] == 'u' &&
            buffer[i+6] == 't' &&
            buffer[i+7] == '=') {

            i += 8;

            UINTN value = 0;
            while (i < read_size && ascii_is_digit(buffer[i])) {
                value = value * 10 + (UINTN)(buffer[i] - '0');
                i++;
            }

            config->timeout = value;
            continue;
        }

        if (i + 5 <= read_size &&
            buffer[i+0] == 'e' &&
            buffer[i+1] == 'n' &&
            buffer[i+2] == 't' &&
            buffer[i+3] == 'r' &&
            buffer[i+4] == 'y') {

            i += 5;

            while (i < read_size && ascii_is_space(buffer[i])) {
                i++;
            }

            if (i >= read_size || buffer[i] != '"') {
                continue;
            }

            if (config->entry_count >= MAX_ENTRIES) {
                return EFI_BUFFER_TOO_SMALL;
            }

            current = &config->entries[config->entry_count];
            config->entry_count++;

            current->type = BOOT_ENTRY_TYPE_ELF;
            current->kernel_path[0] = 0;
            current->initrd_path[0] = 0;

            i++;

            UINTN name_start = i;
            while (i < read_size && buffer[i] != '"') {
                i++;
            }

            if (i > name_start) {
                ascii_to_char16(
                    current->name,
                    64,
                    &buffer[name_start],
                    i - name_start
                );
            }

            while (i < read_size && buffer[i] != '{') {
                i++;
            }

            if (i < read_size && buffer[i] == '{') {
                i++;
            }

            continue;
        }

        if (i + 7 <= read_size &&
            buffer[i+0] == 'k' &&
            buffer[i+1] == 'e' &&
            buffer[i+2] == 'r' &&
            buffer[i+3] == 'n' &&
            buffer[i+4] == 'e' &&
            buffer[i+5] == 'l' &&
            buffer[i+6] == '=') {

            i += 7;

            while (i < read_size && ascii_is_space(buffer[i])) {
                i++;
            }

            if (current) {
                UINTN path_start = i;

                while (i < read_size &&
                       buffer[i] != '\r' &&
                       buffer[i] != '\n' &&
                       buffer[i] != '}') {
                    i++;
                }

                UINTN path_end = i;
                while (path_end > path_start && ascii_is_space(buffer[path_end - 1])) {
                    path_end--;
                }

                if (path_end > path_start) {
                    ascii_to_char16(
                        current->kernel_path,
                        128,
                        &buffer[path_start],
                        path_end - path_start
                    );
                }
            }

            continue;
        }

        if (i + 7 <= read_size &&
            buffer[i+0] == 'i' &&
            buffer[i+1] == 'n' &&
            buffer[i+2] == 'i' &&
            buffer[i+3] == 't' &&
            buffer[i+4] == 'r' &&
            buffer[i+5] == 'd' &&
            buffer[i+6] == '=') {

            i += 7;

            while (i < read_size && ascii_is_space(buffer[i])) {
                i++;
            }

            if (current) {
                UINTN path_start = i;

                while (i < read_size &&
                       buffer[i] != '\r' &&
                       buffer[i] != '\n' &&
                       buffer[i] != '}') {
                    i++;
                }

                UINTN path_end = i;
                while (path_end > path_start && ascii_is_space(buffer[path_end - 1])) {
                    path_end--;
                }

                if (path_end > path_start) {
                    ascii_to_char16(
                        current->initrd_path,
                        128,
                        &buffer[path_start],
                        path_end - path_start
                    );
                }
            }

            continue;
        }

        i++;
    }

    if (config->entry_count == 0) {
        return EFI_NOT_FOUND;
    }

    if (config->default_entry >= config->entry_count) {
        config->default_entry = 0;
    }

    return EFI_SUCCESS;
}

/* Probe read-only. Only a manual choice can launch another volume's loader. */
static void discover_loaders(EFI_HANDLE image, EFI_SYSTEM_TABLE *st, BOOT_CONFIG *config) {
    static const struct { CHAR16 *name, *path; } candidates[] = {
        {L"systemd-boot", L"\\EFI\\systemd\\systemd-bootx64.efi"},
        {L"GRUB", L"\\EFI\\GRUB\\grubx64.efi"},
        {L"Windows Boot Manager", L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi"},
        {L"GRUB (Ubuntu)", L"\\EFI\\ubuntu\\grubx64.efi"},
        {L"GRUB (Debian)", L"\\EFI\\debian\\grubx64.efi"},
        {L"GRUB (Fedora)", L"\\EFI\\fedora\\grubx64.efi"},
        {L"UEFI fallback", L"\\EFI\\BOOT\\BOOTX64.EFI"}
    };
    EFI_BOOT_SERVICES *bs = st->BootServices;
    EFI_LOADED_IMAGE_PROTOCOL *self = 0;
    EFI_HANDLE *volumes = 0;
    UINTN count = 0;
    enum { ByProtocol = 2 };
    if (bs->HandleProtocol(image, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (VOID **)&self)
        || !self || !self->DeviceHandle) return;
    if (bs->LocateHandleBuffer(ByProtocol, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID,
                               0, &count, &volumes) || !volumes) return;
    for (UINTN i = 0; i < count && config->entry_count < MAX_ENTRIES; ++i) {
        if (volumes[i] == self->DeviceHandle) continue;
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
        EFI_FILE_PROTOCOL *root = 0;
        if (bs->HandleProtocol(volumes[i], &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID,
                               (VOID **)&fs) || !fs || fs->OpenVolume(fs, &root) || !root) continue;
        UINTN before = config->entry_count;
        UINTN n = sizeof(candidates) / sizeof(candidates[0]);
        for (UINTN j = 0; j < n && config->entry_count < MAX_ENTRIES; ++j) {
            /* BOOTX64 often duplicates a named loader. Avoid chaining another CFOS. */
            if (j == n - 1 && (config->entry_count != before ||
                file_exists(root, L"\\EFI\\COREFORGE\\KERNELS\\KERNEL.ELF"))) break;
            if (!file_exists(root, candidates[j].path)) continue;
            BOOT_ENTRY *entry = &config->entries[config->entry_count++];
            entry->type = BOOT_ENTRY_TYPE_LOADER;
            entry->volume = volumes[i];
            entry->volume_number = i + 1;
            char16_copy(entry->name, 64, candidates[j].name);
            char16_copy(entry->kernel_path, 128, candidates[j].path);
        }
        root->Close(root);
    }
    bs->FreePool(volumes);
}

int prepare_boot_menu(EFI_HANDLE image, EFI_SYSTEM_TABLE *st, BOOT_CONFIG *config) {
    int configured = load_config(image, st, config) == EFI_SUCCESS && config->entry_count;
    if (!configured) {
        zero_config(config);
        config->entry_count = 1;
        BOOT_ENTRY *entry = &config->entries[0];
        entry->type = BOOT_ENTRY_TYPE_ELF;
        char16_copy(entry->name, 64, L"CoreForge");
        char16_copy(entry->kernel_path, 128, L"\\EFI\\COREFORGE\\KERNELS\\KERNEL.ELF");
    }
    discover_loaders(image, st, config);
    return configured || config->entry_count > 1;
}
