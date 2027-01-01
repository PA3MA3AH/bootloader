#include "syscall.h"
#include "sockets.h"
#include "process.h"
#include "task.h"
#include "sched.h"
#include "interrupts.h"
#include <stddef.h>

static int syscall_initialized = 0;
static syscall_handler_t syscall_table[SYSCALL_MAX];

/* The dispatcher always passes six words. Direct callers, including
 * task_return_asm, use the individual sys_* signatures. */
static uint64_t handle_exit(uint64_t status, uint64_t a2, uint64_t a3,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_exit(status);
}

static uint64_t handle_read(uint64_t fd, uint64_t buf, uint64_t count,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a4; (void)a5; (void)a6;
    return sys_read(fd, buf, count);
}

static uint64_t handle_write(uint64_t fd, uint64_t buf, uint64_t count,
                             uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a4; (void)a5; (void)a6;
    return sys_write(fd, buf, count);
}

static uint64_t handle_open(uint64_t path, uint64_t flags, uint64_t a3,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_open(path, flags);
}

static uint64_t handle_close(uint64_t fd, uint64_t a2, uint64_t a3,
                             uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_close(fd);
}

static uint64_t handle_spawn(uint64_t path, uint64_t a2, uint64_t a3,
                             uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_spawn(path);
}

static uint64_t handle_spawnv(uint64_t path, uint64_t argv, uint64_t a3,
                              uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_spawnv(path, argv);
}

static uint64_t handle_wait(uint64_t pid, uint64_t a2, uint64_t a3,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_wait(pid);
}

static uint64_t handle_sbrk(uint64_t delta, uint64_t a2, uint64_t a3,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_sbrk((int64_t)delta);
}

static uint64_t handle_readdir(uint64_t fd, uint64_t out, uint64_t a3,
                               uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_readdir(fd, out);
}

static uint64_t handle_unlink(uint64_t path, uint64_t a2, uint64_t a3,
                              uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_unlink(path);
}

static uint64_t handle_mkdir(uint64_t path, uint64_t a2, uint64_t a3,
                             uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_mkdir(path);
}

static uint64_t handle_rmdir(uint64_t path, uint64_t a2, uint64_t a3,
                             uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_rmdir(path);
}

static uint64_t handle_seek(uint64_t fd, uint64_t offset, uint64_t whence,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a4; (void)a5; (void)a6;
    return sys_seek(fd, (int64_t)offset, whence);
}

static uint64_t handle_getpid(uint64_t a1, uint64_t a2, uint64_t a3,
                              uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_getpid();
}

static uint64_t handle_sleep(uint64_t ms, uint64_t a2, uint64_t a3,
                             uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_sleep(ms);
}

static uint64_t handle_yield(uint64_t a1, uint64_t a2, uint64_t a3,
                             uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_yield();
}

static uint64_t handle_gettime(uint64_t a1, uint64_t a2, uint64_t a3,
                               uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_gettime();
}

static uint64_t handle_fork(uint64_t a1, uint64_t a2, uint64_t a3,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_fork();
}

static uint64_t handle_exec(uint64_t path, uint64_t argv, uint64_t envp,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a4; (void)a5; (void)a6;
    return sys_exec(path, argv, envp);
}

static uint64_t handle_kill(uint64_t pid, uint64_t signal, uint64_t a3,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_kill(pid, signal);
}

static uint64_t handle_pipe(uint64_t out, uint64_t a2, uint64_t a3,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_pipe(out);
}

static uint64_t handle_dup2(uint64_t oldfd, uint64_t newfd, uint64_t a3,
                            uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_dup2(oldfd, newfd);
}

static uint64_t handle_tty_fg(uint64_t pid, uint64_t a2, uint64_t a3,
                              uint64_t a4, uint64_t a5, uint64_t a6) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return sys_tty_fg(pid);
}

#define WRAP2(name) static uint64_t handle_##name(uint64_t a, uint64_t b, uint64_t c, \
        uint64_t d, uint64_t e, uint64_t f) { \
    (void)c; (void)d; (void)e; (void)f; return sys_##name(a,b); }
WRAP2(getcwd)
WRAP2(chdir)
WRAP2(stat)
WRAP2(fstat)
WRAP2(rename)
WRAP2(link)
WRAP2(symlink)
WRAP2(munmap)
WRAP2(sigreturn)
WRAP2(getrlimit)
WRAP2(setrlimit)
WRAP2(isatty)
WRAP2(credential)
WRAP2(chmod)
WRAP2(seal_rx)
WRAP2(seal_ro)
WRAP2(sync)
WRAP2(channel)

static uint64_t restrict_process(uint64_t bits, uint64_t b, uint64_t c,
                                 uint64_t d, uint64_t e, uint64_t f) {
    (void)b; (void)c; (void)d; (void)e; (void)f;
    task_t *t = task_get_current();
    if (!t || !t->process || (bits & ~(uint64_t)CF_RESTRICT_ALL)) return sys_fail(CF_EINVAL);
    t->process->restrictions |= bits;
    return t->process->restrictions;
}

static int denied(process_t *p, uint64_t num) {
    unsigned mask = p->restrictions;
    if ((mask & CF_NO_NET) && num == SYS_NET) return 1;
    if ((mask & CF_NO_JIT) && num == SYS_SEAL_RX) return 1;
    return (mask & CF_NO_CHILD) && (num == SYS_FORK || num == SYS_SPAWN || num == SYS_SPAWNV);
}

void syscall_init(void) {
    uint32_t i;
    
    /* Clear syscall table */
    for (i = 0; i < SYSCALL_MAX; i++) {
        syscall_table[i] = NULL;
    }
    
    /* Register built-in syscalls */
    syscall_register(SYS_EXIT, handle_exit);
    syscall_register(SYS_READ, handle_read);
    syscall_register(SYS_WRITE, handle_write);
    syscall_register(SYS_OPEN, handle_open);
    syscall_register(SYS_CLOSE, handle_close);
    syscall_register(SYS_SPAWN, handle_spawn);
    syscall_register(SYS_SPAWNV, handle_spawnv);
    syscall_register(SYS_WAIT, handle_wait);
    syscall_register(SYS_SBRK, handle_sbrk);
    syscall_register(SYS_READDIR, handle_readdir);
    syscall_register(SYS_UNLINK, handle_unlink);
    syscall_register(SYS_MKDIR, handle_mkdir);
    syscall_register(SYS_RMDIR, handle_rmdir);
    syscall_register(SYS_SEEK, handle_seek);
    syscall_register(SYS_GETPID, handle_getpid);
    syscall_register(SYS_FORK, handle_fork);
    syscall_register(SYS_EXEC, handle_exec);
    syscall_register(SYS_SLEEP, handle_sleep);
    syscall_register(SYS_YIELD, handle_yield);
    syscall_register(SYS_GETTIME, handle_gettime);
    syscall_register(SYS_KILL, handle_kill);
    syscall_register(SYS_PIPE, handle_pipe);
    syscall_register(SYS_DUP2, handle_dup2);
    syscall_register(SYS_TTY_FG, handle_tty_fg);
    syscall_register(SYS_DMESG, sys_dmesg);
    syscall_register(SYS_GETCWD, handle_getcwd);
    syscall_register(SYS_CHDIR, handle_chdir);
    syscall_register(SYS_STAT, handle_stat);
    syscall_register(SYS_FSTAT, handle_fstat);
    syscall_register(SYS_STATX, sys_statx);
    syscall_register(SYS_GROUPS, sys_groups);
    syscall_register(SYS_METADATA, sys_metadata);
    syscall_register(SYS_RENAME, handle_rename);
    syscall_register(SYS_LINK, handle_link);
    syscall_register(SYS_SYMLINK, handle_symlink);
    syscall_register(SYS_READLINK, sys_readlink);
    syscall_register(SYS_MMAP, sys_mmap);
    syscall_register(SYS_MUNMAP, handle_munmap);
    syscall_register(SYS_SIGNAL, sys_signal);
    syscall_register(SYS_SIGRETURN, handle_sigreturn);
    syscall_register(SYS_WAITPID, sys_waitpid);
    syscall_register(SYS_POLL, sys_poll);
    syscall_register(SYS_GETRLIMIT, handle_getrlimit);
    syscall_register(SYS_SETRLIMIT, handle_setrlimit);
    syscall_register(SYS_ISATTY, handle_isatty);
    syscall_register(SYS_CREDENTIAL, handle_credential);
    syscall_register(SYS_CHMOD, handle_chmod);
    syscall_register(SYS_TTY_ROW, sys_tty_row);
    syscall_register(SYS_REPLACE, sys_replace);
    syscall_register(SYS_SEAL_RX, handle_seal_rx);
    syscall_register(SYS_SEAL_RO, handle_seal_ro);
    syscall_register(SYS_SYNC, handle_sync);
    syscall_register(SYS_NET, sys_net);
    syscall_register(SYS_THREAD, sys_thread);
    syscall_register(SYS_CHANNEL, handle_channel);
    syscall_register(SYS_RESTRICT, restrict_process);
    
    syscall_initialized = 1;
}

int syscall_is_initialized(void) {
    return syscall_initialized;
}

void syscall_register(uint32_t num, syscall_handler_t handler) {
    if (num >= SYSCALL_MAX) {
        return;
    }
    
    syscall_table[num] = handler;
}

uint64_t sys_fail(uint32_t error) {
    task_t *t = task_get_current();
    if (t) {
        t->last_error = error;
        if (t->process && (error == CF_EACCES || error == CF_EPERM)) ++t->process->denied;
    }
    return UINT64_MAX;
}

uint64_t syscall_dispatch(uint64_t num, uint64_t arg1, uint64_t arg2,
                          uint64_t arg3, uint64_t arg4, uint64_t arg5, uint64_t arg6) {
    if (!syscall_initialized) {
        return (uint64_t)-1;
    }
    
    task_t *t = task_get_current();
    if (num == SYS_ERROR) return t ? t->last_error : 0;
    if (num >= SYSCALL_MAX || !syscall_table[num]) return sys_fail(CF_ENOSYS);
    if (t && t->process && denied(t->process,num)) return sys_fail(CF_EPERM);
    if (t && t->process && t->process->workers && !process_syscall_allowed(t,num) &&
        !(num == SYS_STATX && arg3 == 1) &&
        !(num == SYS_CREDENTIAL && (arg1 == CF_GETUID || arg1 == CF_GETGID ||
                                     arg1 == CF_GETEUID || arg1 == CF_GETEGID)))
        return sys_fail(CF_EBUSY);
    uint32_t previous = t ? t->last_error : 0;
    if (t) t->last_error = 0;
    uint64_t r = syscall_table[num](arg1, arg2, arg3, arg4, arg5, arg6);
    if (num == SYS_SIGRETURN) return r;
    if (t && r != UINT64_MAX) t->last_error = previous;
    else if (t && !t->last_error) t->last_error = CF_EIO;
    return r;
}

/* Built-in system call implementations */

uint64_t sys_exit(uint64_t status) {
    task_t *self = task_get_current();
    if (self) self->exit_status = (uint32_t)status;
    sched_exit_current();
    return status;
}

uint64_t sys_getpid(void) {
    task_t *current = task_get_current();
    
    if (current) {
        return current->process ? current->process->pid : current->tid;
    }
    
    return 0;
}

uint64_t sys_sleep(uint64_t ms) {
    return ms <= UINT32_MAX && sched_sleep_ms((uint32_t)ms) ? 0 : (uint64_t)-1;
}

uint64_t sys_yield(void) {
    sched_yield();
    return 0;
}

/* Milliseconds since timer start (or 0 if the PIT is not running). */
uint64_t sys_gettime(void) {
    uint32_t hz = timer_hz();
    uint64_t ticks = timer_ticks();
    if (!hz) return 0;
    return (ticks / hz) * 1000ULL + ((ticks % hz) * 1000ULL) / hz;
}
