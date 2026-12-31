#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include "../kernel/cfe.h"

#define CFOS_USER 1
#define FAT32_NAME_MAX CFOS_PATH_MAX
#define kmalloc malloc
#define krealloc realloc
#define kfree free
#define console_printf(con, ...) printf(__VA_ARGS__)
static char cells[512];
static int started;

static int load_text(const char *path, uint8_t **data, uint32_t *len, int *fresh) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        if (!fresh || errno != ENOENT) return 0;
        *fresh = 1;
        return 1;
    }
    struct stat st;
    int ok = !fstat(fd, &st) && st.st_type == CFOS_TYPE_FILE && st.st_size <= (4U << 20);
    if (ok) {
        *len = st.st_size;
        *data = malloc(*len + 1);
        ok = *data && read(fd, *data, *len + 1) == *len;
        if (!ok) free(*data);
    }
    close(fd);
    return ok;
}

void console_set_colors(CONSOLE *c, uint32_t fg, uint32_t bg) {
    c->fg_color = fg;
    c->bg_color = bg;
}
void console_putchar(CONSOLE *c, char ch) {
    if (c->cursor_x < sizeof(cells)) cells[c->cursor_x++] = ch;
}
void console_clear(CONSOLE *c) {
    (void)c;
    if (__cfos_syscall(SYS_TTY_ROW, CF_TTY_CLEAR, 0, 0, 0, 0, 0)) _exit(1);
}
char keyboard_getchar(void) {
    char ch;
    if (read(0, &ch, 1) != 1) _exit(1);
    return ch;
}

#include "../kernel/cfe_config.c"
#include "../kernel/cfe.c"

int main(int argc, char **argv) {
    int vim = argc == 3 && !strcmp(argv[2], "-kbp-vim");
    if ((argc != 2 && !vim) || !isatty(0) || !isatty(1)) {
        puts("usage: cfe FILE [-kbp-vim] (requires a terminal)");
        return 2;
    }
    long size = __cfos_syscall(SYS_TTY_ROW, CF_TTY_SIZE, 0, 0, 0, 0, 0);
    if (size < 0) return 1;
    CONSOLE screen = {.cols=(uint32_t)size, .rows=size >> 32};
    if (screen.cols > sizeof(cells) || screen.cols < 4 || screen.rows < 4) return 1;
    PARTITION_INFO unused = {0};
    cfe_run(&screen, &unused, argv[1], vim);
    return !started;
}
