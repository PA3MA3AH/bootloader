#include "db.h"
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <sys/stat.h>

static int trusted(int fd, struct stat *st, int secret) {
    return !fstat(fd,st) && st->st_type == CFOS_TYPE_FILE && !st->st_uid &&
           !(st->st_mode & (secret ? 0077 : 0022)) && st->st_size < DB_SIZE;
}

int load_text(const char *path, char data[DB_SIZE], int secret) {
    struct stat st;
    int fd = open(path,O_RDONLY);
    if (fd < 0) return 0;
    int ok = trusted(fd,&st,secret) && read(fd,data,st.st_size) == (ssize_t)st.st_size &&
             !memchr(data,0,st.st_size);
    if (ok) data[st.st_size] = 0;
    return close(fd) == 0 && ok;
}

int save_text(const char *path, const char *data) {
    struct stat st;
    int fd = open(path,O_RDWR);
    if (fd < 0) return 0;
    int ok = trusted(fd,&st,!strcmp(path,"/etc/shadow")) && strlen(data) < DB_SIZE &&
             !__cfos_syscall(SYS_REPLACE,fd,(uintptr_t)data,strlen(data),0,0,0);
    return close(fd) == 0 && ok;
}

int load_accounts(database_t *db) {
    static char passwd[DB_SIZE], group[DB_SIZE];
    return load_text("/etc/passwd",passwd,0) && load_text("/etc/group",group,0) &&
           parse_accounts(db,passwd,group);
}
