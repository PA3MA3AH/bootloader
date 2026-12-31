#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <string.h>

static int emit(int fd, const char *p, size_t n) {
    while (n) {
        ssize_t r = write(fd, p, n);
        if (r <= 0) return 0;
        n -= r;
        p += r;
    }
    return 1;
}

static int copy(const char *src, const char *dest) {
    int in = open(src, O_RDONLY);
    if (in < 0) return 1;
    int out = open(dest, O_WRONLY | O_CREAT | O_EXCL);
    if (out < 0) { close(in); return 1; }
    char buf[4096];
    ssize_t n;
    while ((n = read(in, buf, sizeof(buf))) > 0)
        if (!emit(out, buf, n)) break;
    int failed = close(out) || n != 0;
    close(in);
    if (failed) unlink(dest);
    return failed;
}

static int grep(int fd, const char *pattern) {
    char buf[1024], *line = NULL;
    size_t len = 0, cap = 0;
    int result = 1;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) { result = 2; break; }
        for (ssize_t i = 0; i < n || (!n && len); ++i) {
            if (len + 2 > cap) {
                cap = cap ? cap * 2 : 256;
                char *more = realloc(line, cap);
                if (!more) { free(line); return 2; }
                line = more;
            }
            if (n && buf[i] != '\n') { line[len++] = buf[i]; continue; }
            line[len] = 0;
            if (strstr(line, pattern)) {
                line[len++] = '\n';
                if (!emit(1, line, len)) { free(line); return 2; }
                result = 0;
            }
            len = 0;
        }
        if (!n) break;
    }
    free(line);
    return result;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    if (!strncmp(name, "grep", 4)) {
        if (argc > 3) return 2;
        int fd = argc == 3 ? open(argv[2], O_RDONLY) : 0;
        if (fd < 0) return 2;
        int result = grep(fd, argv[1]);
        if (argc == 3) close(fd);
        return result;
    }
    if (!strncmp(name, "touch", 5)) {
        for (int i = 1; i < argc; ++i) {
            int fd = open(argv[i], O_CREAT | O_WRONLY);
            if (fd < 0 || close(fd)) return 1;
        }
        return 0;
    }
    if (argc != 3) return 2;
    if (!strncmp(name, "cp", 2)) return copy(argv[1], argv[2]);
    return rename(argv[1], argv[2]) != 0;
}
