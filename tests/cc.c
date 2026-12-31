#include "check.h"
#include "../kernel/shell.h"

#include "../kernel/pmm.h"
#include "../kernel/vfs.h"
#include "../kernel/process.h"

void __wrap_syscall_init(void) {
    __real_syscall_init();
    CONSOLE con = {.cols = 80, .rows = 25};
    SHELL sh = {.con = &con, .input = "cc /sd0p1 hello.c"};
    uint64_t before = pmm_free_pages();
    vfs_stat_t st;
    CHECK(vfs_stat("/sd2p1/cc.elf", &st) && !vfs_stat("/sd0p1/cc.elf", &st));
    CHECK(vfs_stat("/sd2p1/cfe.elf", &st) && !vfs_stat("/hello.c", &st));
    const char *args[] = {"/cc.elf", "/sd0p1", "hello.c", NULL};
    uint32_t child = process_spawn_argv(args[0], args, 3), status;
    CHECK(child && process_wait(child, &status) && !status);
    CHECK(shell_tcc_dispatch(&sh) == 0);
    sh.input[3] = ' ';
    CHECK(shell_tcc_dispatch(&sh) == 0);
    CHECK(before == pmm_free_pages());
    finish("PASS: Ring 3 cc /sd0p1 hello.c, stdio, string and local FAT32 include\n", 16);
}
