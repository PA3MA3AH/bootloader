#ifndef CFOS_ABI_H
#define CFOS_ABI_H

#include <stdint.h>

/* CFOS x86-64 user ABI: INT 0x80. RAX = number/result, arguments in
 * RDI, RSI, RDX, R10, R8, R9. Errors return UINT64_MAX. */
#define CFOS_SYSCALL_VECTOR 0x80
#define CFOS_PATH_MAX       1024
#define CFOS_NAME_MAX       256

#define SYS_EXIT            0
#define SYS_READ            1
#define SYS_WRITE           2
#define SYS_OPEN            3
#define SYS_CLOSE           4
#define SYS_GETPID          5
#define SYS_FORK            6
#define SYS_EXEC            7
#define SYS_WAIT            8
#define SYS_SBRK            9
#define SYS_SLEEP           10
#define SYS_YIELD           11
#define SYS_GETTIME         12
#define SYS_SPAWN           13
#define SYS_READDIR         14
#define SYS_UNLINK          15
#define SYS_MKDIR           16
#define SYS_SPAWNV          17
#define SYS_SEEK            18
#define SYS_RMDIR           19
#define SYS_KILL            20
#define SYS_PIPE            21
#define SYS_DUP2            22
#define SYS_TTY_FG          23

/* Minimal fatal-signal ABI. The default action of every signal is exit
 * with status 128 + signal; signal 0 only probes process existence. */
#define CFOS_SIGINT         2
#define CFOS_SIGKILL        9
#define CFOS_SIGTERM        15

/* File open flags and errno-like results are 1:1 with the VFS. */
#define CFOS_O_RDONLY       0x0001
#define CFOS_O_WRONLY       0x0002
#define CFOS_O_RDWR         0x0004
#define CFOS_O_CREAT        0x0008
#define CFOS_O_APPEND       0x0010
#define CFOS_O_TRUNC        0x0020

#define CFOS_SEEK_SET       0
#define CFOS_SEEK_CUR       1
#define CFOS_SEEK_END       2

#define CFOS_TYPE_FILE      1
#define CFOS_TYPE_DIR       2
#define CFOS_TYPE_SYMLINK   3
#define CFOS_TYPE_MOUNT     4

/* Layout is shared verbatim between kernel `sys_readdir` and libc. */
typedef struct cfos_dirent {
    char name[CFOS_NAME_MAX];
    uint64_t size;
    uint32_t type;
    uint32_t mode;
    uint64_t inode;
} cfos_dirent_t;

#endif
