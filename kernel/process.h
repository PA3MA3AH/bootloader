#ifndef CFOS_PROCESS_H
#define CFOS_PROCESS_H

#include "space.h"
#include "sched.h"
#include "console.h"
#include "../common/cfos_abi.h"

#define PROCESS_LIMIT 64
#define PROCESS_FDS 32
#define FD_UNUSED (-1)
#define FD_KEYBOARD (-2)
#define FD_CONSOLE (-3)
#define PROCESS_ARG_MAX 16
#define PROCESS_ENV_MAX 16
#define PROCESS_ARG_BYTES 4096

#define PROCESS_WORKERS 8
typedef struct {
    uint32_t tid, code;
    int done;
} worker_t;
/* The process leader owns the address space and descriptor table.
 * A zombie retains only bookkeeping. PID is the leader TID. */
typedef struct process {
    uint32_t pid, parent, status;
    uint32_t uid, gid, euid, egid;
    uint32_t ngroups, groups[CF_GROUP_MAX];
    uint32_t umask;
    uint32_t tty_parent;
    uint64_t brk;
    int exited;
    wait_queue_t waiters;
    int files[PROCESS_FDS];
    char cwd[CFOS_PATH_MAX];
    struct rlimit limits[2];
    struct {
        uint64_t handlers[65], restorer;
        INTERRUPT_FRAME saved;
        uint8_t fx[512];
        uint32_t error;
        int active;
    } signals;
    unsigned workers;
    worker_t worker[PROCESS_WORKERS];
    wait_queue_t joins;
    unsigned restrictions;
    uint64_t denied;
} process_t;
void process_stop_workers(process_t *);
int process_syscall_allowed(task_t *, uint64_t);
uint64_t sys_thread(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
uint64_t sys_channel(uint64_t,uint64_t);
uint64_t sys_seal_ro(uint64_t,uint64_t);

typedef struct {
    uint32_t pid, parent;
    unsigned threads;
    unsigned restrictions, descriptors;
    uint64_t denied;
    uint32_t uid, gid, euid, egid;
    uint64_t heap;
    char name[TASK_NAME_MAX];
    char state;
} process_info_t;
int process_info(uint32_t pid, unsigned index, process_info_t *out);

/* On success the task owns the supplied address space. Zero means failure. */
uint32_t process_start(const char *name, address_space_t *space, uint64_t entry);
uint32_t process_start_argv(const char *name, address_space_t *space, uint64_t entry,
                            int argc, const char *const *argv);
uint32_t process_spawn(const char *path);
uint32_t process_spawn_argv(const char *path, const char *const *argv, int argc);
/* Find /<mount>/init.elf on a mounted volume and launch it. Zero if absent. */
uint32_t process_spawn_init(void);
int process_wait(uint32_t pid, uint32_t *status);
/* Scheduler hook, called with IF clear before leaving the exiting stack. */
void process_finish(task_t *task);
int process_open(process_t *p, const char *path, uint32_t flags);
int process_path(task_t *t, uint64_t path, char *out);
int process_fd(const process_t *p, uint64_t fd);
int process_close(process_t *p, uint64_t fd);
int process_dup2(process_t *p, uint64_t oldfd, uint64_t newfd);
void process_close_files(process_t *p);
void process_set_console(CONSOLE *con);
void process_enable_accounts(void);
int process_signal_pid(uint32_t pid, uint32_t signal);
void process_set_foreground(uint32_t pid);
int process_signal_foreground(uint32_t signal);
int process_can_read_tty(uint32_t pid);
int process_can_write_tty(const process_t *p);
void process_deliver_signal(task_t *t, INTERRUPT_FRAME *frame);

#endif
