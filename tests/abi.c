/* The order below is the published x86-64 ABI 1. Extend by appending only. */
#include "../common/cfos_abi.h"
#include <stddef.h>
#include <stdio.h>

_Static_assert(CFOS_ABI_VERSION == 1 && CFOS_SYSCALL_VECTOR == 0x80, "ABI version");
_Static_assert(sizeof(struct stat) == 56 && offsetof(struct stat,st_uid) == 48, "stat");
_Static_assert(sizeof(cfos_dirent_t) == 280 && offsetof(cfos_dirent_t,inode) == 272, "dirent");
_Static_assert(sizeof(struct rlimit) == 16 && sizeof(struct pollfd) == 8, "resources");
_Static_assert(sizeof(struct cf_addr) == 6 && offsetof(struct cf_addr,port) == 4, "address");
_Static_assert(sizeof(struct cf_netinfo) == 32 && offsetof(struct cf_netinfo,driver) == 22, "network");
static const unsigned calls[] = {
    SYS_EXIT, SYS_READ, SYS_WRITE, SYS_OPEN, SYS_CLOSE, SYS_GETPID, SYS_FORK,
    SYS_EXEC, SYS_WAIT, SYS_SBRK, SYS_SLEEP, SYS_YIELD, SYS_GETTIME, SYS_SPAWN,
    SYS_READDIR, SYS_UNLINK, SYS_MKDIR, SYS_SPAWNV, SYS_SEEK, SYS_RMDIR, SYS_KILL,
    SYS_PIPE, SYS_DUP2, SYS_TTY_FG, SYS_ERROR, SYS_DMESG, SYS_GETCWD, SYS_CHDIR,
    SYS_STAT, SYS_FSTAT, SYS_RENAME, SYS_MMAP, SYS_MUNMAP, SYS_SIGNAL, SYS_SIGRETURN,
    SYS_WAITPID, SYS_POLL, SYS_GETRLIMIT, SYS_SETRLIMIT, SYS_ISATTY, SYS_CREDENTIAL,
    SYS_CHMOD, SYS_TTY_ROW, SYS_REPLACE, SYS_SEAL_RX, SYS_LINK, SYS_SYMLINK,
    SYS_READLINK, SYS_STATX, SYS_GROUPS, SYS_METADATA, SYS_SYNC, SYS_NET, SYS_THREAD,
    SYS_CHANNEL, SYS_RESTRICT, SYS_SEAL_RO
};
int main(void) {
    for (unsigned i = 0; i < sizeof calls/sizeof calls[0]; ++i) {
        if (calls[i] == i) continue;
        fprintf(stderr,"ABI 1: expected syscall %u, found %u\n",i,calls[i]);
        return 1;
    }
    puts("PASS: CFOS ABI 1 syscall numbers and x86-64 structure layouts");
}
