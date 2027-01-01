#include "check.h"
#include "../kernel/keyboard.h"
#include "../kernel/process.h"
#include "../common/rotation.h"

static unsigned rotations, clears;
static const unsigned angles[] = {90,90,180,240,270,360,ROTATE_TOGGLE,ROTATE_TOGGLE};
extern void __real_console_clear(CONSOLE *);
void __wrap_console_clear(CONSOLE *con) {
    __real_console_clear(con);
    CHECK(!con->cursor_x && !con->cursor_y);
    if (task_get_current() && task_get_current()->process) ++clears;
}
extern int __real_console_rotate(CONSOLE *, uint32_t);
int __wrap_console_rotate(CONSOLE *con, uint32_t angle) {
    CHECK(rotations < sizeof(angles)/sizeof(*angles) && angle == angles[rotations]);
    unsigned want = angle == ROTATE_TOGGLE ? (con->fb.angle == 180 ? 0 : 180) : angle%360;
    CHECK(__real_console_rotate(con,angle) && con->fb.angle == want);
    ++rotations;
    return 1;
}

void __wrap_syscall_init(void) { __real_syscall_init(); }

/* Notify the QMP harness only when the real shell is ready for each key.
 * The character must still come through the actual device and IRQ path. */
extern char __real_keyboard_getchar(void);
char __wrap_keyboard_getchar(void) {
    outb(0xe9,'>');
    return __real_keyboard_getchar();
}

extern int __real_process_wait(uint32_t pid, uint32_t *status);
int __wrap_process_wait(uint32_t pid, uint32_t *status) {
    int ok = __real_process_wait(pid,status);
    if (task_get_current()->process) return ok;
    CHECK(ok && *status == 43 && rotations == 8 && clears == 2);
    finish("PASS: xHCI USB HID without PS/2, reconnect, ring wrap, rotate, history, clear and exit\n",16);
}
