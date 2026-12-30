#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        puts("rm: missing path");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; ++i) {
        if (unlink(argv[i]) == 0 || rmdir(argv[i]) == 0) continue;
        printf("rm: %s: cannot remove\n", argv[i]);
        result = 1;
    }
    return result;
}
