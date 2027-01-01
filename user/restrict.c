#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        puts("usage: restrict PATH [ARGS] (no helper elevation, network, JIT or child processes)");
        return 2;
    }
    if (cf_restrict(CF_RESTRICT_ALL) < 0) { perror("restrict"); return 1; }
    execv(argv[1], argv+1);
    perror(argv[1]);
    return 126;
}
