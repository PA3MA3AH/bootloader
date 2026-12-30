#ifndef CFOS_TEST_CHECK_H
#define CFOS_TEST_CHECK_H
#include "../kernel/io.h"
#include <stddef.h>
static _Noreturn void finish(const char *msg, uint8_t status) {
    while (*msg) outb(0xe9, *msg++);
    outb(0xf4, status);
    for (;;) __asm__ volatile ("cli; hlt");
}
#define CHECK(expr) do { if (!(expr)) finish("FAIL: " #expr "\n", 17); } while (0)
extern void __real_syscall_init(void);
#endif
