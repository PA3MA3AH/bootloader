#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <stdlib.h>

struct cfos_dir { int fd; struct dirent entry; };

DIR *opendir(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st)) { close(fd); return NULL; }
    if (st.st_type != CFOS_TYPE_DIR) { close(fd); errno = ENOTDIR; return NULL; }
    DIR *dir = malloc(sizeof(*dir));
    if (!dir) { close(fd); return NULL; }
    dir->fd = fd;
    return dir;
}

struct dirent *readdir(DIR *dir) {
    cfos_dirent_t item;
    if (cfos_readdir(dir->fd, &item) <= 0) return NULL;
    dir->entry.d_ino = item.inode;
    dir->entry.d_type = item.type;
    memcpy(dir->entry.d_name, item.name, sizeof(item.name));
    return &dir->entry;
}
void rewinddir(DIR *dir) { cfos_seek(dir->fd, 0, CFOS_SEEK_SET); }
int dirfd(DIR *dir) { return dir->fd; }
int closedir(DIR *dir) {
    int result = close(dir->fd);
    free(dir);
    return result;
}
