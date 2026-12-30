#include "syscall.h"
#include "process.h"
#include "usercopy.h"
#include "keyboard.h"
#include "sync.h"
#include "kheap.h"
#include "vfs.h"
#include "pipe.h"

#define IO_CHUNK (64U * 1024U)
static CONSOLE *console;
static mutex_t output;

void process_set_console(CONSOLE *con) {
    console = con;
}

uint64_t sys_open(uint64_t path, uint64_t flags) {
    task_t *t = task_get_current();
    char name[VFS_PATH_MAX];
    if (!t || !t->process || flags > UINT32_MAX ||
        !copy_user_string(t->space, name, sizeof(name), path)) return UINT64_MAX;
    return process_open(t->process, name, (uint32_t)flags);
}

uint64_t sys_close(uint64_t fd) {
    task_t *t = task_get_current();
    return t && process_close(t->process, fd) ? 0 : UINT64_MAX;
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

uint64_t sys_unlink(uint64_t path) {
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX];
    if (!t || !t->process || !copy_user_string(t->space, name, sizeof(name), path))
        return UINT64_MAX;
    return vfs_unlink(name) ? 0 : UINT64_MAX;
}

uint64_t sys_mkdir(uint64_t path) {
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX];
    if (!t || !t->process || !copy_user_string(t->space, name, sizeof(name), path))
        return UINT64_MAX;
    return vfs_mkdir(name, 0755) ? 0 : UINT64_MAX;
}

uint64_t sys_rmdir(uint64_t path) {
    task_t *t = task_get_current();
    char name[CFOS_PATH_MAX];
    if (!t || !t->process || !copy_user_string(t->space, name, sizeof(name), path))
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
    if (file == FD_KEYBOARD) {
        if (!count) return 0;
        /* The keyboard returns at most one byte, so only that byte needs
         * to be writable in the user's space. */
        if (!user_range(t->space, buf, 1, 1)) return UINT64_MAX;
        char ch = keyboard_getchar();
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
    if (file < 0 || !user_range(t->space, buf, count, 1)) return UINT64_MAX;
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
    if ((file < 0 && file != FD_CONSOLE) ||
        !user_range(t->space, buf, count, 0)) return UINT64_MAX;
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
