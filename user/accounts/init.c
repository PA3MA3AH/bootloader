#include <stdio.h>
#include <unistd.h>

int main(void) {
    if (getuid() || geteuid()) return 1;
    unlink("/etc/.accounts-lock"); /* prior boot interrupted during an update */
    for (;;) {
        int pid = cfos_spawn("/login.elf");
        if (pid < 0) {
            puts("init: cannot start login");
            return 1;
        }
        long status = cfos_wait(pid);
        if (status < 0) return 1;
        if (status) cfos_sleep(500);
    }
}
