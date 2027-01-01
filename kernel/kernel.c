#include <stdint.h>
#include "../common/bootinfo.h"
#include "../common/version.h"
#include "console.h"
#include "memory_map.h"
#include "pmm.h"
#include "keyboard.h"
#include "xhci.h"
#include "shell.h"
#include "interrupts.h"
#include "panic.h"
#include "crashlog.h"
#include "kheap.h"
#include "vmm.h"
#include "ahci.h"
#include "nvme.h"
#include "pci.h"
#include "block.h"
#include "partition.h"
#include "io.h"
#include "acpi.h"
#include "vfs.h"
#include "vfs_fat32.h"
#include "sysfs.h"
#include "task.h"
#include "sched.h"
#include "syscall.h"
#include "process.h"
#include "gdt.h"
#include "power.h"
#include "klog.h"


#define KERNEL_PIT_HZ 100

static void kernel_print_banner(CONSOLE *con) {
    console_printf(con, "========================================\n");
    console_printf(con, CFOS_RELEASE "\n");
    klog(CFOS_RELEASE);
    console_printf(con, "Early kernel initialization\n");
    console_printf(con, "========================================\n\n");
}

static void kernel_print_boot_info(CONSOLE *con, BOOT_INFO *boot_info) {
    console_printf(con, "Boot info:\n");
    console_printf(con, "  framebuffer base:         %p\n", (void*)(uintptr_t)boot_info->framebuffer_base);
    console_printf(con, "  framebuffer size:         %u\n", (unsigned int)boot_info->framebuffer_size);
    console_printf(con, "  resolution:               %u x %u\n",
                   (unsigned int)boot_info->framebuffer_width,
                   (unsigned int)boot_info->framebuffer_height);
    console_printf(con, "  pixels per scanline:      %u\n",
                   (unsigned int)boot_info->framebuffer_pixels_per_scanline);
    console_write(con, "  usable memory bytes:      ");
    console_write_udec(con, boot_info->usable_memory_bytes);
    console_putchar(con, '\n');
    console_printf(con, "  chosen region base:       %p\n",
                   (void*)(uintptr_t)boot_info->chosen_region_base);
    console_printf(con, "  chosen region size:       %u\n",
                   (unsigned int)boot_info->chosen_region_size);
    console_printf(con, "  kernel phys base:         %p\n",
                   (void*)(uintptr_t)boot_info->kernel_phys_base);
    console_printf(con, "  kernel reserved size:     %u\n",
                   (unsigned int)boot_info->kernel_reserved_size);
    console_printf(con, "  kernel file size:         %u\n",
                   (unsigned int)boot_info->kernel_file_size);
    console_printf(con, "  bootinfo phys:            %p\n",
                   (void*)(uintptr_t)boot_info->bootinfo_phys);
    console_printf(con, "  bootinfo size:            %u\n",
                   (unsigned int)boot_info->bootinfo_size);
    console_printf(con, "  scratch phys:             %p\n",
                   (void*)(uintptr_t)boot_info->scratch_phys);
    console_printf(con, "  scratch size:             %u\n",
                   (unsigned int)boot_info->scratch_size);
    console_printf(con, "  kernel stack bottom:      %p\n",
                   (void*)(uintptr_t)boot_info->kernel_stack_bottom);
    console_printf(con, "  kernel stack top:         %p\n",
                   (void*)(uintptr_t)boot_info->kernel_stack_top);
    console_printf(con, "  heap base:                %p\n",
                   (void*)(uintptr_t)boot_info->heap_base);
    console_printf(con, "  heap size:                %u\n",
                   (unsigned int)boot_info->heap_size);
    console_printf(con, "  crash info phys:          %p\n",
                   (void*)(uintptr_t)boot_info->crash_info_phys);
    console_printf(con, "  crash info size:          %u\n",
                   (unsigned int)boot_info->crash_info_size);
    console_printf(con, "  ACPI RSDP address:        %p\n",
                   (void*)(uintptr_t)boot_info->acpi_rsdp_address);
    console_printf(con, "  initrd phys address:      %p\n",
                   (void*)(uintptr_t)boot_info->initrd_phys);
    console_printf(con, "  initrd size:              %u\n",
                   (unsigned int)boot_info->initrd_size);
    console_printf(con, "  memory map:               %p\n",
                   (void*)(uintptr_t)boot_info->memory_map);
    console_printf(con, "  memory map size:          %u\n",
                   (unsigned int)boot_info->memory_map_size);
    console_printf(con, "  descriptor size:          %u\n",
                   (unsigned int)boot_info->memory_descriptor_size);
    console_printf(con, "  descriptor version:       %u\n\n",
                   (unsigned int)boot_info->memory_descriptor_version);
}

static void kernel_print_runtime_plan(CONSOLE *con) {
    console_printf(con, "Runtime mode:\n");
    console_printf(con, "  IDT:                      enabled\n");
    console_printf(con, "  exceptions:               enabled\n");
    console_printf(con, "  external IRQs:            IRQ1 keyboard, IRQ0 scheduler\n");
    console_printf(con, "  keyboard input:           PS/2 and USB HID (xHCI)\n");
    console_printf(con, "  PIT timer:                %u Hz\n", KERNEL_PIT_HZ);
    console_printf(con, "  kernel heap:              enabled (kmalloc/kfree)\n");
    console_printf(con, "  ACPI:                     enabled\n");
    console_printf(con, "  VFS:                      enabled\n");
    console_printf(con, "  tasks/scheduler:          enabled\n");
    console_printf(con, "  syscalls:                 enabled\n\n");
}

static void kernel_validate_boot_info(BOOT_INFO *boot_info) {
    panic_set_stage("boot validation");

    if (!boot_info) {
        panic("boot_info is NULL");
    }

    if (boot_info->framebuffer_base == 0) {
        panic("framebuffer_base is 0");
    }

    if (boot_info->framebuffer_width == 0 || boot_info->framebuffer_height == 0) {
        panicf("framebuffer dimensions are invalid: %u x %u",
               (unsigned int)boot_info->framebuffer_width,
               (unsigned int)boot_info->framebuffer_height);
    }

    if (boot_info->framebuffer_pixels_per_scanline == 0) {
        panic("framebuffer_pixels_per_scanline is 0");
    }

    if (boot_info->framebuffer_size == 0) {
        panic("framebuffer_size is 0");
    }

    if (boot_info->memory_map == 0) {
        panic("memory_map is missing");
    }

    if (boot_info->memory_map_size == 0) {
        panic("memory_map_size is 0");
    }

    if (!memory_map_valid(boot_info)) panic("Invalid UEFI memory map");

    if (boot_info->kernel_stack_bottom == 0 || boot_info->kernel_stack_top == 0) {
        panicf("kernel stack is invalid: bottom=%p top=%p",
               (void*)(uintptr_t)boot_info->kernel_stack_bottom,
               (void*)(uintptr_t)boot_info->kernel_stack_top);
    }

    if (boot_info->kernel_stack_bottom >= boot_info->kernel_stack_top) {
        panicf("kernel stack range is invalid: bottom=%p top=%p",
               (void*)(uintptr_t)boot_info->kernel_stack_bottom,
               (void*)(uintptr_t)boot_info->kernel_stack_top);
    }

    if (boot_info->heap_base == 0) {
        panic("heap_base is 0");
    }

    if (boot_info->heap_size == 0) {
        panic("heap_size is 0");
    }

    if (boot_info->usable_memory_bytes == 0) {
        panic("usable_memory_bytes is 0");
    }

    if (boot_info->kernel_phys_base == 0) {
        panic("kernel_phys_base is 0");
    }

    if (boot_info->kernel_reserved_size == 0) {
        panic("kernel_reserved_size is 0");
    }

    if (boot_info->bootinfo_phys == 0) {
        panic("bootinfo_phys is 0");
    }

    if (boot_info->bootinfo_size == 0) {
        panic("bootinfo_size is 0");
    }

    if (boot_info->crash_info_phys == 0) {
        panic("crash_info_phys is 0");
    }

    if (boot_info->crash_info_size < 4096) {
        panic("crash_info_size is too small");
    }
}

static void kernel_init_interrupt_core(CONSOLE *con, uint64_t kernel_stack_top) {
    panic_set_stage("interrupt core init");

    console_printf(con, "[1/5] Interrupt core init...\n");

    interrupts_set_console(con);
    /* IDT gates capture the current CS, so install the kernel segments first. */
    gdt_init(kernel_stack_top);
    interrupts_init();

    console_printf(con, "      GDT and TSS loaded.\n");
    console_printf(con, "      IDT loaded, PIC remapped.\n");
    console_printf(con, "      External IRQ lines masked.\n\n");
}

static void kernel_init_memory(CONSOLE *con, BOOT_INFO *boot_info) {
    panic_set_stage("memory subsystem init");

    console_printf(con, "[2/5] Memory subsystem init...\n");

    pmm_init(con, boot_info);
    if (!pmm_free_pages()) panic("PMM: no free pages or insufficient bitmap space");
    vmm_init(boot_info);
    console_flush(con);
    console_printf(con, "      PMM: %u regions, %u MiB free.\n\n",
                   (unsigned)pmm_region_count(), (unsigned)(pmm_free_pages() / 256));
}

static void kernel_init_heap(CONSOLE *con, BOOT_INFO *boot_info) {
    KHEAP_STATS stats;

    panic_set_stage("heap init");

    console_printf(con, "[3/5] Kernel heap init...\n");

    kheap_init(boot_info->heap_base, boot_info->heap_size);

    if (!kheap_is_initialized()) {
        panic("kheap_init failed");
    }

    kheap_get_stats(&stats);

    console_printf(con, "      Heap base: %p\n", (void*)(uintptr_t)stats.heap_base);
    console_printf(con, "      Heap size: %u bytes\n", (unsigned int)stats.heap_size);
    console_printf(con, "      Heap is ready.\n\n");
}


static void kernel_init_storage(CONSOLE *con) {
    AHCI_INFO *ahci;

    panic_set_stage("storage init");

    console_printf(con, "[4/10] Storage init...\n");

    block_init();
    pci_enumerate();
    console_printf(con, "      Block layer initialized.\n");

    ahci = ahci_get_state();
    if (ahci->initialized || ahci_init(ahci)) {
        for (unsigned i = 0; pci_at(i); ++i) {
            pci_device_t *p = pci_at(i);
            if (p->info.bus == ahci->bus && p->info.device == ahci->device &&
                p->info.function == ahci->function) p->driver = "ahci";
        }
        console_printf(con, "      AHCI controller ready (%u-bit DMA).\n", (unsigned)ahci->dma_bits);
        if (ahci->ports_failed)
            console_printf(con, "      AHCI DMA setup failed on port mask %x.\n", ahci->ports_failed);
        if (!ahci_register_block_devices())
            console_printf(con, "      AHCI block registration failed.\n");
    } else {
        console_printf(con, "      AHCI controller not found or init failed.\n");
        if (ahci->ports_failed) ahci_print_info(con, ahci);
    }
    if (nvme_init()) console_write(con, "      NVMe namespace 1 ready.\n");

    block_print_devices(con);
    for (uint32_t i = 0; i < block_get_count(); ++i) {
        BLOCK_DEVICE *dev = block_get_device(i);
        if (!dev || !dev->present) continue;
        char line[BLOCK_NAME_MAX + BLOCK_MODEL_MAX + 3];
        unsigned n = 0;
        for (unsigned j = 0; j < sizeof(dev->name) && dev->name[j]; ++j)
            line[n++] = dev->name[j];
        line[n++] = ':';
        line[n++] = ' ';
        for (unsigned j = 0; j < sizeof(dev->model) && dev->model[j]; ++j)
            line[n++] = dev->model[j];
        line[n] = 0;
        klog(line);
    }

    partition_init();
    if (partition_scan_all() == 0) {
        console_printf(con, "      No partitions detected.\n\n");
        return;
    }

    partition_print_all(con);
    for (uint32_t i = 0; i < partition_get_count(); ++i) {
        PARTITION_INFO *part = partition_get(i);
        if (part && part->present) klog(part->name);
    }
    console_printf(con, "\n");
}

static void poll_usb(void) {
    xhci_keyboard_poll();
    keyboard_usb_tick();
}

static void kernel_init_input(CONSOLE *con) {
    panic_set_stage("input subsystem init");

    console_printf(con, "[5/10] Input subsystem init...\n");

    keyboard_init();

    irq_register_handler(1, keyboard_irq_handler);
    irq_unmask(1);

    if (xhci_keyboard_init(con)) irq_register_handler(0, poll_usb);
    console_write(con, "      PS/2 input enabled (IRQ1).\n\n");
}

static void kernel_init_acpi(CONSOLE *con, BOOT_INFO *boot_info) {
    panic_set_stage("ACPI init");

    console_printf(con, "[6/10] ACPI init...\n");

    if (boot_info->acpi_rsdp_address == 0) {
        console_printf(con, "      No ACPI RSDP provided by bootloader.\n\n");
        return;
    }

    acpi_init(boot_info->acpi_rsdp_address);

    if (!acpi_is_initialized()) {
        console_printf(con, "      ACPI initialization failed.\n\n");
        return;
    }

    console_printf(con, "      CPU count: %u\n", acpi_get_cpu_count());
    console_printf(con, "      Local APIC address: %p\n\n", (void*)acpi_get_local_apic_address());
}

static void kernel_init_vfs(CONSOLE *con) {
    panic_set_stage("VFS init");

    console_printf(con, "[7/10] VFS init...\n");

    vfs_init();

    if (!vfs_is_initialized()) {
        console_printf(con, "      VFS initialization failed.\n\n");
        return;
    }

    if (!vfs_fat32_register()) {
        console_printf(con, "      FAT32 registration failed.\n\n");
        return;
    }
#ifdef CFOS_USERS
    /* This boot profile has one explicitly selected system disk. Never
     * fall back to a non-authenticating init on another partition. */
    ext2_init();
    PARTITION_INFO *system = partition_find_by_name("sd1p1");
    if (!system || system->type != 0x83 || !vfs_mount("ext2","/",system))
        panic("Missing ext2 system volume sd1p1");
    vfs_stat_t st;
    if (!vfs_stat("/",&st) || st.uid || (st.mode & 0022) ||
        !vfs_stat("/etc",&st) || st.uid || (st.mode & 0022) || st.type != VFS_TYPE_DIR)
        panic("Unsafe account volume");
    process_enable_accounts();
#endif
    console_printf(con, "      VFS ready: %u FAT32 volume(s). Use vls to list mounts.\n\n",
                   vfs_fat32_mount_all());
    if (!devfs_init(con)) console_write(con, "Cannot mount /dev\n");
    if (!procfs_init()) console_write(con, "Cannot mount /proc\n");
    if (!tmpfs_init()) console_write(con, "Cannot mount /tmp\n");
#ifndef CFOS_USERS
    ext2_init();
#endif
}

static void kernel_init_tasks(CONSOLE *con) {
    panic_set_stage("task subsystem init");

    console_printf(con, "[8/10] Task subsystem init...\n");

    task_init();

    if (!task_is_initialized()) {
        console_printf(con, "      Task initialization failed.\n\n");
        return;
    }

    sched_init();

    if (!sched_is_initialized()) {
        panic("Scheduler: cannot create idle task");
    }

    console_printf(con, "      Task subsystem and scheduler ready.\n\n");
}

static void kernel_init_syscalls(CONSOLE *con) {
    panic_set_stage("syscall init");

    console_printf(con, "[9/10] Syscall subsystem init...\n");

    process_set_console(con);
    syscall_init();

    if (!syscall_is_initialized()) {
        console_printf(con, "      Syscall initialization failed.\n\n");
        return;
    }

    console_printf(con, "      Syscall subsystem ready.\n\n");
}

static void kernel_init_shell(CONSOLE *con,
                              BOOT_INFO *boot_info,
                              SHELL *sh) {
    panic_set_stage("shell init");

    console_printf(con, "[10/10] Shell init...\n");

    shell_init(sh, con, boot_info);

    console_printf(con, "      Mini shell ready.\n\n");
}

static void kernel_start_scheduler(CONSOLE *con) {
    panic_set_stage("scheduler start");
    timer_start(KERNEL_PIT_HZ);
    sched_start();
    console_printf(con, "[timer] PIT %u Hz, round-robin quantum %u ticks.\n\n",
                   KERNEL_PIT_HZ, TASK_DEFAULT_SLICE);
}


#ifndef CFOS_USERS
static int kernel_poll_debug_shell_hotkey(void) {
    uint64_t deadline = boot_deadline_ms(1200);
    /* IRQs are still masked at this point. Use the same decoders as IRQ0/1. */
    do {
        keyboard_irq_handler();
        xhci_keyboard_poll();
        while (keyboard_buffer_has_data())
            if ((unsigned char)keyboard_buffer_getchar() == KEY_F5) return 1;
        for (unsigned i=0; i<128; ++i) __asm__ volatile ("pause");
    } while (!boot_expired(deadline));
    return 0;
}

#endif
static int kernel_should_enter_debug_shell(CONSOLE *con) {
#ifdef CFOS_USERS
    /* F5 is a Ring 0 development console, outside the login boundary. */
    (void)con;
    return 0;
#else
    console_printf(con, "[boot] Press F5 for debug shell...\n");
    if (kernel_poll_debug_shell_hotkey()) {
        console_printf(con, "[boot] F5 detected. Entering debug shell.\n\n");
        return 1;
    }

    console_printf(con, "[boot] No F5 detected. Continuing to default OS stage.\n\n");
    return 0;
#endif
}

#ifndef CFOS_USERS
/* Only the development kernel links the bundle. Install it on a separate
 * tmpfs so that an existing data volume and its root alias stay untouched. */
static uint32_t start_boot_programs(void) {
    struct program {
        const char *path;
        const void *data;
        uint64_t size;
    };
    extern const struct program boot_programs[] __attribute__((weak));
    if (!boot_programs || !vfs_mount("tmpfs", "/system", NULL)) return 0;
    for (const struct program *p = boot_programs; p->path; ++p) {
        int fd = vfs_open_mode(p->path, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_EXCL, 0755);
        if (fd < 0) goto fail;
        int64_t n = vfs_write(fd, p->data, p->size);
        if (!vfs_close(fd) || n != (int64_t)p->size) goto fail;
    }
    uint32_t pid = process_spawn("/system/init.elf");
    if (pid) return pid;
fail:
    vfs_umount("/system");
    return 0;
}
#endif

static __attribute__((noreturn))
void kernel_run_default_stage(CONSOLE *con) {
    panic_set_stage("default runtime");
    crashlog_mark_stable();

#ifdef CFOS_USERS
    uint32_t pid = process_spawn("/init.elf");
#else
    uint32_t pid = process_spawn_init();
    if (!pid) {
        console_write(con, "[boot] No runnable disk init. Using /system in RAM.\n");
        pid = start_boot_programs();
    }
#endif
    if (!pid) {
        console_printf(con, "Could not start init.elf.\n");
#ifdef CFOS_USERS
        console_write(con, "Check /init.elf on the ext2 system volume sd1p1.\n");
#else
        console_write(con, "Rebuild the kernel or attach build/system.img (make run-local).\n");
        console_printf(con, "Press F5 during boot to enter the debug shell.\n");
#endif
        interrupts_enable();
        for (;;) __asm__ volatile ("hlt");
    }

    interrupts_enable();
    for (;;) {
        console_printf(con, "\n[boot] Starting init (pid %u)...\n", pid);
        uint32_t status;
        if (!process_wait(pid, &status)) {
            console_write(con, "[boot] failed to wait for init.\n");
            break;
        }
        console_printf(con, "[boot] init exited with status %u.\n", status);
#ifdef CFOS_USERS
        /* Login owns the session lifecycle in the authenticated profile. */
        break;
#else
        do {
            console_write(con, "Session ended. [Enter] New shell   [R] Reboot\n");
            char key;
            do { key = keyboard_getchar(); }
            while (key != '\n' && key != '\r' && key != 'r' && key != 'R');
            if (key == 'r' || key == 'R') {
                power_stop(1);
                console_write(con, "Disk flush or reboot failed.\n");
                pid = 0;
            } else {
                /* This also finds the already mounted /system fallback. */
                pid = process_spawn_init();
                if (!pid) console_write(con, "Could not restart init.elf.\n");
            }
        } while (!pid);
#endif
    }
    for (;;) __asm__ volatile ("hlt");
}

static __attribute__((noreturn))
void kernel_run_shell(SHELL *sh) {
    panic_set_stage("shell runtime");
    crashlog_mark_stable();

    console_printf(sh->con, "System is stable.\n");
    console_printf(sh->con, "Type 'help' for commands.\n");
    shell_prompt(sh);

    interrupts_enable();

    for (;;) {
        char ch = keyboard_getchar();
        shell_handle_char(sh, ch);
    }
}

__attribute__((noreturn))
void kernel_main(BOOT_INFO *boot_info) {
    CONSOLE con;
    SHELL sh;

    interrupts_disable();
    if (!boot_info) {
        for (;;) {
            __asm__ volatile ("cli; hlt");
        }
    }

    crashlog_init(boot_info);
    crashlog_mark_booting();

    console_init(&con, boot_info, 0x00FFFFFF, 0x00000000);
    panic_set_console(&con);
    /* Batch early output until the GOP mapping has its final cache type.
     * An early panic explicitly flushes the pending frame as well. */
    con.deferred = 1;

    kernel_validate_boot_info(boot_info);

    panic_set_stage("kernel startup");

    kernel_print_banner(&con);
    kernel_print_boot_info(&con, boot_info);
    kernel_print_runtime_plan(&con);

    kernel_init_interrupt_core(&con, boot_info->kernel_stack_top);
    kernel_init_memory(&con, boot_info);
    kernel_init_heap(&con, boot_info);
    console_expand(&con);
    kernel_init_storage(&con);
    kernel_init_input(&con);
    kernel_init_acpi(&con, boot_info);
    kernel_init_vfs(&con);
    kernel_init_tasks(&con);
    kernel_init_syscalls(&con);
    kernel_init_shell(&con, boot_info, &sh);
    kernel_start_scheduler(&con);

    if (kernel_should_enter_debug_shell(&con)) {
        kernel_run_shell(&sh);
    }

    kernel_run_default_stage(&con);
}
