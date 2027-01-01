#include "process.h"
#include "interrupts.h"
#include "vfs.h"
#include "userelf.h"
#include "usercopy.h"
#include "syscall.h"
#include "kheap.h"
#include "pipe.h"
#include "sockets.h"
#include "gdt.h"
#include "storage.h"
#include "../common/cfos_abi.h"
#include <stddef.h>

static process_t processes[PROCESS_LIMIT];
static uint32_t foreground_pid;
static int accounts;
void process_enable_accounts(void) { accounts = 1; }

static process_t *find(uint32_t pid) {
    for (unsigned i = 0; i < PROCESS_LIMIT; ++i)
        if (processes[i].pid == pid) return &processes[i];
    return NULL;
}

/* A zombie belongs to its parent until wait or parent exit. Reusing the
 * slot earlier can also redirect a waking wait(pid) to a different child. */
static process_t *alloc_slot_locked(void) {
    return find(0);
}

int process_info(uint32_t pid, unsigned index, process_info_t *out) {
    uint64_t flags = irq_save();
    int ok = 0;
    for (unsigned i = 0; i < PROCESS_LIMIT; ++i) {
        process_t *p = &processes[i];
        if (!p->pid || (pid && pid != p->pid) || index--) continue;
        task_t *t = p->exited ? NULL : task_get_by_tid(p->pid);
        *out = (process_info_t){.pid=p->pid, .parent=p->parent,
            .threads=t != NULL,
            .restrictions=p->restrictions, .denied=p->denied,
            .uid=p->uid, .gid=p->gid, .euid=p->euid, .egid=p->egid,
            .heap=t ? p->brk - USER_HEAP_BASE : 0,
            .state=!t ? 'Z' : t->state == TASK_STATE_BLOCKED ? 'S' : 'R'};
        if (t) for (unsigned j = 0; j < PROCESS_FDS; ++j)
            if (p->files[j] != FD_UNUSED) ++out->descriptors;
        for (unsigned j = 0; j < PROCESS_WORKERS; ++j)
            if (p->worker[j].tid && !p->worker[j].done) ++out->threads;
        if (t) for (unsigned j = 0; j + 1 < sizeof(out->name) && t->name[j]; ++j)
            out->name[j] = t->name[j];
        ok = 1;
        break;
    }
    irq_restore(flags);
    return ok;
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
    used = 0; /* argv and envp have independent byte budgets */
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

static void inherit_settings(process_t *p, const process_t *parent) {
    p->restrictions = parent ? parent->restrictions : 0;
    p->uid = parent ? parent->uid : 0;
    p->gid = parent ? parent->gid : 0;
    p->euid = parent ? parent->euid : 0;
    p->egid = parent ? parent->egid : 0;
    p->ngroups = parent ? parent->ngroups : 0;
    p->umask = parent ? parent->umask : 0022;
    for (unsigned i = 0; i < p->ngroups; ++i) p->groups[i] = parent->groups[i];
    uint64_t heap = USER_HEAP_END - USER_HEAP_BASE;
    p->limits[0] = parent ? parent->limits[0] : (struct rlimit){PROCESS_FDS, PROCESS_FDS};
    p->limits[1] = parent ? parent->limits[1] : (struct rlimit){heap, heap};
    const char *path = parent ? parent->cwd : "/";
    for (size_t i = 0; (p->cwd[i] = path[i]); ++i) {}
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
            inherit_settings(p, parent->process);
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
    if (!process_path(self, path, name))
        return UINT64_MAX;
    uint32_t pid = process_spawn(name);
    return pid ? pid : UINT64_MAX;
}

uint64_t sys_spawnv(uint64_t path, uint64_t argv) {
    task_t *self = task_get_current();
    char name[VFS_PATH_MAX];
    if (!process_path(self, path, name))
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

static int exact_path(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

uint64_t sys_exec(uint64_t path, uint64_t argv, uint64_t envp) {
    task_t *self = task_get_current();
    char name[VFS_PATH_MAX];
    if (!self || !self->process || !self->space || irq_in_handler() ||
        !process_path(self, path, name)) return UINT64_MAX;
    INTERRUPT_FRAME *frame = interrupt_current_frame();
    if (!frame || (frame->cs & 3) != 3) return UINT64_MAX;
    uint64_t entry;
    /* No general setuid execution: only the two installed helpers in the
     * dedicated account profile, through exec on the foreground console.
     * The loader checks ownership/mode under the same lock as the read. */
    int trusted = 0;
    process_t *p = self->process;
    int helper = accounts && !(p->restrictions & CF_NO_ELEVATE) && p->euid && p->uid == p->euid &&
                 (exact_path(name,"/su.elf") || exact_path(name,"/passwd.elf")) &&
                 p->files[0] == FD_KEYBOARD && p->files[1] == FD_CONSOLE &&
                 p->files[2] == FD_CONSOLE;
    address_space_t *space = elf_load_exec(name,&entry,helper ? &trusted : NULL);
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
             (trusted || collect_env(self->space, envp, env_pool, PROCESS_ARG_BYTES, envs, &envc)) &&
             stack_args(space, argc, args, envc, envs, &user_sp);
    kfree(pool);
    if (!ok) {
        space_destroy(space);
        return UINT64_MAX;
    }
    /* A privileged helper starts with the console only. */
    if (trusted) for (unsigned i = 3; i < PROCESS_FDS; ++i) process_close(p,i);
    address_space_t *old = self->space;
    uint64_t flags = irq_save();
    uint64_t new_root = space_root(space), old_root = space_root(old);
    if (new_root != old_root)
        __asm__ volatile ("mov %0, %%cr3" :: "r"(new_root) : "memory");
    self->space = space;
    self->context.cr3 = new_root;
    self->entry_point = entry;
    for (unsigned i = 0; i < TASK_NAME_MAX; ++i) {
        self->name[i] = i + 1 == TASK_NAME_MAX ? 0 : name[i];
        if (!self->name[i]) break;
    }
    self->user_stack = user_sp;
    self->process->brk = USER_HEAP_BASE;
    for (unsigned i = 1; i <= 64; ++i)
        if (self->process->signals.handlers[i] != 1) self->process->signals.handlers[i] = 0;
    self->process->signals.active = 0;
    if (trusted && foreground_pid == self->tid) p->euid = 0;
    /* A signal queued while loading the ELF must survive exec. */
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
    if (socket_handle(handle)) {
        *out = handle;
        return socket_dup(handle);
    }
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
    if (socket_handle(handle)) return socket_close(handle);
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
        inherit_settings(p, self->process);
        p->signals = self->process->signals;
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
    if (pid > UINT32_MAX || !process_wait((uint32_t)pid, &status)) return sys_fail(CF_ECHILD);
    return status;
}

/* A private file mapping captures a snapshot, preserving the shared FD offset. */
static int map_file(address_space_t *s, int file, uint64_t base, uint64_t len,
                    uint64_t offset) {
    STORAGE_GUARD(0);
    vfs_stat_t st;
    if (!vfs_fstat(file, &st) || st.type != VFS_TYPE_FILE || offset >= st.size) return 0;
    if (len > st.size - offset) len = st.size - offset;
    for (uint64_t i = 0; i < len; i += USER_PAGE) {
        uint64_t n = len-i < USER_PAGE ? len-i : USER_PAGE;
        void *dst = space_alias(s, base+i, NULL);
        if (vfs_pread(file, dst, n, offset+i) != (int64_t)n) return 0;
    }
    return 1;
}

uint64_t sys_mmap(uint64_t addr, uint64_t len, uint64_t prot,
                  uint64_t flags, uint64_t fd, uint64_t offset) {
    task_t *t = task_get_current();
    if (!t || !t->space || addr || !len || len > USER_MAP_END - USER_MAP_BASE ||
        (prot != CF_PROT_READ && prot != (CF_PROT_READ | CF_PROT_WRITE)) ||
        offset % USER_PAGE || offset > INT64_MAX - len)
        return sys_fail(CF_EINVAL);
    int file = -1;
    if (flags == CF_MAP_PRIVATE) {
        file = process_fd(t->process, fd);
        if (file < 0) return sys_fail(CF_EBADF);
        if (!(vfs_flags(file) & (VFS_O_RDONLY | VFS_O_RDWR))) return sys_fail(CF_EACCES);
    } else if ((flags != (CF_MAP_PRIVATE | CF_MAP_ANONYMOUS) &&
                flags != (CF_MAP_SHARED | CF_MAP_ANONYMOUS)) || fd != UINT64_MAX || offset)
        return sys_fail(CF_EINVAL);
    uint64_t requested = len;
    len = (len + USER_PAGE - 1) & ~(USER_PAGE - 1);
    uint64_t first = USER_MAP_BASE;
    for (uint64_t va = first; va < USER_MAP_END; va += USER_PAGE) {
        if (space_alias(t->space, va, NULL)) { first = va + USER_PAGE; continue; }
        if (va + USER_PAGE - first < len) continue;
        uint64_t perm = prot & CF_PROT_WRITE ? USER_RW : USER_RO;
        if ((flags & CF_MAP_SHARED) && perm == USER_RW) perm |= USER_SHARED;
        for (uint64_t p = first; p <= va; p += USER_PAGE) {
            if (space_map(t->space, p, perm)) continue;
            while (p > first) space_unmap(t->space, p -= USER_PAGE);
            return sys_fail(CF_ENOMEM);
        }
        if (file >= 0 && !map_file(t->space, file, first, requested, offset)) {
            for (uint64_t p = first; p <= va; p += USER_PAGE) space_unmap(t->space, p);
            return sys_fail(CF_EIO);
        }
        return first;
    }
    return sys_fail(CF_ENOMEM);
}

uint64_t sys_seal_rx(uint64_t addr, uint64_t len) {
    task_t *t = task_get_current();
    return t && t->process && space_seal_rx(t->space, addr, len) ? 0 : sys_fail(CF_EINVAL);
}
uint64_t sys_seal_ro(uint64_t addr, uint64_t len) {
    task_t *t = task_get_current();
    return t && t->process && space_seal_ro(t->space, addr, len) ? 0 : sys_fail(CF_EINVAL);
}

uint64_t sys_munmap(uint64_t addr, uint64_t len) {
    task_t *t = task_get_current();
    if (!t || !t->space || !len || addr < USER_MAP_BASE || addr >= USER_MAP_END ||
        addr % USER_PAGE || len > USER_MAP_END - addr) return sys_fail(CF_EINVAL);
    for (uint64_t p = addr; p < addr + len; p += USER_PAGE)
        if (!space_alias(t->space, p, NULL)) return sys_fail(CF_EINVAL);
    for (uint64_t p = addr; p < addr + len; p += USER_PAGE) space_unmap(t->space, p);
    return 0;
}

uint64_t sys_getrlimit(uint64_t kind, uint64_t out) {
    task_t *t = task_get_current();
    if (!t || !t->process || kind > 1) return sys_fail(CF_EINVAL);
    return copy_to_user(t->space, out, &t->process->limits[kind], sizeof(struct rlimit))
           ? 0 : sys_fail(CF_EFAULT);
}

uint64_t sys_setrlimit(uint64_t kind, uint64_t in) {
    task_t *t = task_get_current();
    struct rlimit value;
    if (!t || !t->process || kind > 1) return sys_fail(CF_EINVAL);
    if (!copy_from_user(t->space, &value, in, sizeof(value))) return sys_fail(CF_EFAULT);
    if (value.rlim_cur > value.rlim_max || (kind == CF_RLIMIT_NOFILE && value.rlim_cur < 3))
        return sys_fail(CF_EINVAL);
    if (value.rlim_max > t->process->limits[kind].rlim_max) return sys_fail(CF_EPERM);
    t->process->limits[kind] = value;
    return 0;
}

uint64_t sys_sbrk(int64_t delta) {
    task_t *t = task_get_current();
    if (!t || !t->process) return UINT64_MAX;
    uint64_t old = t->process->brk;
    if (delta < -(int64_t)(old - USER_HEAP_BASE) || delta > (int64_t)(USER_HEAP_END - old))
        return sys_fail(CF_ENOMEM);
    uint64_t target = old + (uint64_t)delta;
    if (delta > 0 && target - USER_HEAP_BASE > t->process->limits[CF_RLIMIT_DATA].rlim_cur)
        return sys_fail(CF_ENOMEM);
    if (!space_resize_heap(t->space, old, target)) return sys_fail(CF_ENOMEM);
    t->process->brk = target;
    return old;
}

int process_fd(const process_t *p, uint64_t fd) {
    return p && fd < PROCESS_FDS ? p->files[fd] : FD_UNUSED;
}

int process_open(process_t *p, const char *path, uint32_t flags) {
    if (!p) return -1;
    for (unsigned i = 0; i < p->limits[CF_RLIMIT_NOFILE].rlim_cur; ++i) {
        if (p->files[i] != FD_UNUSED) continue;
        int file = vfs_open_mode(path,flags,0666 & ~p->umask);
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
    if (!p || oldfd >= PROCESS_FDS || newfd >= p->limits[CF_RLIMIT_NOFILE].rlim_cur) return 0;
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

static uint64_t pair(uint64_t out, int kind) {
    task_t *t = task_get_current();
    if (!t || !t->process || !user_range(t->space, out, 2 * sizeof(int), 1))
        return UINT64_MAX;
    int slots[2] = {-1, -1};
    for (unsigned i = 0, found = 0; i < t->process->limits[CF_RLIMIT_NOFILE].rlim_cur && found < 2; ++i)
        if (t->process->files[i] == FD_UNUSED) slots[found++] = (int)i;
    if (slots[0] < 0 || slots[1] < 0) return sys_fail(CF_EMFILE);
    int read_handle, write_handle;
    if (!(kind ? channel_create(&read_handle,&write_handle,kind==2) :
                 pipe_create_handles(&read_handle,&write_handle))) return sys_fail(CF_EMFILE);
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

uint64_t sys_pipe(uint64_t out) { return pair(out,0); }
uint64_t sys_channel(uint64_t out,uint64_t tty) {
    return tty > 1 ? sys_fail(CF_EINVAL) : pair(out,1+tty);
}
uint64_t sys_dup2(uint64_t oldfd, uint64_t newfd) {
    task_t *t = task_get_current();
    if (!t || !t->process || oldfd > UINT32_MAX || newfd > UINT32_MAX)
        return UINT64_MAX;
    return process_dup2(t->process, oldfd, newfd) ? 0 : UINT64_MAX;
}

static int executable(task_t *t, uint64_t addr) {
    uint64_t flags;
    return space_alias(t->space, addr, &flags) && !(flags & VMM_NO_EXEC);
}

uint64_t sys_signal(uint64_t sig, uint64_t handler, uint64_t restorer,
                    uint64_t d, uint64_t e, uint64_t f) {
    (void)d; (void)e; (void)f;
    task_t *t = task_get_current();
    if (!t || !t->process || !sig || sig > 64 || sig == CFOS_SIGKILL ||
        (handler > 1 && (!executable(t, handler) || !executable(t, restorer))))
        return sys_fail(CF_EINVAL);
    uint64_t old = t->process->signals.handlers[sig];
    t->process->signals.handlers[sig] = handler;
    if (handler > 1) t->process->signals.restorer = restorer;
    return old;
}

/* The saved user frame, including privileged flags, stays in kernel memory.
 * The only object installed on the user stack is a return address. */
void process_deliver_signal(task_t *t, INTERRUPT_FRAME *frame) {
    uint32_t sig = t->pending_signal;
    process_t *p = t->process;
    uint64_t handler = p ? p->signals.handlers[sig] : 0;
    if (handler > 1 && p->signals.active) return;
    t->pending_signal = 0;
    if (handler == 1) return;
    uint64_t sp = ((frame->rsp - 128) & ~15ULL) - 8;
    if (!handler || !copy_to_user(t->space, sp, &p->signals.restorer, 8)) {
        interrupts_enable();
        sys_exit(128 + sig);
        return;
    }
    p->signals.saved = *frame;
    const uint8_t *fx = interrupt_frame_fx(frame);
    for (unsigned i = 0; i < 512; ++i) p->signals.fx[i] = fx[i];
    p->signals.error = t->last_error;
    p->signals.active = 1;
    frame->rsp = sp;
    frame->rip = handler;
    frame->rdi = sig;
    frame->rflags = 0x202;
}

uint64_t sys_sigreturn(uint64_t a, uint64_t b) {
    (void)a; (void)b;
    task_t *t = task_get_current();
    INTERRUPT_FRAME *frame = interrupt_current_frame();
    if (!t || !t->process || !frame || !t->process->signals.active)
        return sys_fail(CF_EINVAL);
    process_t *p = t->process;
    *frame = p->signals.saved;
    uint8_t *fx = (uint8_t *)interrupt_frame_fx(frame);
    for (unsigned i = 0; i < 512; ++i) fx[i] = p->signals.fx[i];
    t->last_error = p->signals.error;
    p->signals.active = 0;
    return frame->rax;
}

/* Signal delivery is fatal by default; signal 0 only checks existence.
 * This path is IRQ-safe (used by the keyboard foreground Ctrl-C handler). */
int process_signal_pid(uint32_t pid, uint32_t signal) {
    if (!pid || signal > 64) return 0;
    uint64_t flags = irq_save();
    task_t *t = task_get_by_tid(pid);
    int ok = t && t->process && t->process->pid == pid && !t->is_kernel_task &&
             t->state != TASK_STATE_TERMINATED;
    if (ok && signal && t->process->signals.handlers[signal] != 1 &&
        t->pending_signal != CFOS_SIGKILL) {
        t->pending_signal = signal;
        if (t->state == TASK_STATE_BLOCKED) sched_unblock_task(t);
    }
    irq_restore(flags);
    return ok;
}

uint64_t sys_credential(uint64_t op, uint64_t id) {
    task_t *t = task_get_current();
    process_t *p = t ? t->process : NULL;
    if (!p || op > CF_SETEGID || id >= UINT32_MAX) return sys_fail(CF_EINVAL);
    if (op == CF_GETUID) return p->uid;
    if (op == CF_GETGID) return p->gid;
    if (op == CF_GETEUID) return p->euid;
    if (op == CF_GETEGID) return p->egid;
    int user = op == CF_SETUID || op == CF_SETEUID;
    uint32_t *real = user ? &p->uid : &p->gid;
    uint32_t *effective = user ? &p->euid : &p->egid;
    if (p->euid && id != *real && id != *effective) return sys_fail(CF_EPERM);
    if (op == CF_SETUID || op == CF_SETGID) *real = id;
    *effective = id;
    return 0;
}

uint64_t sys_groups(uint64_t set, uint64_t count, uint64_t addr,
                    uint64_t d, uint64_t e, uint64_t f) {
    (void)d; (void)e; (void)f;
    task_t *t = task_get_current();
    process_t *p = t ? t->process : NULL;
    if (!p || set > 1 || count > CF_GROUP_MAX) return sys_fail(CF_EINVAL);
    if (!set) {
        if (!count) return p->ngroups;
        if (count < p->ngroups) return sys_fail(CF_EINVAL);
        if (p->ngroups && !copy_to_user(t->space,addr,p->groups,p->ngroups*sizeof(uint32_t)))
            return sys_fail(CF_EFAULT);
        return p->ngroups;
    }
    if (p->euid) return sys_fail(CF_EPERM);
    uint32_t groups[CF_GROUP_MAX];
    if (count && !copy_from_user(t->space,groups,addr,count*sizeof(uint32_t)))
        return sys_fail(CF_EFAULT);
    for (unsigned i = 0; i < count; ++i) if (groups[i] == UINT32_MAX) return sys_fail(CF_EINVAL);
    for (unsigned i = 0; i < count; ++i) p->groups[i] = groups[i];
    p->ngroups = count;
    return 0;
}

uint64_t sys_kill(uint64_t pid, uint64_t signal) {
    task_t *self = task_get_current();
    if (!self || !self->process || pid > UINT32_MAX || signal > 64)
        return UINT64_MAX;
    uint64_t flags = irq_save();
    process_t *target = pid ? find(pid) : NULL;
    uint32_t uid = self->process->euid;
    int deny = target && uid && (uid != target->uid || uid != target->euid);
    int ok = !deny && process_signal_pid(pid, signal);
    irq_restore(flags);
    return ok ? 0 : sys_fail(deny ? CF_EPERM : CF_ESRCH);
}

void process_set_foreground(uint32_t pid) {
    foreground_pid = pid;
}

int process_can_read_tty(uint32_t pid) {
    return (!accounts && !foreground_pid) || foreground_pid == pid;
}

int process_can_write_tty(const process_t *p) {
    if (!accounts) return 1;
    process_t *fg = find(foreground_pid);
    return p && (p == fg || !p->euid || (fg && fg->euid == p->euid));
}

int process_signal_foreground(uint32_t signal) {
    uint32_t pid = foreground_pid;
    return pid && process_signal_pid(pid, signal);
}

uint64_t sys_tty_fg(uint64_t pid) {
    task_t *t = task_get_current();
    if (pid == UINT64_MAX && t) return process_can_read_tty(t->tid);
    if (!t || !t->process || pid > UINT32_MAX) return UINT64_MAX;
    if (accounts) {
        uint64_t flags = irq_save();
        process_t *p = t->process, *target = pid ? find(pid) : p;
        int ok = target && !target->exited &&
                 (foreground_pid == p->pid || (!p->euid && !foreground_pid && target == p)) &&
                 (target == p || (target->parent == p->pid && target->uid == p->uid));
        if (ok) {
            if (target != p) target->tty_parent = p->pid;
            foreground_pid = target->pid;
        }
        irq_restore(flags);
        return ok ? 0 : sys_fail(CF_EPERM);
    }
    if (t->process->euid) {
        process_t *target = pid ? find(pid) : NULL;
        process_t *fg = foreground_pid ? find(foreground_pid) : NULL;
        if ((pid && (!target || target->uid != t->process->euid ||
                     target->euid != t->process->euid)) ||
            (fg && fg != t->process && fg->parent != t->tid)) return sys_fail(CF_EPERM);
    }
    process_set_foreground((uint32_t)pid);
    return 0;
}

static int64_t wait_child(uint32_t pid, uint32_t *status, int nohang) {
    uint64_t flags = irq_save();
    task_t *self = task_get_current();
    int64_t result = -1;
    if (!self || irq_in_handler()) goto done;
    if (pid) {
        process_t *p = find(pid);
        if (p && p->parent == self->tid) {
            while (!p->exited) {
                if (nohang) { result = 0; goto done; }
                if (task_signal_pending(self)) goto done;
                if (!sched_wait_locked(&p->waiters)) goto done;
            }
            if (status) *status = p->status;
            *p = (process_t){0};
            result = pid;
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
            result = ready->pid;
            *ready = (process_t){0};
            break;
        }
        if (!has_child) break;
        if (nohang) { result = 0; break; }
        if (task_signal_pending(self)) break;
        if (!sched_wait_locked(queue)) goto done;
    }
done:
    irq_restore(flags);
    return result;
}

int process_wait(uint32_t pid, uint32_t *status) {
    return wait_child(pid, status, 0) > 0;
}

uint64_t sys_waitpid(uint64_t pid, uint64_t out, uint64_t options,
                     uint64_t d, uint64_t e, uint64_t f) {
    (void)d; (void)e; (void)f;
    task_t *t = task_get_current();
    if (pid == UINT64_MAX) pid = 0;
    if (!t || !t->process || pid > UINT32_MAX || options > CF_WNOHANG)
        return sys_fail(CF_EINVAL);
    uint32_t status;
    if (out && !user_range(t->space, out, sizeof(status), 1)) return sys_fail(CF_EFAULT);
    int64_t child = wait_child(pid, &status, options);
    if (child < 0) return sys_fail(task_signal_pending(t) ? CF_EINTR : CF_ECHILD);
    if (child && out && !copy_to_user(t->space, out, &status, sizeof(status)))
        return sys_fail(CF_EFAULT);
    return child;
}

/* Worker stacks are outside mmap and have a permanently absent lower page. */
#define WORK_PAGES 16
static uint64_t work_top(unsigned index) {
    return USER_MAP_END + (index+1)*(WORK_PAGES+1)*USER_PAGE;
}

int process_syscall_allowed(task_t *t, uint64_t num) {
    /* A blocked syscall may retain a descriptor or a validated buffer.
     * Keep those stable for the whole worker lifetime. */
    switch (num) {
    case SYS_EXIT: case SYS_GETPID: case SYS_GETTIME: case SYS_SLEEP:
    case SYS_YIELD: case SYS_THREAD: case SYS_READ: case SYS_WRITE:
    case SYS_ISATTY: case SYS_POLL: case SYS_GETCWD: case SYS_FSTAT:
        return 1;
    case SYS_SIGRETURN: case SYS_KILL: case SYS_WAIT: case SYS_WAITPID:
        return t->tid == t->process->pid;
    default: return 0;
    }
}

static void cancel_worker(worker_t *w) {
    if (!w->tid || w->done) return;
    task_t *worker = task_get_by_tid(w->tid);
    if (!worker) return;
    worker->pending_signal = CFOS_SIGKILL;
    if (worker->state == TASK_STATE_BLOCKED) sched_unblock_task(worker);
}

static void reclaim_worker(process_t *p, unsigned i) {
    for (unsigned j = 1; j <= WORK_PAGES; ++j)
        space_unmap(task_get_current()->space,work_top(i)-j*USER_PAGE);
    p->worker[i] = (worker_t){0};
    --p->workers;
}

void process_stop_workers(process_t *p) {
    if (!p->workers) return;
    uint64_t flags = irq_save();
    for (unsigned i = 0; i < PROCESS_WORKERS; ++i) cancel_worker(&p->worker[i]);
    for (unsigned i = 0; i < PROCESS_WORKERS; ++i) if (p->worker[i].tid) {
        while (!p->worker[i].done) sched_wait_locked(&p->joins);
        reclaim_worker(p,i);
    }
    irq_restore(flags);
}

static uint64_t worker_call(task_t *t,uint64_t op,uint64_t id,uint64_t fn,uint64_t arg) {
    process_t *p = t->process;
    if (op == CF_THREAD_ID) return t->tid;
    if (t->tid != p->pid) return sys_fail(CF_EPERM);
    if (op == CF_THREAD_CREATE) {
        if (!executable(t,id) || !executable(t,fn) || !t->syscall_frame)
            return sys_fail(CF_EINVAL);
        unsigned i = 0;
        while (i < PROCESS_WORKERS && p->worker[i].tid) ++i;
        if (i == PROCESS_WORKERS) return sys_fail(CF_EAGAIN);
        uint64_t top = work_top(i);
        unsigned mapped = 0;
        while (mapped < WORK_PAGES &&
               space_map(t->space,top-(mapped+1)*USER_PAGE,USER_RW)) ++mapped;
        if (mapped == WORK_PAGES) {
            INTERRUPT_FRAME frame = {.rip=id,.rsp=top-8,.rdi=fn,.rsi=arg,.rflags=0x202,
                                     .cs=GDT_USER_CS,.ss=GDT_USER_DS};
            task_t *child = task_create_fork(t->name,t->space,&frame,interrupt_frame_fx(t->syscall_frame));
            if (child) {
                child->process = p;
                p->worker[i].tid = child->tid;
                ++p->workers;
                sched_add_task(child);
                return child->tid;
            }
        }
        while (mapped) space_unmap(t->space,top-mapped--*USER_PAGE);
        return sys_fail(CF_ENOMEM);
    }
    if (!id || (op != CF_THREAD_JOIN && op != CF_THREAD_CANCEL)) return sys_fail(CF_EINVAL);
    for (unsigned i = 0; i < PROCESS_WORKERS; ++i) {
        worker_t *w = &p->worker[i];
        if (w->tid != id) continue;
        if (op == CF_THREAD_CANCEL) { cancel_worker(w); return 0; }
        while (!w->done)
            if (task_signal_pending(t) || !sched_wait_locked(&p->joins)) return sys_fail(CF_EINTR);
        uint32_t code = w->code;
        reclaim_worker(p,i);
        return code;
    }
    return sys_fail(CF_ESRCH);
}

uint64_t sys_thread(uint64_t op,uint64_t id,uint64_t fn,uint64_t arg,uint64_t e,uint64_t f) {
    (void)e; (void)f;
    task_t *t = task_get_current();
    if (!t || !t->process) return sys_fail(CF_EINVAL);
    uint64_t flags = irq_save();
    uint64_t result = worker_call(t,op,id,fn,arg);
    irq_restore(flags);
    return result;
}

void process_finish(task_t *task) {
    if (task->process && task->tid != task->process->pid) {
        process_t *owner = task->process;
        for (unsigned i = 0; i < PROCESS_WORKERS; ++i)
            if (owner->worker[i].tid == task->tid) {
                owner->worker[i].code = task->exit_status;
                owner->worker[i].done = 1;
                sched_wake_all(&owner->joins);
                break;
            }
        task->process = NULL;
        task->space = NULL;
        return;
    }
    /* A child of a departing parent becomes detached. */
    for (unsigned i = 0; i < PROCESS_LIMIT; ++i) {
        process_t *child = &processes[i];
        if (child->parent != task->tid) continue;
        child->parent = 0;
        if (child->exited) *child = (process_t){0};
    }
    process_t *p = task->process;
    if (foreground_pid == task->tid)
        foreground_pid = accounts && p && p->parent == p->tty_parent ? p->parent : 0;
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
