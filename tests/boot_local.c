#include "check.h"
#include "../kernel/process.h"
#include "../kernel/vfs.h"
#include "../kernel/keyboard.h"
#include "../kernel/shell.h"
#include "../kernel/klog.h"

/* Exercise the actual boot supervisor, including the disk search, and let
 * init propagate the interactive shell's exit code back to the kernel. */
static const char *keys = "exit 7\nr\n\214cd /sd0p1\ncat hello.c > /tmp/boot-copy\n"
                          "cc hello.c -o hello.elf\n./hello.elf > /tmp/result\nexit 42\n";
static unsigned sessions, reboots;
static volatile unsigned char extra_bss[2 * 1024 * 1024];

extern void __real_shell_init(SHELL *, CONSOLE *, BOOT_INFO *);
void __wrap_shell_init(SHELL *sh, CONSOLE *con, BOOT_INFO *info) {
    CHECK(info->kernel_reserved_size > sizeof extra_bss &&
          !(info->kernel_reserved_size & 4095) &&
          (uintptr_t)(extra_bss + sizeof extra_bss) <=
          info->kernel_phys_base + info->kernel_reserved_size);
    CHECK(!extra_bss[sizeof extra_bss - 1]);
    __real_shell_init(sh, con, info);
    for (const char *p = "clear\n"; *p; ++p) shell_handle_char(sh, *p);
    shell_handle_char(sh, (char)KEY_ARROW_UP);
    CHECK(sh->length == 5 && sh->input[0] == 'c');
    for (const char *p = " -H\n"; *p; ++p) shell_handle_char(sh, *p);
    shell_handle_char(sh, (char)KEY_ARROW_UP);
    CHECK(!sh->length);
    for (const char *p = "clear --all\n"; *p; ++p) shell_handle_char(sh, *p);
    shell_handle_char(sh, (char)KEY_ARROW_UP);
    CHECK(!sh->length && con->cursor_y == 1);
}

static int logged(const char *text) {
    char log[KLOG_CAPACITY];
    size_t n = klog_tail(log, sizeof(log));
    for (size_t i = 0; i < n; ++i) {
        size_t j = 0;
        while (i + j < n && text[j] && log[i+j] == text[j]) ++j;
        if (!text[j]) return 1;
    }
    return 0;
}

int __wrap_power_stop(int reboot) {
    CHECK(reboot == 1 && sessions == 1);
    ++reboots;
    return 0; /* Returning must keep the menu usable. */
}

char __wrap_keyboard_getchar(void) {
    CHECK(*keys);
    return *keys++;
}

void __wrap_syscall_init(void) {
    __real_syscall_init();
    vfs_stat_t st;
    CHECK(vfs_stat("/sd0p1/hello.c", &st) && !vfs_stat("/init.elf", &st));
    CHECK(!vfs_stat("/system/init.elf", &st));
    CHECK(logged("sd0: QEMU") && logged("sd0p1\n"));
}

extern int __real_process_wait(uint32_t pid, uint32_t *status);
int __wrap_process_wait(uint32_t pid, uint32_t *status) {
    int ok = __real_process_wait(pid, status);
    if (task_get_current()->process) return ok;
    if (++sessions == 1) {
        CHECK(ok && *status == 7);
        return ok;
    }
    CHECK(ok && *status == 42 && !*keys && reboots == 1);
    vfs_stat_t src, dst;
    CHECK(vfs_stat("/sd0p1/hello.c", &src) && vfs_stat("/tmp/boot-copy", &dst));
    CHECK(src.size && dst.size == src.size && !vfs_stat("/sd0p1/init.elf", &dst));
    CHECK(vfs_stat("/system/cc.elf", &dst) && vfs_stat("/system/cfe.elf", &dst));
    CHECK(vfs_stat("/tmp/result", &dst) && dst.size == sizeof("Hello, CoreForge!\n") - 1);
    finish("PASS: disk log, F5 clear, exit/restart, bundled Ring 3 init, sh, cat, cc and ./hello.elf\n", 16);
}
