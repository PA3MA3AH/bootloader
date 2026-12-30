#include "process.h"
#include "interrupts.h"
#include "vfs.h"
#include "userelf.h"
#include "usercopy.h"
#include "syscall.h"
#include "kheap.h"
#include "pipe.h"
#include "gdt.h"
#include "../common/cfos_abi.h"
#include <stddef.h>

static process_t processes[PROCESS_LIMIT];
static uint32_t foreground_pid;

static process_t *find(uint32_t pid) {
    for (unsigned i = 0; i < PROCESS_LIMIT; ++i)
        if (processes[i].pid == pid) return &processes[i];
    return NULL;
}

/* Prefer an empty slot; if the table is all zombies, reclaim the oldest. */
static process_t *alloc_slot_locked(void) {
    process_t *p = find(0);
    if (p) return p;
    for (unsigned i = 0; i < PROCESS_LIMIT; ++i) {
        if (processes[i].pid && processes[i].exited) {
            processes[i] = (process_t){0};
            return &processes[i];
        }
    }
    return NULL;
}

/* Build [argc][argv...|NULL][envp...|NULL] on the user stack, below strings. */
static int stack_args(address_space_t *space, int argc,
                      const char *const *argv, int envc,
                      const char *const *envp, uint64_t *out_sp) {
    if (!space || argc < 0 || argc > PROCESS_ARG_MAX ||
        envc < 0 || envc > PROCESS_ENV_MAX ||
        (argc && !argv) || (envc && !envp)) return 0;
    uint64_t addrs[PROCESS_ARG_MAX], env_addrs[PROCESS_ENV_MAX];
    uint64_t sp = USER_STACK_TOP;
    uint64_t used = 0;
    for (int i = argc - 1; i >= 0; --i) {
        if (!argv[i]) return 0;
        size_t n = 0;
        while (argv[i][n]) {
            if (++n >= CFOS_PATH_MAX) return 0;
        }
        ++n;
        if (n > PROCESS_ARG_BYTES - used || sp - USER_STACK_LOW < n) return 0;
        used += n;
        sp -= n;
        if (!copy_to_user(space, sp, argv[i], n)) return 0;
        addrs[i] = sp;
    }
    for (int i = envc - 1; i >= 0; --i) {
        if (!envp[i]) return 0;
        size_t n = 0;
        while (envp[i][n]) {
            if (++n >= CFOS_PATH_MAX) return 0;
        }
        ++n;
        if (n > PROCESS_ARG_BYTES - used || sp - USER_STACK_LOW < n) return 0;
        used += n;
        sp -= n;
        if (!copy_to_user(space, sp, envp[i], n)) return 0;
        env_addrs[i] = sp;
    }
    uint64_t frame = ((uint64_t)argc + (uint64_t)envc + 3) * sizeof(uint64_t);
    if (frame > sp - USER_STACK_LOW) return 0;
    sp = (sp - frame) & ~15ULL;
    if (sp < USER_STACK_LOW) return 0;
    uint64_t count = (uint64_t)argc, zero = 0;
    if (!copy_to_user(space, sp, &count, sizeof(count))) return 0;
    for (int i = 0; i < argc; ++i)
        if (!copy_to_user(space, sp + 8 + (uint64_t)i * 8, &addrs[i], 8)) return 0;
    uint64_t argv_end = sp + 8 + (uint64_t)argc * 8;
    if (!copy_to_user(space, argv_end, &zero, 8)) return 0;
    for (int i = 0; i < envc; ++i)
        if (!copy_to_user(space, argv_end + 8 + (uint64_t)i * 8, &env_addrs[i], 8)) return 0;
    if (!copy_to_user(space, argv_end + 8 + (uint64_t)envc * 8, &zero, 8)) return 0;
    *out_sp = sp;
    return 1;
}

static int collect_argv(address_space_t *space, uint64_t argv, const char *fallback,
                        char *pool, size_t pool_size, const char *args[], int *out_argc) {
    if (!argv) {
        size_t n = 0;
        while (fallback[n]) {
            if (n + 1 >= pool_size) return 0;
            pool[n] = fallback[n];
            ++n;
        }
        pool[n] = 0;
        args[0] = pool;
        *out_argc = 1;
        return 1;
    }
    int argc = 0;
    size_t used = 0;
    for (;;) {
        uint64_t ptr;
        if (!copy_from_user(space, &ptr, argv + (uint64_t)argc * 8, 8)) return 0;
        if (!ptr) break;
        if (argc == PROCESS_ARG_MAX) return 0;
        size_t room = pool_size - used;
        if (!room || !copy_user_string(space, pool + used, room, ptr)) return 0;
        size_t n = 0;
        while (pool[used + n]) ++n;
        args[argc++] = pool + used;
        used += n + 1;
    }
    *out_argc = argc;
    return 1;
}

static int collect_env(address_space_t *space, uint64_t envp, char *pool,
                       size_t pool_size, const char *envs[], int *out_envc) {
    *out_envc = 0;
    if (!envp) return 1;
    int envc = 0;
    size_t used = 0;
    for (;;) {
        uint64_t ptr;
        if (!copy_from_user(space, &ptr, envp + (uint64_t)envc * 8, 8)) return 0;
        if (!ptr) break;
        if (envc == PROCESS_ENV_MAX) return 0;
        size_t room = pool_size - used;
        if (!room || !copy_user_string(space, pool + used, room, ptr)) return 0;
        size_t n = 0;
        while (pool[used + n]) ++n;
        envs[envc++] = pool + used;
        used += n + 1;
    }
    *out_envc = envc;
    return 1;
}

static uint32_t process_start_full(const char *name, address_space_t *space,
                                   uint64_t entry, int argc,
                                   const char *const *argv, int envc,
                                   const char *const *envp) {
    uint64_t user_sp;
    if (!stack_args(space, argc, argv, envc, envp, &user_sp)) return 0;
    uint64_t flags = irq_save();
    task_t *parent = task_get_current();
    process_t *p = alloc_slot_locked();
    uint32_t pid = 0;
    if (p && parent && parent != sched_idle_task() && sched_is_initialized() &&
        !irq_in_handler()) {
        task_t *t = task_create_user(name, space, entry);
        if (t) {
            pid = t->tid;
            *p = (process_t){.pid = pid, .parent = parent->tid, .brk = USER_HEAP_BASE};
            p->files[0] = FD_KEYBOARD;
            p->files[1] = p->files[2] = FD_CONSOLE;
            for (unsigned i = 3; i < PROCESS_FDS; ++i) p->files[i] = FD_UNUSED;
            t->process = p;
            t->user_stack = user_sp;
            t->context.rsi = user_sp;
            sched_add_task(t);
        }
    }
    irq_restore(flags);
    return pid;
}

uint32_t process_start_argv(const char *name, address_space_t *space, uint64_t entry,
                            int argc, const char *const *argv) {
    return process_start_full(name, space, entry, argc, argv, 0, NULL);
}

uint32_t process_start(const char *name, address_space_t *space, uint64_t entry) {
    return process_start_argv(name, space, entry, 0, NULL);
}

uint32_t process_spawn_argv(const char *path, const char *const *argv, int argc) {
    uint64_t entry;
    address_space_t *s = elf_load(path, &entry);
    if (!s) return 0;
    uint32_t pid = process_start_argv(path, s, entry, argc, argv);
    if (!pid) space_destroy(s);
    return pid;
}

uint32_t process_spawn(const char *path) {
    const char *args[1] = {path};
    return path ? process_spawn_argv(path, args, 1) : 0;
}

uint32_t process_spawn_init(void) {
    char mount[VFS_PATH_MAX], path[VFS_PATH_MAX];
    for (uint32_t i = 0; vfs_mount_point(i, mount, sizeof(mount)); ++i) {
        size_t a = 0, b = 0;
        while (mount[a]) {
            path[a] = mount[a];
            ++a;
        }
        const char *tail = "/init.elf";
        if (a && path[a - 1] == '/') tail = "init.elf";
        while (tail[b]) {
            if (a + b + 1 >= sizeof(path)) break;
            path[a + b] = tail[b];
            ++b;
        }
        if (a + b + 1 >= sizeof(path)) continue;
        path[a + b] = 0;
        vfs_stat_t st;
        if (!vfs_stat(path, &st) || st.type != VFS_TYPE_FILE) continue;
        uint32_t pid = process_spawn(path);
        if (pid) return pid;
    }
    return 0;
}

uint64_t sys_spawn(uint64_t path) {
    task_t *self = task_get_current();
    char name[VFS_PATH_MAX];
    if (!self || !self->process || !copy_user_string(self->space, name, sizeof(name), path))
        return UINT64_MAX;
    uint32_t pid = process_spawn(name);
    return pid ? pid : UINT64_MAX;
}

uint64_t sys_spawnv(uint64_t path, uint64_t argv) {
    task_t *self = task_get_current();
    char name[VFS_PATH_MAX];
    if (!self || !self->process || !copy_user_string(self->space, name, sizeof(name), path))
        return UINT64_MAX;
    if (!argv) {
        uint32_t child = process_spawn(name);
        return child ? child : UINT64_MAX;
    }
    char *pool = kmalloc(PROCESS_ARG_BYTES);
    if (!pool) return UINT64_MAX;
    const char *args[PROCESS_ARG_MAX];
    int argc = 0;
    uint64_t pid = UINT64_MAX;
    if (collect_argv(self->space, argv, name, pool, PROCESS_ARG_BYTES, args, &argc)) {
        uint32_t child = process_spawn_argv(name, args, argc);
        if (child) pid = child;
    }
    kfree(pool);
    return pid;
}

uint64_t sys_exec(uint64_t path, uint64_t argv, uint64_t envp) {
    task_t *self = task_get_current();
    char name[VFS_PATH_MAX];
    if (!self || !self->process || !self->space || irq_in_handler() ||
        !copy_user_string(self->space, name, sizeof(name), path)) return UINT64_MAX;
    INTERRUPT_FRAME *frame = interrupt_current_frame();
    if (!frame || (frame->cs & 3) != 3) return UINT64_MAX;
    uint64_t entry;
    address_space_t *space = elf_load(name, &entry);
    if (!space) return UINT64_MAX;
    char *pool = kmalloc(PROCESS_ARG_BYTES * 2);
    if (!pool) {
        space_destroy(space);
        return UINT64_MAX;
    }
    char *argv_pool = pool;
    char *env_pool = pool + PROCESS_ARG_BYTES;
    const char *args[PROCESS_ARG_MAX], *envs[PROCESS_ENV_MAX];
    int argc = 0, envc = 0;
    uint64_t user_sp;
    int ok = collect_argv(self->space, argv, name, argv_pool, PROCESS_ARG_BYTES, args, &argc) &&
             collect_env(self->space, envp, env_pool, PROCESS_ARG_BYTES, envs, &envc) &&
             stack_args(space, argc, args, envc, envs, &user_sp);
    kfree(pool);
    if (!ok) {
        space_destroy(space);
        return UINT64_MAX;
    }
    address_space_t *old = self->space;
    uint64_t flags = irq_save();
    uint64_t new_root = space_root(space), old_root = space_root(old);
    if (new_root != old_root)
        __asm__ volatile ("mov %0, %%cr3" :: "r"(new_root) : "memory");
    self->space = space;
    self->context.cr3 = new_root;
    self->entry_point = entry;
    self->user_stack = user_sp;
    self->process->brk = USER_HEAP_BASE;
    self->pending_signal = 0;
    frame->rax = frame->rbx = frame->rcx = frame->rdx = 0;
    frame->rbp = frame->rdi = frame->rsi = 0;
    frame->r8 = frame->r9 = frame->r10 = frame->r11 = 0;
    frame->r12 = frame->r13 = frame->r14 = frame->r15 = 0;
    frame->vector = SYSCALL_VECTOR;
    frame->error_code = 0;
    frame->rip = entry;
    frame->cs = GDT_USER_CS;
    frame->rflags = 0x202;
    frame->rsp = user_sp;
    frame->ss = GDT_USER_DS;
    interrupt_reset_frame_fx(frame);
    irq_restore(flags);
    if (old_root != new_root) space_destroy(old);
    return 0;
}

static int handle_dup(int handle, int *out) {
    if (handle >= 0) {
        int fd = vfs_dup(handle);
        if (fd < 0) return 0;
        *out = fd;
        return 1;
    }
    if (pipe_is_handle(handle)) {
        if (!pipe_dup_handle(handle)) return 0;
        *out = handle;
        return 1;
    }
    if (handle == FD_KEYBOARD || handle == FD_CONSOLE) {
        *out = handle;
        return 1;
    }
    return 0;
}

static int close_handle(int handle) {
    if (handle >= 0) return vfs_close(handle);
    if (pipe_is_handle(handle)) return pipe_close_handle(handle);
    return 1;
}

static int duplicate_files(const process_t *src, int out[PROCESS_FDS]) {
    for (unsigned i = 0; i < PROCESS_FDS; ++i) out[i] = FD_UNUSED;
    for (unsigned i = 0; i < PROCESS_FDS; ++i) {
        int handle = src->files[i];
        if (handle == FD_UNUSED) continue;
        if (!handle_dup(handle, &out[i])) {
            for (unsigned j = 0; j < i; ++j)
                if (out[j] != FD_UNUSED) (void)close_handle(out[j]);
            return 0;
        }
    }
    return 1;
}

static void rollback_files(int files[PROCESS_FDS]) {
    for (unsigned i = 0; i < PROCESS_FDS; ++i) {
        if (files[i] != FD_UNUSED) (void)close_handle(files[i]);
        files[i] = FD_UNUSED;
    }
}

uint64_t sys_fork(void) {
    task_t *self = task_get_current();
    INTERRUPT_FRAME *frame = interrupt_current_frame();
    if (!self || !self->process || !self->space || irq_in_handler() || !frame ||
        (frame->cs & 3) != 3) return UINT64_MAX;
    address_space_t *space = space_clone(self->space);
    if (!space) return UINT64_MAX;
    int files[PROCESS_FDS];
    if (!duplicate_files(self->process, files)) {
        space_destroy(space);
        return UINT64_MAX;
    }
    uint64_t flags = irq_save();
    task_t *t = task_create_fork(self->name, space, frame, interrupt_frame_fx(frame));
    process_t *p = t ? alloc_slot_locked() : NULL;
    if (t && p) {
        uint32_t pid = t->tid;
        *p = (process_t){.pid = pid, .parent = self->tid, .brk = self->process->brk};
        for (unsigned i = 0; i < PROCESS_FDS; ++i) p->files[i] = files[i];
        t->process = p;
        sched_add_task(t);
        irq_restore(flags);
        return pid;
    }
    irq_restore(flags);
    if (t) task_destroy(t);
    else if (space) space_destroy(space);
    rollback_files(files);
    return UINT64_MAX;
}

uint64_t sys_wait(uint64_t pid) {
    uint32_t status;
    if (pid > UINT32_MAX || !process_wait((uint32_t)pid, &status)) return UINT64_MAX;
    return status;
}

uint64_t sys_sbrk(int64_t delta) {
    task_t *t = task_get_current();
    if (!t || !t->process) return UINT64_MAX;
    uint64_t old = t->process->brk;
    if (delta < -(int64_t)(old - USER_HEAP_BASE) || delta > (int64_t)(USER_HEAP_END - old))
        return UINT64_MAX;
    uint64_t target = old + (uint64_t)delta;
    if (!space_resize_heap(t->space, old, target)) return UINT64_MAX;
    t->process->brk = target;
    return old;
}

int process_fd(const process_t *p, uint64_t fd) {
    return p && fd < PROCESS_FDS ? p->files[fd] : FD_UNUSED;
}

int process_open(process_t *p, const char *path, uint32_t flags) {
    if (!p) return -1;
    for (unsigned i = 0; i < PROCESS_FDS; ++i) {
        if (p->files[i] != FD_UNUSED) continue;
        int file = vfs_open(path, flags);
        if (file < 0) return -1;
        p->files[i] = file;
        return (int)i;
    }
    return -1;
}

int process_close(process_t *p, uint64_t fd) {
    int file = process_fd(p, fd);
    if (file == FD_UNUSED) return 0;
    p->files[fd] = FD_UNUSED;
    return close_handle(file);
}

int process_dup2(process_t *p, uint64_t oldfd, uint64_t newfd) {
    if (!p || oldfd >= PROCESS_FDS || newfd >= PROCESS_FDS) return 0;
    int old = p->files[oldfd];
    if (old == FD_UNUSED) return 0;
    if (oldfd == newfd) return 1;
    int copy;
    if (!handle_dup(old, &copy)) return 0;
    if (p->files[newfd] != FD_UNUSED) (void)process_close(p, newfd);
    p->files[newfd] = copy;
    return 1;
}

void process_close_files(process_t *p) {
    if (p) for (unsigned i = 0; i < PROCESS_FDS; ++i) process_close(p, i);
}

uint64_t sys_pipe(uint64_t out) {
    task_t *t = task_get_current();
    if (!t || !t->process || !user_range(t->space, out, 2 * sizeof(int), 1))
        return UINT64_MAX;
    int slots[2] = {-1, -1};
    for (unsigned i = 0, found = 0; i < PROCESS_FDS && found < 2; ++i)
        if (t->process->files[i] == FD_UNUSED) slots[found++] = (int)i;
    if (slots[0] < 0 || slots[1] < 0) return UINT64_MAX;
    int read_handle, write_handle;
    if (!pipe_create_handles(&read_handle, &write_handle)) return UINT64_MAX;
    t->process->files[slots[0]] = read_handle;
    t->process->files[slots[1]] = write_handle;
    int fds[2] = {slots[0], slots[1]};
    if (!copy_to_user(t->space, out, fds, sizeof(fds))) {
        t->process->files[slots[0]] = FD_UNUSED;
        t->process->files[slots[1]] = FD_UNUSED;
        (void)pipe_close_handle(read_handle);
        (void)pipe_close_handle(write_handle);
        return UINT64_MAX;
    }
    return 0;
}

uint64_t sys_dup2(uint64_t oldfd, uint64_t newfd) {
    task_t *t = task_get_current();
    if (!t || !t->process || oldfd > UINT32_MAX || newfd > UINT32_MAX)
        return UINT64_MAX;
    return process_dup2(t->process, oldfd, newfd) ? 0 : UINT64_MAX;
}

/* Signal delivery is fatal by default; signal 0 only checks existence.
 * This path is IRQ-safe (used by the keyboard foreground Ctrl-C handler). */
int process_signal_pid(uint32_t pid, uint32_t signal) {
    if (!pid || signal > 64) return 0;
    uint64_t flags = irq_save();
    task_t *t = task_get_by_tid(pid);
    int ok = t && t->process && !t->is_kernel_task &&
             t->state != TASK_STATE_TERMINATED;
    if (ok && signal) {
        t->pending_signal = signal;
        if (t->state == TASK_STATE_BLOCKED) sched_unblock_task(t);
    }
    irq_restore(flags);
    return ok;
}

uint64_t sys_kill(uint64_t pid, uint64_t signal) {
    task_t *self = task_get_current();
    if (!self || !self->process || pid > UINT32_MAX || signal > 64)
        return UINT64_MAX;
    return process_signal_pid((uint32_t)pid, (uint32_t)signal) ? 0 : UINT64_MAX;
}

void process_set_foreground(uint32_t pid) {
    foreground_pid = pid;
}

int process_signal_foreground(uint32_t signal) {
    uint32_t pid = foreground_pid;
    return pid && process_signal_pid(pid, signal);
}

uint64_t sys_tty_fg(uint64_t pid) {
    task_t *t = task_get_current();
    if (!t || !t->process || pid > UINT32_MAX) return UINT64_MAX;
    process_set_foreground((uint32_t)pid);
    return 0;
}

int process_wait(uint32_t pid, uint32_t *status) {
    uint64_t flags = irq_save();
    task_t *self = task_get_current();
    int ok = 0;
    if (!self || irq_in_handler()) goto done;
    if (pid) {
        process_t *p = find(pid);
        if (p && p->parent == self->tid) {
            while (!p->exited) {
                if (task_signal_pending(self)) goto done;
                if (!sched_wait_locked(&p->waiters)) goto done;
            }
            if (status) *status = p->status;
            *p = (process_t){0};
            ok = 1;
        }
        goto done;
    }
    /* pid == 0: reap any exited child (wait-any). */
    wait_queue_t *queue = &self->child_waiters;
    for (;;) {
        int has_child = 0;
        process_t *ready = NULL;
        for (unsigned i = 0; i < PROCESS_LIMIT; ++i) {
            process_t *p = &processes[i];
            if (!p->pid || p->parent != self->tid) continue;
            has_child = 1;
            if (p->exited) { ready = p; break; }
        }
        if (ready) {
            if (status) *status = ready->status;
            *ready = (process_t){0};
            ok = 1;
            break;
        }
        if (!has_child) break;
        if (task_signal_pending(self)) break;
        if (!sched_wait_locked(queue)) goto done;
    }
done:
    irq_restore(flags);
    return ok;
}

void process_finish(task_t *task) {
    /* A child of a departing parent becomes detached. */
    for (unsigned i = 0; i < PROCESS_LIMIT; ++i) {
        process_t *child = &processes[i];
        if (child->parent != task->tid) continue;
        child->parent = 0;
        if (child->exited) *child = (process_t){0};
    }
    if (foreground_pid == task->tid) foreground_pid = 0;
    process_t *p = task->process;
    if (!p) return;
    task->process = NULL;
    p->exited = 1;
    p->status = task->exit_status;
    if (p->parent) {
        sched_wake_all(&p->waiters);
        task_t *parent = task_get_by_tid(p->parent);
        if (parent) sched_wake_all(&parent->child_waiters);
    } else *p = (process_t){0};
}
