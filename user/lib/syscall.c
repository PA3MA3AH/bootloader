#include <cfos.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>

long __cfos_syscall(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3,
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

int close(int fd) {
    long r = result(__cfos_syscall(SYS_CLOSE, (uint64_t)(long)fd, 0, 0, 0, 0, 0));
    return r < 0 ? -1 : (int)r;
}

pid_t getpid(void) {
    return (pid_t)result(__cfos_syscall(SYS_GETPID, 0, 0, 0, 0, 0, 0));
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
    return execve(path, argv, NULL);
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

int cfos_readdir(int fd, cfos_dirent_t *entry) {
    return (int)result(__cfos_syscall(SYS_READDIR, (uint64_t)(long)fd,
                                      (uint64_t)(uintptr_t)entry, 0, 0, 0, 0));
}

int unlink(const char *path) {
    return result(__cfos_syscall(SYS_UNLINK, (uint64_t)(uintptr_t)path,
                                 0, 0, 0, 0, 0)) < 0 ? -1 : 0;
}

int mkdir(const char *path, unsigned int mode) {
    (void)mode;
    return result(__cfos_syscall(SYS_MKDIR, (uint64_t)(uintptr_t)path,
                                 0, 0, 0, 0, 0)) < 0 ? -1 : 0;
}

int rmdir(const char *path) {
    return result(__cfos_syscall(SYS_RMDIR, (uint64_t)(uintptr_t)path,
                                 0, 0, 0, 0, 0)) < 0 ? -1 : 0;
}

void _exit(int status) {
    (void)__cfos_syscall(SYS_EXIT, (uint64_t)(uint32_t)status, 0, 0, 0, 0, 0);
    for (;;) __asm__ volatile ("hlt");
}

void exit(int status) {
    _exit(status);
}
