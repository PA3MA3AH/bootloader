#include "check.h"
#include "../kernel/console.h"
#include "../kernel/panic.h"
#include "../kernel/klog.h"

static int armed;
extern void __real_console_write_len(CONSOLE *, const char *, uint32_t);
void __wrap_console_write_len(CONSOLE *con, const char *s, uint32_t len) {
    if (!armed) return __real_console_write_len(con, s, len);
    CHECK(len >= 4 && s[len-4] == 'e' && s[len-2] == 'd' && s[len-1] == '\n');
    finish("PASS: panic preserved the log tail\n", 16);
}

void __wrap_syscall_init(void) {
    klog("end");
    armed = 1;
    panic("intentional test panic");
}
