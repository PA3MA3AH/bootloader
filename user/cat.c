#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>

static int write_all(int fd, const char *buf, size_t size) {
    size_t done = 0;
    while (done < size) {
        ssize_t n = write(fd, buf + done, size - done);
        if (n <= 0) return 0;
        done += (size_t)n;
    }
    return 1;
}

static int copy_fd(int fd) {
    char buf[1024];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) return 0;
        if (!n) return 1;
        if (!write_all(1, buf, (size_t)n)) return 0;
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        puts("cat: missing path");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; ++i) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            printf("cat: %s: cannot open\n", argv[i]);
            result = 1;
            continue;
        }
        if (!copy_fd(fd)) {
            printf("cat: %s: read error\n", argv[i]);
            result = 1;
        }
        close(fd);
    }
    return result;
}
