#ifndef CFOS_ABI_H
#define CFOS_ABI_H

#include <stdint.h>

/* CFOS x86-64 user ABI: INT 0x80. RAX = number/result, arguments in
 * RDI, RSI, RDX, R10, R8, R9. Errors return UINT64_MAX. */
#define CFOS_SYSCALL_VECTOR 0x80
#define CFOS_ABI_VERSION    1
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
#define SYS_ERROR           24
#define SYS_DMESG           25
#define SYS_GETCWD          26
#define SYS_CHDIR           27
#define SYS_STAT            28
#define SYS_FSTAT           29
#define SYS_RENAME          30
#define SYS_MMAP            31
#define SYS_MUNMAP          32
#define SYS_SIGNAL          33
#define SYS_SIGRETURN       34
#define SYS_WAITPID         35
#define SYS_POLL            36
#define SYS_GETRLIMIT       37
#define SYS_SETRLIMIT       38
#define SYS_ISATTY          39
#define SYS_CREDENTIAL      40
#define SYS_CHMOD           41
#define SYS_TTY_ROW         42
#define SYS_REPLACE         43
#define SYS_SEAL_RX         44
#define SYS_LINK            45
#define SYS_SYMLINK         46
#define SYS_READLINK        47
#define SYS_STATX           48
#define SYS_GROUPS          49
#define SYS_METADATA        50
#define SYS_SYNC            51
#define SYS_NET             52
#define SYS_THREAD          53
#define SYS_CHANNEL         54
#define SYS_RESTRICT        55
#define SYS_SEAL_RO         56
#define CF_NO_ELEVATE 1u
#define CF_NO_NET     2u
#define CF_NO_JIT     4u
#define CF_NO_CHILD   8u
#define CF_RESTRICT_ALL (CF_NO_ELEVATE | CF_NO_NET | CF_NO_JIT | CF_NO_CHILD)
enum { CF_THREAD_CREATE, CF_THREAD_JOIN, CF_THREAD_ID, CF_THREAD_CANCEL };
enum { CF_SOCKET, CF_BIND, CF_CONNECT, CF_LISTEN, CF_ACCEPT, CF_SEND, CF_RECV,
       CF_NET_INFO, CF_DHCP, CF_RESOLVE, CF_PING };
enum { CF_STREAM = 1, CF_DGRAM = 2 };
/* IPv4 in wire order, port in host order. */
struct cf_addr { uint8_t ip[4]; uint16_t port; };
struct cf_netinfo {
    uint8_t ip[4], mask[4], gateway[4], dns[4], mac[6];
    char driver[10];
};
enum { CF_CHOWN, CF_UMASK, CF_MKDIR };
#define CF_GROUP_MAX        16
enum { CF_TTY_SIZE, CF_TTY_CLEAR, CF_TTY_DRAW, CF_TTY_ROTATE };
enum { CF_GETUID, CF_GETGID, CF_SETUID, CF_SETGID,
       CF_GETEUID, CF_GETEGID, CF_SETEUID, CF_SETEGID };
#define CF_RLIMIT_NOFILE 0
#define CF_RLIMIT_DATA 1
struct rlimit { uint64_t rlim_cur, rlim_max; };
#define CF_POLLIN 1
#define CF_POLLOUT 4
#define CF_POLLERR 8
#define CF_POLLHUP 16
#define CF_POLLNVAL 32
struct pollfd { int fd; short events, revents; };
#define CF_WNOHANG          1
#define CF_PROT_READ 1
#define CF_PROT_WRITE 2
#define CF_MAP_PRIVATE 2
#define CF_MAP_SHARED 1
#define CF_MAP_ANONYMOUS 32

struct stat {
    uint64_t st_size, st_ino, st_atime, st_mtime, st_ctime;
    uint32_t st_mode, st_type;
    uint32_t st_uid, st_gid;
};

/* Preserve the -1 ABI. SYS_ERROR reports the calling task's last failure. */
enum cfos_error {
    CF_EPERM = 1, CF_ENOENT, CF_ESRCH, CF_EINTR, CF_EIO,
    CF_EBADF = 9, CF_ECHILD, CF_EAGAIN, CF_ENOMEM, CF_EACCES, CF_EFAULT,
    CF_EBUSY = 16, CF_EEXIST, CF_EXDEV, CF_ENOTDIR = 20, CF_EISDIR,
    CF_EINVAL, CF_EMFILE = 24, CF_ENOSPC = 28, CF_EPIPE = 32, CF_ERANGE = 34,
    CF_ENOSYS = 38
};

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
#define CFOS_O_EXCL         0x0040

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
