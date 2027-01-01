#include "check.h"
#include "../kernel/process.h"
#include "../kernel/pmm.h"
#include "../kernel/kheap.h"

extern void __real_console_write_len(CONSOLE *, const char *, uint32_t);
void __wrap_console_write_len(CONSOLE *con, const char *s, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) outb(0xe9, s[i]);
    __real_console_write_len(con, s, n);
}

void __wrap_syscall_init(void) {
    __real_syscall_init();
    uint64_t pages = pmm_free_pages();
    KHEAP_STATS before, after;
    kheap_get_stats(&before);
    const char *args[] = {"/sd1p1/cc.elf", "-kernel", "/sd1p1/test.list",
                          "-o", "/sd1p1/rebuilt.elf", NULL};
    uint32_t status, pid = process_spawn_argv(args[0], args, 5);
    CHECK(pid && process_wait(pid, &status) && !status);
    kheap_get_stats(&after);
    CHECK(pmm_free_pages() == pages && before.free_bytes == after.free_bytes &&
          before.allocation_count == after.allocation_count &&
          before.free_block_count == after.free_block_count);
    finish("PASS: CFOS compiled the kernel C sources and linked a kernel ELF in Ring 3\n",16);
}
