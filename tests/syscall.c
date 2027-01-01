/* Host test: Clang UBSan checks the type of indirect calls in syscall_dispatch. */
#include "../kernel/syscall.h"
#include "../kernel/sched.h"
#include <assert.h>
#include <stdio.h>

static task_t current = { .tid = 42 };
static unsigned yields, exits;

task_t *task_get_current(void) { return &current; }
void sched_yield(void) { ++yields; }
/* Allow sys_exit to return so we can inspect its full 64-bit argument. */
void sched_exit_current(void) { ++exits; }
int sched_sleep_ms(uint32_t ms) { return ms == 17; }
uint64_t timer_ticks(void) { return 1250; }
uint32_t timer_hz(void) { return 1000; }

/* Dispatcher-only doubles. The real user pointers and files run in QEMU. */
uint64_t sys_read(uint64_t fd, uint64_t buf, uint64_t n) { return fd ^ buf ^ n; }
uint64_t sys_write(uint64_t fd, uint64_t buf, uint64_t n) { return fd + buf + n; }
uint64_t sys_open(uint64_t path, uint64_t flags) { return path + flags; }
uint64_t sys_close(uint64_t fd) { return fd; }
uint64_t sys_sync(uint64_t fd, uint64_t all) { return fd + all; }
int process_syscall_allowed(task_t *t, uint64_t n) { (void)t; (void)n; return 1; }
uint64_t sys_thread(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e,uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_channel(uint64_t a,uint64_t b) { return a+b; }
uint64_t sys_seal_ro(uint64_t a,uint64_t b) { return a+b; }
uint64_t sys_net(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e,uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_spawn(uint64_t path) { return path + 1; }
uint64_t sys_spawnv(uint64_t path, uint64_t argv) { return path + argv; }
uint64_t sys_wait(uint64_t pid) { return pid - 1; }
uint64_t sys_sbrk(int64_t delta) { return delta < 0 ? 17 : 42; }
uint64_t sys_readdir(uint64_t fd, uint64_t out) { return fd + out; }
uint64_t sys_unlink(uint64_t path) { return path - 1; }
uint64_t sys_mkdir(uint64_t path) { return path - 2; }
uint64_t sys_rmdir(uint64_t path) { return path - 3; }
uint64_t sys_seek(uint64_t fd, int64_t offset, uint64_t whence) {
    return fd + (uint64_t)offset + whence;
}
uint64_t sys_fork(void) { return 0x1234; }
uint64_t sys_exec(uint64_t path, uint64_t argv, uint64_t envp) { return path ^ argv ^ envp; }
uint64_t sys_kill(uint64_t pid, uint64_t sig) { return pid + sig; }
uint64_t sys_pipe(uint64_t out) { return out + 1; }
uint64_t sys_dup2(uint64_t oldfd, uint64_t newfd) { return oldfd + newfd; }
uint64_t sys_tty_fg(uint64_t pid) { return pid + 2; }
uint64_t sys_getcwd(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_chdir(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_stat(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_fstat(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_rename(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_link(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_symlink(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_readlink(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_munmap(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_sigreturn(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_getrlimit(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_setrlimit(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_isatty(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_credential(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_metadata(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e,uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_groups(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e,uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_statx(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e,uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_chmod(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_seal_rx(uint64_t a, uint64_t b) { return a+b; }
uint64_t sys_tty_row(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e,uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_replace(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e,uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_poll(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_waitpid(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_signal(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_mmap(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    return a+b+c+d+e+f;
}
uint64_t sys_dmesg(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    return a+b+c+d+e+f;
}

static const uint64_t status = 0xabcdef0123456789ULL;

static uint64_t dispatch(uint64_t num) {
    return syscall_dispatch(num, status, 2, 3, 4, 5, 6);
}

static uint64_t probe(uint64_t a, uint64_t b, uint64_t c,
                      uint64_t d, uint64_t e, uint64_t f) {
    assert(a == status && b == 2 && c == 3 && d == 4 && e == 5 && f == 6);
    return ~status;
}

int main(void) {
    assert(!syscall_is_initialized());
    assert(dispatch(SYS_GETPID) == UINT64_MAX);
    syscall_init();
    assert(syscall_is_initialized());
    assert(dispatch(SYS_GETPID) == current.tid);
    assert(dispatch(SYS_SYNC) == status + 2);
    assert(dispatch(SYS_YIELD) == 0 && yields == 1);
    assert(dispatch(SYS_EXIT) == status && exits == 1);
    assert(syscall_dispatch(SYS_SLEEP, 17, 0, 0, 0, 0, 0) == 0);
    assert(sys_sleep(18) == UINT64_MAX && sys_sleep((1ULL << 32) + 17) == UINT64_MAX);
    assert(dispatch(SYS_GETTIME) == 1250);

    assert(dispatch(SYS_READ) == (status ^ 2 ^ 3));
    assert(dispatch(SYS_WRITE) == status + 5);
    assert(dispatch(SYS_OPEN) == status + 2);
    assert(dispatch(SYS_CLOSE) == status);
    assert(dispatch(SYS_SPAWN) == status + 1 && dispatch(SYS_WAIT) == status - 1);
    assert(dispatch(SYS_SPAWNV) == status + 2);
    assert(dispatch(SYS_READDIR) == status + 2);
    assert(dispatch(SYS_UNLINK) == status - 1);
    assert(dispatch(SYS_LINK) == status + 2 && dispatch(SYS_SYMLINK) == status + 2);
    assert(dispatch(SYS_READLINK) == status + 20);
    assert(dispatch(SYS_MKDIR) == status - 2);
    assert(dispatch(SYS_RMDIR) == status - 3);
    assert(syscall_dispatch(SYS_SEEK, status, (uint64_t)-5, 2, 0, 0, 0) == status - 3);
    assert(dispatch(SYS_SBRK) == 17);
    assert(dispatch(SYS_FORK) == 0x1234);
    assert(dispatch(SYS_EXEC) == (status ^ 1));
    assert(dispatch(SYS_KILL) == status + 2);
    assert(dispatch(SYS_PIPE) == status + 1);
    assert(dispatch(SYS_DUP2) == status + 2);
    assert(dispatch(SYS_TTY_FG) == status + 2);

    assert(dispatch(SYSCALL_MAX - 1) == UINT64_MAX);
    assert(dispatch(SYS_ERROR) == CF_ENOSYS);
    assert(dispatch(SYS_GETPID) == current.tid && dispatch(SYS_ERROR) == CF_ENOSYS);
    assert(sys_fail(CF_EFAULT) == UINT64_MAX && dispatch(SYS_ERROR) == CF_EFAULT);
    syscall_register(SYSCALL_MAX - 1, probe);
    assert(dispatch(SYSCALL_MAX - 1) == ~status);
    syscall_register(SYSCALL_MAX, probe);
    assert(dispatch(SYSCALL_MAX) == UINT64_MAX);
    assert(dispatch((1ULL << 32) + SYS_GETPID) == UINT64_MAX);
    syscall_init();
    assert(dispatch(SYSCALL_MAX - 1) == UINT64_MAX);
    assert(dispatch(SYS_GETPID) == current.tid);
    assert(yields == 1 && exits == 1);
    puts("PASS: syscall dispatch, six arguments, exit status, yield, bounds and reset");
}
