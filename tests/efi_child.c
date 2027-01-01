#include "../bootloader/efi.h"

/* Launched on a different volume, without the Linux test kernel's cmdline. */
EFI_STATUS EFIAPI efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st) {
    EFI_LOADED_IMAGE_PROTOCOL *child = 0, *parent = 0;
    EFI_BOOT_SERVICES *bs = st->BootServices;
    if (bs->HandleProtocol(image, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (VOID **)&child)
        || !child || child->LoadOptionsSize || !child->DeviceHandle ||
        bs->HandleProtocol(child->ParentHandle, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (VOID **)&parent)
        || !parent || child->DeviceHandle == parent->DeviceHandle) return EFI_LOAD_ERROR;
    st->ConOut->OutputString(st->ConOut, L"Child verified\r\n");
    return EFI_SUCCESS;
}
