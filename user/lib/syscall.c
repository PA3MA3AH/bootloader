#include <cfos.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <poll.h>
#include <sys/resource.h>

int getrlimit(int kind, struct rlimit *out) {
    return __cfos_syscall(SYS_GETRLIMIT, kind, (uintptr_t)out, 0, 0, 0, 0);
}

int setrlimit(int kind, const struct rlimit *in) {
    return __cfos_syscall(SYS_SETRLIMIT, kind, (uintptr_t)in, 0, 0, 0, 0);
}

int poll(struct pollfd *fds, size_t count, int timeout_ms) {
    return __cfos_syscall(SYS_POLL, (uintptr_t)fds, count, timeout_ms, 0, 0, 0);
}

pid_t waitpid(pid_t pid, int *status, int options) {
    return __cfos_syscall(SYS_WAITPID, pid, (uintptr_t)status, options, 0, 0, 0);
}
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <errno.h>
#include <signal.h>
#include <threads.h>

static void worker_main(cf_worker fn, void *arg) { _exit(fn(arg)); }
int cf_thread_create(cf_worker fn,void *arg) {
    return __cfos_syscall(SYS_THREAD,CF_THREAD_CREATE,(uintptr_t)worker_main,
                          (uintptr_t)fn,(uintptr_t)arg,0,0);
}
int cf_thread_join(int tid,int *result) {
    long rc = __cfos_syscall(SYS_THREAD,CF_THREAD_JOIN,tid,0,0,0,0);
    if (rc < 0) return -1;
    if (result) *result = (int)rc;
    return 0;
}
int cf_thread_cancel(int tid) {
    return __cfos_syscall(SYS_THREAD,CF_THREAD_CANCEL,tid,0,0,0,0);
}
int cf_thread_id(void) {
    return __cfos_syscall(SYS_THREAD,CF_THREAD_ID,0,0,0,0,0);
}
int cf_channel(int fds[2]) { return __cfos_syscall(SYS_CHANNEL,(uintptr_t)fds,0,0,0,0,0); }
int cf_openpty(int fds[2]) { return __cfos_syscall(SYS_CHANNEL,(uintptr_t)fds,1,0,0,0,0); }
int cf_restrict(unsigned bits) { return __cfos_syscall(SYS_RESTRICT,bits,0,0,0,0,0); }

uid_t getuid(void) { return __cfos_syscall(SYS_CREDENTIAL, CF_GETUID, 0, 0, 0, 0, 0); }
gid_t getgid(void) { return __cfos_syscall(SYS_CREDENTIAL, CF_GETGID, 0, 0, 0, 0, 0); }
int setuid(uid_t id) { return __cfos_syscall(SYS_CREDENTIAL, CF_SETUID, id, 0, 0, 0, 0); }
int setgid(gid_t id) { return __cfos_syscall(SYS_CREDENTIAL, CF_SETGID, id, 0, 0, 0, 0); }
uid_t geteuid(void) { return __cfos_syscall(SYS_CREDENTIAL, CF_GETEUID, 0, 0, 0, 0, 0); }
gid_t getegid(void) { return __cfos_syscall(SYS_CREDENTIAL, CF_GETEGID, 0, 0, 0, 0, 0); }
int seteuid(uid_t id) { return __cfos_syscall(SYS_CREDENTIAL, CF_SETEUID, id, 0, 0, 0, 0); }
int setegid(gid_t id) { return __cfos_syscall(SYS_CREDENTIAL, CF_SETEGID, id, 0, 0, 0, 0); }
int getgroups(int count, gid_t *groups) {
    return __cfos_syscall(SYS_GROUPS,0,count,(uintptr_t)groups,0,0,0);
}
int setgroups(size_t count, const gid_t *groups) {
    return __cfos_syscall(SYS_GROUPS,1,count,(uintptr_t)groups,0,0,0);
}
int chmod(const char *path, unsigned mode) {
    return __cfos_syscall(SYS_CHMOD, (uintptr_t)path, mode, 0, 0, 0, 0);
}
int chown(const char *path, uid_t uid, gid_t gid) {
    return __cfos_syscall(SYS_METADATA,CF_CHOWN,(uintptr_t)path,uid,gid,0,0);
}
unsigned umask(unsigned mask) {
    return __cfos_syscall(SYS_METADATA,CF_UMASK,0,mask,0,0,0);
}

__attribute__((naked)) static void restore_signal(void) {
    __asm__ volatile ("mov %0, %%eax; int $0x80; ud2" :: "i"(SYS_SIGRETURN));
}

sighandler_t signal(int sig, sighandler_t handler) {
    return (sighandler_t)__cfos_syscall(SYS_SIGNAL, sig, (uintptr_t)handler,
                                      (uintptr_t)restore_signal, 0, 0, 0);
}

int errno;
char **environ;

static long raw(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3,
                    uint64_t a4, uint64_t a5, uint64_t a6) {
    register uint64_t r10 __asm__("r10") = a4;
    register uint64_t r8 __asm__("r8") = a5;
    register uint64_t r9 __asm__("r9") = a6;
    register uint64_t rax __asm__("rax") = num;
    register uint64_t rdi __asm__("rdi") = a1;
    register uint64_t rsi __asm__("rsi") = a2;
    register uint64_t rdx __asm__("rdx") = a3;
    __asm__ volatile ("int $0x80"
        : "+r"(rax)
        : "r"(rdi), "r"(rsi), "r"(rdx), "r"(r10), "r"(r8), "r"(r9)
        : "rcx", "r11", "memory");
    return (long)rax;
}

long __cfos_syscall(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3,
                    uint64_t a4, uint64_t a5, uint64_t a6) {
    long result = raw(num, a1, a2, a3, a4, a5, a6);
    if (result == -1) errno = (int)raw(SYS_ERROR, 0, 0, 0, 0, 0, 0);
    return result;
}

static long result(uint64_t raw) {
    return raw == UINT64_MAX ? -1 : (long)raw;
}

ssize_t read(int fd, void *buf, size_t count) {
    return result(__cfos_syscall(SYS_READ, (uint64_t)(long)fd,
                                 (uint64_t)(uintptr_t)buf, count, 0, 0, 0));
}

ssize_t write(int fd, const void *buf, size_t count) {
    return result(__cfos_syscall(SYS_WRITE, (uint64_t)(long)fd,
                                 (uint64_t)(uintptr_t)buf, count, 0, 0, 0));
}

int open(const char *path, int flags, ...) {
    long r = result(__cfos_syscall(SYS_OPEN, (uint64_t)(uintptr_t)path,
                                   (uint64_t)(int64_t)flags, 0, 0, 0, 0));
    return r < 0 || r > INT32_MAX ? -1 : (int)r;
}

int link(const char *from, const char *to) {
    return __cfos_syscall(SYS_LINK, (uintptr_t)from, (uintptr_t)to, 0, 0, 0, 0);
}
int symlink(const char *target, const char *to) {
    return __cfos_syscall(SYS_SYMLINK, (uintptr_t)target, (uintptr_t)to, 0, 0, 0, 0);
}
ssize_t readlink(const char *path, char *buf, size_t count) {
    return __cfos_syscall(SYS_READLINK, (uintptr_t)path, (uintptr_t)buf, count, 0, 0, 0);
}
int rename(const char *from, const char *to) {
    return __cfos_syscall(SYS_RENAME, (uintptr_t)from, (uintptr_t)to, 0, 0, 0, 0);
}

int stat(const char *path, struct stat *out) {
    return __cfos_syscall(SYS_STATX, (uintptr_t)path, (uintptr_t)out, 0, 0, 0, 0);
}

int fstat(int fd, struct stat *out) {
    return __cfos_syscall(SYS_STATX, fd, (uintptr_t)out, 1, 0, 0, 0);
}

int chdir(const char *path) {
    return __cfos_syscall(SYS_CHDIR, (uintptr_t)path, 0, 0, 0, 0, 0);
}

char *getcwd(char *buf, size_t cap) {
    return __cfos_syscall(SYS_GETCWD, (uintptr_t)buf, cap, 0, 0, 0, 0) ? NULL : buf;
}

int isatty(int fd) {
    return __cfos_syscall(SYS_ISATTY, fd, 0, 0, 0, 0, 0) == 1;
}

int close(int fd) {
    long r = result(__cfos_syscall(SYS_CLOSE, (uint64_t)(long)fd, 0, 0, 0, 0, 0));
    return r < 0 ? -1 : (int)r;
}
int fsync(int fd) { return __cfos_syscall(SYS_SYNC, fd, 0, 0, 0, 0, 0); }
int sync(void) { return __cfos_syscall(SYS_SYNC, 0, 1, 0, 0, 0, 0); }

pid_t getpid(void) {
    return (pid_t)result(__cfos_syscall(SYS_GETPID, 0, 0, 0, 0, 0, 0));
}

void *mmap(void *addr, size_t size, int prot, int flags, int fd, off_t offset) {
    return (void *)__cfos_syscall(SYS_MMAP, (uintptr_t)addr, size, prot, flags, fd, offset);
}

int munmap(void *addr, size_t size) {
    return __cfos_syscall(SYS_MUNMAP, (uintptr_t)addr, size, 0, 0, 0, 0);
}

void *sbrk(long delta) {
    return (void *)(uintptr_t)__cfos_syscall(SYS_SBRK, (uint64_t)(int64_t)delta,
                                             0, 0, 0, 0, 0);
}

int cfos_sleep(unsigned int ms) {
    return result(__cfos_syscall(SYS_SLEEP, ms, 0, 0, 0, 0, 0)) < 0 ? -1 : 0;
}

void cfos_yield(void) {
    (void)__cfos_syscall(SYS_YIELD, 0, 0, 0, 0, 0, 0);
}

unsigned long long cfos_gettime_ms(void) {
    long r = result(__cfos_syscall(SYS_GETTIME, 0, 0, 0, 0, 0, 0));
    return r < 0 ? 0 : (unsigned long long)r;
}

int cfos_spawn(const char *path) {
    long r = result(__cfos_syscall(SYS_SPAWN, (uint64_t)(uintptr_t)path,
                                   0, 0, 0, 0, 0));
    return r < 0 || r > INT32_MAX ? -1 : (int)r;
}

int cfos_spawnv(const char *path, char *const argv[]) {
    long r = result(__cfos_syscall(SYS_SPAWNV, (uint64_t)(uintptr_t)path,
                                   (uint64_t)(uintptr_t)argv, 0, 0, 0, 0));
    return r < 0 || r > INT32_MAX ? -1 : (int)r;
}

pid_t fork(void) {
    long r = result(__cfos_syscall(SYS_FORK, 0, 0, 0, 0, 0, 0));
    return (pid_t)r;
}

int execve(const char *path, char *const argv[], char *const envp[]) {
    long r = result(__cfos_syscall(SYS_EXEC, (uint64_t)(uintptr_t)path,
                                   (uint64_t)(uintptr_t)argv,
                                   (uint64_t)(uintptr_t)envp, 0, 0, 0));
    return r < 0 ? -1 : (int)r;
}

int execv(const char *path, char *const argv[]) {
    return execve(path, argv, environ);
}

int cfos_kill(int pid, int sig) {
    return result(__cfos_syscall(SYS_KILL, (uint64_t)(int64_t)pid,
                                 (uint64_t)(int64_t)sig, 0, 0, 0, 0)) < 0 ? -1 : 0;
}

int kill(pid_t pid, int sig) {
    return cfos_kill(pid, sig);
}

int pipe(int fds[2]) {
    return result(__cfos_syscall(SYS_PIPE, (uint64_t)(uintptr_t)fds,
                                 0, 0, 0, 0, 0)) < 0 ? -1 : 0;
}

int dup2(int oldfd, int newfd) {
    long r = result(__cfos_syscall(SYS_DUP2, (uint64_t)(int64_t)oldfd,
                                   (uint64_t)(int64_t)newfd, 0, 0, 0, 0));
    return r < 0 ? -1 : (int)r;
}

int cfos_tty_fg(int pid) {
    return result(__cfos_syscall(SYS_TTY_FG, (uint64_t)(int64_t)pid,
                                 0, 0, 0, 0, 0)) < 0 ? -1 : 0;
}

long cfos_wait(int pid) {
    return result(__cfos_syscall(SYS_WAIT, (uint64_t)(int64_t)pid,
                                 0, 0, 0, 0, 0));
}

off_t cfos_seek(int fd, off_t offset, int whence) {
    return result(__cfos_syscall(SYS_SEEK, (uint64_t)(long)fd,
                                 (uint64_t)(int64_t)offset,
                                 (uint64_t)(int64_t)whence, 0, 0, 0));
}
off_t lseek(int fd, off_t offset, int whence) { return cfos_seek(fd, offset, whence); }

int cfos_readdir(int fd, cfos_dirent_t *entry) {
    return (int)result(__cfos_syscall(SYS_READDIR, (uint64_t)(long)fd,
                                      (uint64_t)(uintptr_t)entry, 0, 0, 0, 0));
}

int unlink(const char *path) {
    return result(__cfos_syscall(SYS_UNLINK, (uint64_t)(uintptr_t)path,
                                 0, 0, 0, 0, 0)) < 0 ? -1 : 0;
}

int mkdir(const char *path, unsigned int mode) {
    return __cfos_syscall(SYS_METADATA,CF_MKDIR,(uintptr_t)path,mode,0,0,0);
}

int rmdir(const char *path) {
    return result(__cfos_syscall(SYS_RMDIR, (uint64_t)(uintptr_t)path,
                                 0, 0, 0, 0, 0)) < 0 ? -1 : 0;
}

void _exit(int status) {
    (void)__cfos_syscall(SYS_EXIT, (uint64_t)(uint32_t)status, 0, 0, 0, 0, 0);
    for (;;) __asm__ volatile ("hlt");
}

void (*__cfos_flush_streams)(void);
static void (*callbacks[32])(void);
static unsigned callback_count;

int atexit(void (*callback)(void)) {
    if (!callback || callback_count == sizeof(callbacks)/sizeof(*callbacks)) return -1;
    callbacks[callback_count++] = callback;
    return 0;
}

void __cfos_finish(void) {
    while (callback_count) callbacks[--callback_count]();
    if (__cfos_flush_streams) __cfos_flush_streams();
}

void abort(void) { _exit(134); }

void exit(int status) {
    __cfos_finish();
    _exit(status);
}
