/* The second boot must reach scheduling and execute user code, not just
 * produce a plausible-looking ELF. Only the test manifest uses this hook. */
#include "check.h"
#include "../kernel/syscall.h"
#include "../kernel/process.h"
static void check_native_boot(void) {
    syscall_init();
    const char *args[] = {"/sd1p1/cc.elf", "-run", "/sd1p1/probe.c", NULL};
    uint32_t status, pid = process_spawn_argv(args[0], args, 3);
    CHECK(pid && process_wait(pid, &status) && status == 42);
    finish("PASS: guest-built kernel booted via UEFI and ran cc in Ring 3\n",16);
}
#define syscall_init check_native_boot
#include "../kernel/kernel.c"
