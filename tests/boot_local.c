#include "check.h"
#include "../kernel/process.h"
#include "../kernel/vfs.h"

/* Exercise the actual boot supervisor, including the disk search, and let
 * init propagate the interactive shell's exit code back to the kernel. */
static const char *keys = "cd /sd0p1\ncat hello.c > /tmp/boot-copy\n"
                          "cc hello.c -o hello.elf\n./hello.elf > /tmp/result\nexit 42\n";

char __wrap_keyboard_getchar(void) {
    CHECK(*keys);
    return *keys++;
}

void __wrap_syscall_init(void) {
    __real_syscall_init();
    vfs_stat_t st;
    CHECK(vfs_stat("/sd0p1/hello.c", &st) && !vfs_stat("/init.elf", &st));
    CHECK(!vfs_stat("/system/init.elf", &st));
}

extern int __real_process_wait(uint32_t pid, uint32_t *status);
int __wrap_process_wait(uint32_t pid, uint32_t *status) {
    int ok = __real_process_wait(pid, status);
    if (task_get_current()->process) return ok;
    CHECK(ok && *status == 42 && !*keys);
    vfs_stat_t src, dst;
    CHECK(vfs_stat("/sd0p1/hello.c", &src) && vfs_stat("/tmp/boot-copy", &dst));
    CHECK(src.size && dst.size == src.size && !vfs_stat("/sd0p1/init.elf", &dst));
    CHECK(vfs_stat("/system/cc.elf", &dst) && vfs_stat("/system/cfe.elf", &dst));
    CHECK(vfs_stat("/tmp/result", &dst) && dst.size == sizeof("Hello, CoreForge!\n") - 1);
    finish("PASS: ESP + data disk only, bundled Ring 3 init, sh, cat, cc and ./hello.elf\n", 16);
}
