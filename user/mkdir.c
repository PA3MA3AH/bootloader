#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        puts("mkdir: missing path");
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; ++i) {
        if (mkdir(argv[i], 0755) < 0) {
            printf("mkdir: %s: cannot create directory\n", argv[i]);
            result = 1;
        }
    }
    return result;
}
