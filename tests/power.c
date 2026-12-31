#include "check.h"
#include "../kernel/block.h"
#include "../kernel/power.h"
#ifndef TEST_REBOOT
#define TEST_REBOOT 0
#endif

static int fail;
extern int __real_block_flush(BLOCK_DEVICE *);
int __wrap_block_flush(BLOCK_DEVICE *dev) {
    if (fail) { fail = 0; return 0; }
    return __real_block_flush(dev);
}

void __wrap_syscall_init(void) {
    fail = 1;
    CHECK(!power_stop(TEST_REBOOT) && !fail);
    const char *s = TEST_REBOOT ? "Testing reboot after flush failure\n" :
                                  "Testing shutdown after flush failure\n";
    while (*s) outb(0xe9, *s++);
    power_stop(TEST_REBOOT);
    finish("FAIL: machine still running\n", 17);
}
