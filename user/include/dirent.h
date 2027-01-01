#ifndef CFOS_DIRENT_H
#define CFOS_DIRENT_H
#include <cfos.h>
#define DT_REG CFOS_TYPE_FILE
#define DT_DIR CFOS_TYPE_DIR
#define DT_LNK CFOS_TYPE_SYMLINK
typedef struct cfos_dir DIR;
struct dirent {
    uint64_t d_ino;
    unsigned d_type;
    char d_name[CFOS_NAME_MAX];
};
DIR *opendir(const char *path);
struct dirent *readdir(DIR *);
void rewinddir(DIR *);
int dirfd(DIR *);
int closedir(DIR *);
#endif
