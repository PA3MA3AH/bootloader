#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <poll.h>

static int snapshot(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = 0;
    return 1;
}

static const char *field(char *buf, const char *key) {
    char *start = strstr(buf, key);
    return start ? start + strlen(key) : "?";
}

static int processes(void) {
    int fd = open("/proc", O_RDONLY);
    if (fd < 0) return 1;
    puts("PID    PPID   STATE  HEAP(B)    NAME");
    cfos_dirent_t e;
    int r;
    while ((r = cfos_readdir(fd, &e)) > 0) {
        if (e.type != CFOS_TYPE_DIR) continue;
        char path[64], buf[512];
        snprintf(path, sizeof(path), "/proc/%s/status", e.name);
        if (!snapshot(path, buf, sizeof(buf))) continue;
        const char *parent = field(buf, "PPid: "), *state = field(buf, "State: ");
        const char *heap = field(buf, "Heap: "), *name = field(buf, "Name: ");
        printf("%-6s %-6d %-6c %-10ld %s", e.name, atoi(parent), *state,
               strtol(heap, NULL, 10), name);
    }
    close(fd);
    return r < 0;
}

int main(int argc, char **argv) {
    if (!argc) return 1;
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    if (!strncmp(name, "ps", 2)) return processes();
    int top = !strncmp(name, "top", 3);
    int repeat = top && isatty(1) && argc == 1;
    const char *path = !strncmp(name, "uname", 5) ? "/proc/version" : "/proc/meminfo";
    do {
        char buf[512];
        if (!snapshot(path, buf, sizeof(buf))) return 1;
        printf("%s", buf);
        if (top && processes()) return 1;
        if (repeat) {
            puts("q to quit");
            struct pollfd key = {0, POLLIN, 0};
            int r = poll(&key, 1, 1000);
            char ch;
            if (r < 0 || (r && (read(0, &ch, 1) != 1 || ch == 'q'))) break;
        }
    } while (repeat);
    return 0;
}
