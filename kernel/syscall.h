#ifndef SYSCALL_H
#define SYSCALL_H

#include <stdint.h>
#include "../common/cfos_abi.h"

/* CFOS x86-64 ABI: INT 0x80. RAX = number/result, six arguments in
 * RDI, RSI, RDX, R10, R8, R9. Errors return UINT64_MAX. */
#define SYSCALL_VECTOR CFOS_SYSCALL_VECTOR

/* Maximum number of system calls */
#define SYSCALL_MAX      256
uint64_t sys_sync(uint64_t fd, uint64_t all);

/* System call handler type */
typedef uint64_t (*syscall_handler_t)(uint64_t arg1, uint64_t arg2, uint64_t arg3,
                                       uint64_t arg4, uint64_t arg5, uint64_t arg6);

/* Initialize syscall subsystem */
void syscall_init(void);
uint64_t sys_fail(uint32_t error);
int syscall_is_initialized(void);

/* Register a system call handler */
void syscall_register(uint32_t num, syscall_handler_t handler);

/* System call dispatcher (called from assembly) */
uint64_t syscall_dispatch(uint64_t num, uint64_t arg1, uint64_t arg2,
                          uint64_t arg3, uint64_t arg4, uint64_t arg5, uint64_t arg6);

/* Built-in system call implementations */
uint64_t sys_exit(uint64_t status);
uint64_t sys_read(uint64_t fd, uint64_t buf, uint64_t count);
uint64_t sys_write(uint64_t fd, uint64_t buf, uint64_t count);
uint64_t sys_open(uint64_t path, uint64_t flags);
uint64_t sys_close(uint64_t fd);
uint64_t sys_spawn(uint64_t path);
uint64_t sys_spawnv(uint64_t path, uint64_t argv);
uint64_t sys_wait(uint64_t pid);
uint64_t sys_sbrk(int64_t delta);
uint64_t sys_readdir(uint64_t fd, uint64_t out);
uint64_t sys_unlink(uint64_t path);
uint64_t sys_mkdir(uint64_t path);
uint64_t sys_rmdir(uint64_t path);
uint64_t sys_seek(uint64_t fd, int64_t offset, uint64_t whence);
uint64_t sys_getpid(void);
uint64_t sys_sleep(uint64_t ms);
uint64_t sys_yield(void);
uint64_t sys_gettime(void);
uint64_t sys_fork(void);
uint64_t sys_exec(uint64_t path, uint64_t argv, uint64_t envp);
uint64_t sys_kill(uint64_t pid, uint64_t signal);
uint64_t sys_pipe(uint64_t out);
uint64_t sys_dup2(uint64_t oldfd, uint64_t newfd);
uint64_t sys_tty_fg(uint64_t pid);
uint64_t sys_getcwd(uint64_t, uint64_t);
uint64_t sys_chdir(uint64_t, uint64_t);
uint64_t sys_stat(uint64_t, uint64_t);
uint64_t sys_fstat(uint64_t, uint64_t);
uint64_t sys_statx(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_groups(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_metadata(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_rename(uint64_t, uint64_t);
uint64_t sys_link(uint64_t, uint64_t);
uint64_t sys_symlink(uint64_t, uint64_t);
uint64_t sys_readlink(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_mmap(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_munmap(uint64_t, uint64_t);
uint64_t sys_signal(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_sigreturn(uint64_t, uint64_t);
uint64_t sys_getrlimit(uint64_t, uint64_t);
uint64_t sys_setrlimit(uint64_t, uint64_t);
uint64_t sys_isatty(uint64_t, uint64_t);
uint64_t sys_credential(uint64_t, uint64_t);
uint64_t sys_chmod(uint64_t, uint64_t);
uint64_t sys_seal_rx(uint64_t, uint64_t);
uint64_t sys_tty_row(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_replace(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_waitpid(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_poll(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_dmesg(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

#endif
