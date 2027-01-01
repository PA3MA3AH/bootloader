#include "syscall.h"
#include "process.h"
#include "usercopy.h"
#include "keyboard.h"
#include "sync.h"
#include "kheap.h"
#include "vfs.h"
#include "pipe.h"
#include "sockets.h"
#include "klog.h"
#include "block.h"
#include "storage.h"

uint64_t sys_sync(uint64_t fd, uint64_t all) {
    task_t *t = task_get_current();
    if (!t || !t->process || all > 1) return sys_fail(CF_EINVAL);
    if (!all) {
        int file = process_fd(t->process, fd);
        if (file < 0) return sys_fail(CF_EBADF);
        return vfs_fsync(file) ? 0 : sys_fail(CF_EIO);
    }
    if (t->process->euid) return sys_fail(CF_EPERM);
    STORAGE_GUARD(sys_fail(CF_EIO));
    int ok = 1;
    for (unsigned i = 0; i < block_get_count(); ++i) {
        BLOCK_DEVICE *dev = block_get_device(i);
        if (dev && dev->present && !(dev->flags & BLOCK_FLAG_READ_ONLY) && !block_flush(dev))
            ok = 0;
    }
    return ok ? 0 : sys_fail(CF_EIO);
}

uint64_t sys_dmesg(uint64_t dest, uint64_t cap, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    (void)a; (void)b; (void)c; (void)d;
    task_t *t = task_get_current();
    if (!cap) return 0;
    if (t && t->process && t->process->euid) return sys_fail(CF_EPERM);
    if (cap > KLOG_CAPACITY) cap = KLOG_CAPACITY;
    if (!t || !user_range(t->space, dest, cap, 1)) return sys_fail(CF_EFAULT);
    char *buf = kmalloc(cap);
    if (!buf) return sys_fail(CF_ENOMEM);
    size_t n = klog_tail(buf, cap);
    int ok = copy_to_user(t->space, dest, buf, n);
    kfree(buf);
    return ok ? n : sys_fail(CF_EFAULT);
}

#define IO_CHUNK (64U * 1024U)
static CONSOLE *console;
static mutex_t output;

static uint32_t current_id(int group) {
    task_t *t = task_get_current();
    return t && t->process ? (group ? t->process->egid : t->process->euid) : 0;
}

static int member(uint32_t gid) {
    task_t *t = task_get_current();
    process_t *p = t ? t->process : NULL;
    if (p) for (unsigned i = 0; i < p->ngroups; ++i) if (p->groups[i] == gid) return 1;
    return 0;
}

void process_set_console(CONSOLE *con) {
    vfs_set_credentials(current_id);
    vfs_set_group_check(member);
    console = con;
}

int process_path(task_t *t, uint64_t path, char *out) {
    char input[CFOS_PATH_MAX];
    if (!t || !t->process || !copy_user_string(t->space, input, sizeof(input), path)
        || !input[0]) return 0;
    size_t n = 0;
    if (input[0] != '/')
        while (t->process->cwd[n]) { out[n] = t->process->cwd[n]; ++n; }
    if (!n) out[n++] = '/';
    const char *p = input;
    while (*p) {
        while (*p == '/') ++p;
        const char *s = p;
        while (*p && *p != '/') ++p;
        size_t len = p - s;
        if (!len || (len == 1 && *s == '.')) continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            while (n > 1 && out[n-1] != '/') --n;
            if (n > 1) --n;
            continue;
        }
        if (len >= CFOS_NAME_MAX || n + (n > 1) + len >= CFOS_PATH_MAX) return 0;
        if (n > 1) out[n++] = '/';
        while (s < p) out[n++] = *s++;
    }
    out[n] = 0;
    return 1;
}

uint64_t sys_getcwd(uint64_t buf, uint64_t cap) {
    task_t *t = task_get_current();
    if (!t || !t->process) return sys_fail(CF_EINVAL);
    size_t n = 1;
    while (t->process->cwd[n-1]) ++n;
    if (cap < n) return sys_fail(CF_ERANGE);
    return copy_to_user(t->space, buf, t->process->cwd, n) ? 0 : sys_fail(CF_EFAULT);
}

uint64_t sys_chdir(uint64_t path, uint64_t unused) {
    (void)unused;
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX];
    vfs_stat_t st;
    if (!process_path(t, path, name)) return sys_fail(CF_EINVAL);
    if (!vfs_stat(name, &st)) return sys_fail(CF_ENOENT);
    if (st.type != VFS_TYPE_DIR) return sys_fail(CF_ENOTDIR);
    if (!vfs_searchable(name)) return sys_fail(CF_EACCES);
    for (size_t i = 0; (t->process->cwd[i] = name[i]); ++i) {}
    return 0;
}

uint64_t sys_isatty(uint64_t fd, uint64_t unused) {
    (void)unused;
    task_t *t = task_get_current();
    int file = t ? process_fd(t->process, fd) : FD_UNUSED;
    if (file == FD_UNUSED) return sys_fail(CF_EBADF);
    return file == FD_KEYBOARD || file == FD_CONSOLE || channel_tty(file) ||
           (file >= 0 && vfs_is_tty(file));
}

uint64_t sys_tty_row(uint64_t op, uint64_t row, uint64_t addr, uint64_t len,
                     uint64_t fg, uint64_t bg) {
    task_t *t = task_get_current();
    if (!console || !t || !t->process || !process_can_read_tty(t->tid) ||
        channel_tty(process_fd(t->process,1)) || sys_isatty(1, 0) != 1) return sys_fail(CF_EACCES);
    if (op == CF_TTY_SIZE) return ((uint64_t)console->rows << 32) | console->cols;
    char cells[512];
    if (op == CF_TTY_DRAW) {
        if (row >= console->rows || len > sizeof(cells) ||
            len + (row + 1 == console->rows) > console->cols) return sys_fail(CF_EINVAL);
        if (!copy_from_user(t->space, cells, addr, len)) return sys_fail(CF_EFAULT);
        for (size_t i = 0; i < len; ++i) if ((unsigned char)cells[i] < 32) cells[i] = ' ';
    } else if (op != CF_TTY_CLEAR && op != CF_TTY_ROTATE) return sys_fail(CF_EINVAL);
    if (!mutex_lock(&output)) return sys_fail(CF_EBUSY);
    if (op == CF_TTY_CLEAR) console_clear(console);
    else if (op == CF_TTY_ROTATE) {
        if (row > UINT32_MAX || !console_rotate(console, row)) {
            mutex_unlock(&output);
            return sys_fail(CF_EINVAL);
        }
    }
    else {
        uint32_t old_fg = console->fg_color, old_bg = console->bg_color;
        console_set_colors(console, fg, bg);
        console->cursor_x = 0;
        console->cursor_y = row;
        for (size_t i = 0; i < len; ++i) console_putchar(console, cells[i]);
        console_set_colors(console, old_fg, old_bg);
    }
    mutex_unlock(&output);
    return 0;
}

uint64_t sys_replace(uint64_t fd, uint64_t addr, uint64_t len,
                     uint64_t d, uint64_t e, uint64_t f) {
    (void)d; (void)e; (void)f;
    task_t *t = task_get_current();
    int file = t ? process_fd(t->process, fd) : FD_UNUSED;
    if (file < 0) return sys_fail(CF_EBADF);
    if (len > (4U << 20)) return sys_fail(CF_EINVAL);
    void *buf = kmalloc(len ? len : 1);
    if (!buf) return sys_fail(CF_ENOMEM);
    int ok = !len || copy_from_user(t->space, buf, addr, len);
    if (ok) ok = vfs_replace(file, buf, len);
    kfree(buf);
    return ok ? 0 : sys_fail(CF_EIO);
}

static int ready_events(task_t *t, int handle) {
    if (socket_handle(handle)) return socket_events(handle);
    if (pipe_is_handle(handle)) return pipe_ready(handle);
    if (handle == FD_CONSOLE) return process_can_write_tty(t->process) ? CF_POLLOUT : CF_POLLERR;
    if (handle == FD_KEYBOARD)
        return process_can_read_tty(t->process->pid) && keyboard_buffer_has_data() ? CF_POLLIN : 0;
    if (handle == FD_UNUSED) return CF_POLLNVAL;
    uint32_t flags = vfs_flags(handle);
    if (vfs_is_tty(handle)) {
        int events = 0;
        if ((flags & (VFS_O_RDONLY | VFS_O_RDWR)) && process_can_read_tty(t->process->pid) &&
            keyboard_buffer_has_data()) events |= CF_POLLIN;
        if ((flags & (VFS_O_WRONLY | VFS_O_RDWR)) && process_can_write_tty(t->process))
            events |= CF_POLLOUT;
        return events;
    }
    return (flags & (VFS_O_RDONLY | VFS_O_RDWR) ? CF_POLLIN : 0) |
           (flags & (VFS_O_WRONLY | VFS_O_RDWR) ? CF_POLLOUT : 0);
}

uint64_t sys_poll(uint64_t addr, uint64_t count, uint64_t timeout,
                  uint64_t d, uint64_t e, uint64_t f) {
    (void)d; (void)e; (void)f;
    task_t *t = task_get_current();
    struct pollfd fds[PROCESS_FDS];
    if (!t || !t->process || count > PROCESS_FDS ||
        (timeout != UINT64_MAX && timeout > INT32_MAX)) return sys_fail(CF_EINVAL);
    size_t bytes = count * sizeof(*fds);
    if (!user_range(t->space, addr, bytes, 1) ||
        !copy_from_user(t->space, fds, addr, bytes)) return sys_fail(CF_EFAULT);
    uint64_t start = sys_gettime();
    for (;;) {
        unsigned ready = 0;
        for (unsigned i = 0; i < count; ++i) {
            int events = fds[i].fd < 0 ? 0 : ready_events(t,process_fd(t->process, fds[i].fd));
            fds[i].revents = events & (fds[i].events | CF_POLLERR | CF_POLLHUP | CF_POLLNVAL);
            if (fds[i].revents) ++ready;
        }
        if (ready || sys_gettime() - start >= timeout)
            return copy_to_user(t->space, addr, fds, bytes) ? ready : sys_fail(CF_EFAULT);
        if (task_signal_pending(t) || !sched_sleep_ms(1)) return sys_fail(CF_EINTR);
    }
}

static uint64_t file_info(uint64_t path, uint64_t dest, int by_fd, size_t size) {
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX];
    vfs_stat_t st = {0};
    if (by_fd) {
        if (!t || !vfs_fstat(process_fd(t->process,path),&st)) return sys_fail(CF_EBADF);
    } else {
        if (!process_path(t,path,name)) return sys_fail(CF_EFAULT);
        if (!vfs_stat(name,&st)) return sys_fail(CF_ENOENT);
    }
    struct stat value = {st.size,st.inode,st.atime,st.mtime,st.ctime,st.mode,st.type,st.uid,st.gid};
    return copy_to_user(t->space,dest,&value,size) ? 0 : sys_fail(CF_EFAULT);
}

/* The old syscalls must not overrun buffers in existing 0.1 binaries. */
uint64_t sys_stat(uint64_t path, uint64_t dest) {
    return file_info(path,dest,0,offsetof(struct stat,st_uid));
}
uint64_t sys_fstat(uint64_t fd, uint64_t dest) {
    return file_info(fd,dest,1,offsetof(struct stat,st_uid));
}
uint64_t sys_statx(uint64_t name, uint64_t dest, uint64_t by_fd,
                   uint64_t d, uint64_t e, uint64_t f) {
    (void)d; (void)e; (void)f;
    return by_fd > 1 ? sys_fail(CF_EINVAL) : file_info(name,dest,by_fd,sizeof(struct stat));
}

uint64_t sys_open(uint64_t path, uint64_t flags) {
    task_t *t = task_get_current();
    char name[VFS_PATH_MAX];
    uint64_t mode = flags & (VFS_O_RDONLY | VFS_O_WRONLY | VFS_O_RDWR);
    if ((mode != VFS_O_RDONLY && mode != VFS_O_WRONLY && mode != VFS_O_RDWR) ||
        (flags & ~(mode | VFS_O_CREAT | VFS_O_APPEND | VFS_O_TRUNC | VFS_O_EXCL)) ||
        ((flags & VFS_O_EXCL) && !(flags & VFS_O_CREAT)) ||
        (mode == VFS_O_RDONLY && (flags & (VFS_O_TRUNC | VFS_O_APPEND))))
        return sys_fail(CF_EINVAL);
    if (!process_path(t, path, name)) return sys_fail(CF_EFAULT);
    int fd = process_open(t->process, name, (uint32_t)flags);
    if (fd >= 0) return fd;
    unsigned i = 0;
    uint64_t limit = t->process->limits[CF_RLIMIT_NOFILE].rlim_cur;
    while (i < limit && process_fd(t->process, i) != FD_UNUSED) ++i;
    if (i == limit) return sys_fail(CF_EMFILE);
    vfs_stat_t st;
    if ((flags & VFS_O_EXCL) && vfs_stat(name, &st)) return sys_fail(CF_EEXIST);
    if (vfs_stat(name, &st)) return sys_fail(st.type == VFS_TYPE_DIR ? CF_EISDIR : CF_EIO);
    return sys_fail(flags & VFS_O_CREAT ? CF_EIO : CF_ENOENT);
}

uint64_t sys_close(uint64_t fd) {
    task_t *t = task_get_current();
    return t && process_close(t->process, fd) ? 0 : sys_fail(CF_EBADF);
}

uint64_t sys_readdir(uint64_t fd, uint64_t out) {
    task_t *t = task_get_current();
    int file = t ? process_fd(t->process, fd) : FD_UNUSED;
    if (file < 0 || !user_range(t->space, out, sizeof(cfos_dirent_t), 1))
        return UINT64_MAX;
    vfs_dirent_t entry = {0};
    int result = vfs_readdir(file, &entry);
    if (result <= 0) return result < 0 ? UINT64_MAX : 0;
    cfos_dirent_t copy = {0};
    for (unsigned i = 0; i < CFOS_NAME_MAX; ++i) {
        copy.name[i] = i < VFS_NAME_MAX ? entry.name[i] : 0;
        if (!copy.name[i]) break;
    }
    copy.name[CFOS_NAME_MAX - 1] = 0;
    copy.size = entry.size;
    copy.type = entry.type;
    copy.mode = entry.mode;
    copy.inode = entry.inode;
    return copy_to_user(t->space, out, &copy, sizeof(copy)) ? 1 : UINT64_MAX;
}

uint64_t sys_metadata(uint64_t op, uint64_t path, uint64_t a, uint64_t b,
                      uint64_t e, uint64_t f) {
    (void)e; (void)f;
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX];
    if (!t || !t->process) return sys_fail(CF_EINVAL);
    if (op == CF_UMASK) {
        uint32_t old = t->process->umask;
        t->process->umask = a & 0777;
        return old;
    }
    if (!process_path(t,path,name)) return sys_fail(CF_EFAULT);
    if (op == CF_MKDIR)
        return vfs_mkdir(name,a & 0777 & ~t->process->umask) ? 0 : sys_fail(CF_EACCES);
    if (op != CF_CHOWN || a >= UINT32_MAX || b >= UINT32_MAX) return sys_fail(CF_EINVAL);
    return vfs_chown(name,a,b) ? 0 : sys_fail(CF_EPERM);
}

uint64_t sys_chmod(uint64_t path, uint64_t mode) {
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX];
    if (mode > 0777 || !process_path(t, path, name)) return sys_fail(CF_EINVAL);
    return vfs_chmod(name, mode) ? 0 : sys_fail(CF_EPERM);
}

static uint64_t two_paths(uint64_t from, uint64_t to, int symbolic,
                          int (*operation)(const char *,const char *)) {
    task_t *t = task_get_current();
    char *names = kmalloc(2 * CFOS_PATH_MAX);
    if (!names) return sys_fail(CF_ENOMEM);
    char *dest = names + CFOS_PATH_MAX;
    int ok = process_path(t,to,dest) &&
             (symbolic ? copy_user_string(t->space,names,CFOS_PATH_MAX,from) :
                         process_path(t,from,names)) && operation(names,dest);
    kfree(names);
    return ok ? 0 : sys_fail(CF_EIO);
}
uint64_t sys_rename(uint64_t from, uint64_t to) { return two_paths(from,to,0,vfs_rename); }
uint64_t sys_link(uint64_t from, uint64_t to) { return two_paths(from,to,0,vfs_link); }
uint64_t sys_symlink(uint64_t from, uint64_t to) { return two_paths(from,to,1,vfs_symlink); }

uint64_t sys_readlink(uint64_t path, uint64_t buf, uint64_t count,
                      uint64_t d, uint64_t e, uint64_t f) {
    (void)d; (void)e; (void)f;
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX], target[CFOS_PATH_MAX];
    if (!count || !process_path(t,path,name) || !vfs_readlink(name,target))
        return sys_fail(CF_EINVAL);
    size_t n = 0;
    while (n < count && target[n]) ++n;
    return copy_to_user(t->space,buf,target,n) ? n : sys_fail(CF_EFAULT);
}

uint64_t sys_unlink(uint64_t path) {
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX];
    if (!process_path(t, path, name))
        return UINT64_MAX;
    return vfs_unlink(name) ? 0 : UINT64_MAX;
}

uint64_t sys_mkdir(uint64_t path) {
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX];
    if (!process_path(t, path, name))
        return UINT64_MAX;
    return vfs_mkdir(name, 0755 & ~t->process->umask) ? 0 : UINT64_MAX;
}

uint64_t sys_rmdir(uint64_t path) {
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX];
    if (!process_path(t, path, name))
        return UINT64_MAX;
    return vfs_rmdir(name) ? 0 : UINT64_MAX;
}

uint64_t sys_seek(uint64_t fd, int64_t offset, uint64_t whence) {
    task_t *t = task_get_current();
    int file = t ? process_fd(t->process, fd) : FD_UNUSED;
    if (file < 0 || whence > UINT32_MAX) return UINT64_MAX;
    int64_t pos = vfs_seek(file, offset, (int)whence);
    return pos < 0 ? UINT64_MAX : (uint64_t)pos;
}

uint64_t sys_read(uint64_t fd, uint64_t buf, uint64_t count) {
    task_t *t = task_get_current();
    int file = t ? process_fd(t->process, fd) : FD_UNUSED;
    if (socket_handle(file)) return sys_net(CF_RECV,fd,buf,count,0,0);
    /* A blocking terminal read must not hold the VFS storage mutex. */
    if (file == FD_KEYBOARD || (file >= 0 && vfs_is_tty(file))) {
        if (file >= 0 && !(vfs_flags(file) & (VFS_O_RDONLY | VFS_O_RDWR)))
            return sys_fail(CF_EBADF);
        if (!process_can_read_tty(t->process->pid)) return sys_fail(CF_EACCES);
        if (!count) return 0;
        /* The keyboard returns at most one byte, so only that byte needs
         * to be writable in the user's space. */
        if (!user_range(t->space, buf, 1, 1)) return UINT64_MAX;
        char ch = keyboard_getchar();
        if (!process_can_read_tty(t->process->pid)) return sys_fail(CF_EACCES);
        if (task_signal_pending(t)) return sys_fail(CF_EINTR);
        return copy_to_user(t->space, buf, &ch, 1) ? 1 : UINT64_MAX;
    }
    if (pipe_is_handle(file)) {
        if (!user_range(t->space, buf, count, 1)) return UINT64_MAX;
        if (!count) return 0;
        uint64_t want = count > PIPE_BUFFER_SIZE ? PIPE_BUFFER_SIZE : count;
        void *tmp = kmalloc(want);
        if (!tmp) return UINT64_MAX;
        int64_t n = pipe_read_handle(file, tmp, want);
        int ok = n >= 0 && copy_to_user(t->space, buf, tmp, (size_t)n);
        kfree(tmp);
        return ok ? (uint64_t)n : UINT64_MAX;
    }
    if (file < 0) return sys_fail(CF_EBADF);
    if (!user_range(t->space, buf, count, 1)) return sys_fail(CF_EFAULT);
    if (!count) return 0;
    void *tmp = kmalloc(IO_CHUNK);
    if (!tmp) return UINT64_MAX;
    uint64_t total = 0;
    while (total < count) {
        uint64_t want = count - total > IO_CHUNK ? IO_CHUNK : count - total;
        int64_t n = vfs_read(file, tmp, want);
        if (n <= 0) {
            if (!total) { kfree(tmp); return n < 0 ? UINT64_MAX : 0; }
            break;
        }
        if ((uint64_t)n > want ||
            !copy_to_user(t->space, buf + total, tmp, (size_t)n)) {
            kfree(tmp);
            return UINT64_MAX;
        }
        total += (uint64_t)n;
        if ((uint64_t)n < want) break;
    }
    kfree(tmp);
    return total;
}

uint64_t sys_write(uint64_t fd, uint64_t buf, uint64_t count) {
    task_t *t = task_get_current();
    int file = t ? process_fd(t->process, fd) : FD_UNUSED;
    if (socket_handle(file)) return sys_net(CF_SEND,fd,buf,count,0,0);
    if (pipe_is_handle(file)) {
        if (!user_range(t->space, buf, count, 0)) return UINT64_MAX;
        if (!count) return 0;
        uint64_t chunk = count > PIPE_BUFFER_SIZE ? PIPE_BUFFER_SIZE : count;
        void *tmp = kmalloc(chunk);
        if (!tmp) return UINT64_MAX;
        uint64_t total = 0;
        int ok = 1;
        while (total < count) {
            uint64_t want = count - total > PIPE_BUFFER_SIZE ? PIPE_BUFFER_SIZE : count - total;
            if (!copy_from_user(t->space, tmp, buf + total, (size_t)want)) {
                ok = 0;
                break;
            }
            int64_t n = pipe_write_handle(file, tmp, want);
            if (n <= 0) {
                if (total) break;
                ok = 0;
                break;
            }
            total += (uint64_t)n;
            if ((uint64_t)n < want) break;
        }
        kfree(tmp);
        if (!ok && !total) return UINT64_MAX;
        return total;
    }
    if (file < 0 && file != FD_CONSOLE) return sys_fail(CF_EBADF);
    if ((file == FD_CONSOLE || vfs_is_tty(file)) && !process_can_write_tty(t->process))
        return sys_fail(CF_EACCES);
    if (!user_range(t->space, buf, count, 0)) return sys_fail(CF_EFAULT);
    if (!count) return 0;
    void *tmp = kmalloc(IO_CHUNK);
    if (!tmp) return UINT64_MAX;
    uint64_t total = 0;
    int ok = 1;
    while (total < count) {
        uint64_t want = count - total > IO_CHUNK ? IO_CHUNK : count - total;
        if (!copy_from_user(t->space, tmp, buf + total, (size_t)want)) {
            ok = 0;
            break;
        }
        int64_t n;
        if (file >= 0) {
            n = vfs_write(file, tmp, want);
        } else if (console && mutex_lock(&output)) {
            console_write_len(console, tmp, (uint32_t)want);
            mutex_unlock(&output);
            n = (int64_t)want;
        } else {
            n = -1;
        }
        if (n <= 0) {
            if (total) break;
            ok = 0;
            break;
        }
        if ((uint64_t)n > want) { ok = 0; break; }
        total += (uint64_t)n;
        if ((uint64_t)n < want) break;
    }
    kfree(tmp);
    if (!ok && !total) return UINT64_MAX;
    return total;
}
