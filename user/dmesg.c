#include <cfos.h>
#include <unistd.h>

int main(void) {
    char buf[4096];
    long n = __cfos_syscall(SYS_DMESG, (uintptr_t)buf, sizeof(buf), 0, 0, 0, 0);
    return n < 0 || write(1, buf, (size_t)n) != n;
}
