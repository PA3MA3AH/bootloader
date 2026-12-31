#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Keep the final slash, including the one in /init.elf. */
static int sibling(const char *self, const char *name, char *out, size_t cap) {
    const char *slash = strrchr(self, '/');
    if (!slash) return 0;
    size_t dir_len = (size_t)(slash - self) + 1;
    size_t name_len = strlen(name);
    if (dir_len + name_len + 1 > cap) return 0;
    memcpy(out, self, dir_len);
    memcpy(out + dir_len, name, name_len + 1);
    return 1;
}

int main(int argc, char **argv) {
    char path[CFOS_PATH_MAX];
    const char *shell;
    if (argc < 1 || !argv || !argv[0]) return 1;
    if (argc >= 2 && argv[1] && argv[1][0]) {
        if (strlen(argv[1]) >= sizeof(path)) return 1;
        shell = argv[1];
    } else {
        if (!sibling(argv[0], "sh.elf", path, sizeof(path))) {
            printf("init: cannot derive shell path from %s\n", argv[0]);
            return 1;
        }
        shell = path;
    }
    /* Explicit programs run once. A failed interactive shell gets three
     * retries; preserve ordinary exit codes for the boot supervisor. */
    for (unsigned attempts = 0; ; ++attempts) {
        printf("init: starting %s\n", shell);
        int pid = cfos_spawn(shell);
        if (pid < 0) {
            printf("init: cannot start %s\n", shell);
            return 1;
        }
        long status = cfos_wait(pid);
        if (status < 0) {
            printf("init: wait failed for pid %d\n", pid);
            return 1;
        }
        printf("init: pid %d exited with status %ld\n", pid, status);
        if (argc > 1 || status < 128 || attempts == 3) return (int)status;
        cfos_tty_fg(0);
        cfos_sleep(100U << attempts);
    }
}
