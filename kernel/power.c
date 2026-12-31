#include "power.h"
#include "block.h"
#include "storage.h"
#include "interrupts.h"
#include "acpi.h"
#include "crashlog.h"
#include "io.h"

/* QEMU's PC firmware defines S5 with SLP_TYP=0. Other systems need an
 * AML interpreter; never guess the sleep type or I/O port there. */
static uint16_t qemu_control(void) {
    acpi_sdt_header_t *fadt = acpi_find_table(ACPI_SIG_FADT);
    if (!fadt || fadt->length < 90) return 0;
    for (unsigned i = 0; i < 6; ++i)
        if (fadt->oem_id[i] != "BOCHS "[i]) return 0;
    const uint8_t *p = (const uint8_t *)fadt;
    if (p[89] != 2 || p[66] || p[67]) return 0;
    uint16_t port = p[64] | (p[65] << 8);
    return port == 0x604 || port == 0xb004 ? port : 0;
}

int power_stop(int reboot) {
    STORAGE_GUARD(0);
    uint16_t port = reboot ? 0 : qemu_control();
    if (!reboot && !port) return 0;
    for (uint32_t i = 0; i < block_get_count(); ++i) {
        BLOCK_DEVICE *dev = block_get_device(i);
        if (dev && dev->present && !(dev->flags & BLOCK_FLAG_READ_ONLY) &&
            !block_flush(dev)) return 0;
    }
    uint64_t flags = irq_save();
    crashlog_mark_stable();
    if (reboot) {
        for (unsigned i = 0; i < 100000; ++i) {
            if (!(inb(0x64) & 2)) { outb(0x64, 0xfe); break; }
        }
    } else {
        __asm__ volatile ("outw %0, %1" :: "a"((uint16_t)0x2000), "d"(port));
    }
    for (unsigned i = 0; i < 100000; ++i) __asm__ volatile ("pause");
    irq_restore(flags);
    return 0;
}
