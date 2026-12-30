#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        puts("ls: missing path");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; ++i) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            printf("ls: %s: cannot open\n", argv[i]);
            result = 1;
            continue;
        }
        cfos_dirent_t entry;
        int n;
        while ((n = cfos_readdir(fd, &entry)) > 0)
            printf("%s%s\n", entry.name, entry.type == CFOS_TYPE_DIR ? "/" : "");
        if (n < 0) {
            printf("ls: %s: read error\n", argv[i]);
            result = 1;
        }
        close(fd);
    }
    return result;
}
