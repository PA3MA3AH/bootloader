#include "shell.h"
#include "process.h"
#include "partition.h"

/* Preserve the F5 spelling. The compiler and its output execute in cc.elf. */
int shell_tcc_dispatch(SHELL *sh) {
    const char *args = sh->input + 2;
    while (*args == ' ') ++args;
    if (*args == '/') ++args;
    char name[PARTITION_NAME_MAX];
    unsigned n = 0;
    while (*args && *args != ' ' && n + 1 < sizeof(name)) name[n++] = *args++;
    name[n] = 0;
    if (*args != ' ' || !partition_find_by_name(name)) goto usage;
    while (*args == ' ') ++args;
    if (*args == '/') ++args;
    if (!*args) goto usage;
    char path[PARTITION_NAME_MAX + SHELL_INPUT_MAX + 2] = "/";
    n = 1;
    for (unsigned i = 0; name[i]; ++i) path[n++] = name[i];
    path[n++] = '/';
    while (*args) path[n++] = *args++;
    path[n] = 0;
    const char *argv[] = {"/cc.elf", path, NULL};
    uint32_t pid = process_spawn_argv(argv[0], argv, 2), status;
    if (!pid || !process_wait(pid, &status)) {
        console_write(sh->con, "cc: cannot run /cc.elf\n");
        return -1;
    }
    console_printf(sh->con, "Exit code: %u\n", status);
    return status;
usage:
    console_write(sh->con, "Usage: cc <partition> <file.c>\n");
    return -1;
}
