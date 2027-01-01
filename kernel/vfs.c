#include "vfs.h"
#include "kheap.h"
#include "storage.h"

static int initialized;
static struct {
    char name[VFS_NAME_MAX];
    vfs_fs_ops_t *ops;
} drivers[VFS_MAX_FILESYSTEMS];
static vfs_filesystem_t *mounts[VFS_MAX_MOUNTS];
static uint32_t driver_count, mount_count;
static vfs_file_t files[VFS_MAX_OPEN_FILES];
static uint32_t (*credentials)(int);
static int (*in_group)(uint32_t);
void vfs_set_group_check(int (*member)(uint32_t)) { in_group = member; }
void vfs_set_credentials(uint32_t (*get_id)(int)) { credentials = get_id; }
uint32_t vfs_id(int group) { return credentials ? credentials(group) : 0; }

static int equal(const char *a, const char *b);
static int permitted(vfs_node_t *node, unsigned want) {
    uint32_t uid = vfs_id(0);
    if (!node->fs->ops->permissions) {
        if (want & 2) return !uid || equal(node->fs->name,"devfs");
        return 1;
    }
    if (!uid && (want != 1 || node->type != VFS_TYPE_FILE)) return 1;
    vfs_stat_t st;
    if (!node->ops || !node->ops->stat || !node->ops->stat(node,&st)) return 0;
    if (!uid) return (st.mode & 0111) != 0;
    int group = st.gid == vfs_id(1) || (in_group && in_group(st.gid));
    unsigned shift = uid == st.uid ? 6 : group ? 3 : 0;
    return ((st.mode >> shift) & want) == want;
}

static size_t length(const char *s) {
    size_t i = 0;
    while (s[i]) ++i;
    return i;
}

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static void copy(char *dst, const char *src) {
    while ((*dst++ = *src++)) {}
}

/* Use the same path spelling for mount selection and component traversal.
 * Reject dot components rather than walking outside a mounted tree. */
static int valid_path(const char *path) {
    if (!path || *path != '/' || length(path) >= VFS_PATH_MAX) return 0;
    const char *p = path + 1;
    while (*p) {
        const char *start = p;
        while (*p && *p != '/') ++p;
        size_t n = (size_t)(p - start);
        if (!n || n >= VFS_NAME_MAX || (n == 1 && start[0] == '.') ||
            (n == 2 && start[0] == '.' && start[1] == '.')) return 0;
        if (*p) ++p;
    }
    return 1;
}

void vfs_init(void) {
    /* Tables start in BSS. Repeated init must not discard live mounts. */
    initialized = 1;
}

int vfs_is_initialized(void) {
    return initialized;
}

static vfs_fs_ops_t *driver(const char *name) {
    for (uint32_t i = 0; i < driver_count; ++i)
        if (equal(name, drivers[i].name)) return drivers[i].ops;
    return NULL;
}

int vfs_register_filesystem(const char *name, vfs_fs_ops_t *ops) {
    STORAGE_GUARD(0);
    if (!initialized || !name || !*name || length(name) >= VFS_NAME_MAX ||
        !ops || !ops->mount || driver(name) || driver_count == VFS_MAX_FILESYSTEMS) return 0;
    copy(drivers[driver_count].name, name);
    drivers[driver_count++].ops = ops;
    return 1;
}

int vfs_mount(const char *name, const char *path, void *device) {
    STORAGE_GUARD(0);
    if (!initialized || !name || !valid_path(path) || mount_count == VFS_MAX_MOUNTS ||
        (path[1] && path[length(path)-1] == '/')) return 0;
    vfs_fs_ops_t *ops = driver(name);
    if (!ops) return 0;
    for (uint32_t i = 0; i < mount_count; ++i)
        if (equal(path, mounts[i]->mount_point)) return 0;

    vfs_filesystem_t *fs = kmalloc(sizeof(*fs));
    if (!fs) return 0;
    copy(fs->name, name);
    copy(fs->mount_point, path);
    fs->ops = ops;
    fs->private_data = NULL;
    fs->volume_id = fs;
    fs->root = NULL;
    fs->refs = fs->mounted = 0;
    if (ops->mount(fs, device) != 1) {
        kfree(fs);
        return 0;
    }
    if (ops->get_root) fs->root = ops->get_root(fs);
    if (!fs->root || fs->root->type != VFS_TYPE_DIR) {
        if (ops->umount) ops->umount(fs);
        kfree(fs);
        return 0;
    }
    fs->root->fs = fs;
    fs->root->refcount = 1;
    fs->mounted = 1;
    mounts[mount_count++] = fs;
    return 1;
}

int vfs_volume_busy(const vfs_filesystem_t *fs) {
    for (uint32_t i = 0; i < mount_count; ++i) {
        vfs_filesystem_t *other = mounts[i];
        if (other->ops == fs->ops && other->volume_id == fs->volume_id &&
            __atomic_load_n(&other->refs, __ATOMIC_ACQUIRE) != (other == fs))
            return 1;
    }
    return 0;
}

/* Called by unlink/rmdir with a single transient parent reference. Owned
 * references outside the fd table conservatively pin the entire volume. */
int vfs_inode_busy(const vfs_filesystem_t *fs, uint64_t ino) {
    for (uint32_t i = 0; i < mount_count; ++i) {
        vfs_filesystem_t *m = mounts[i];
        if (m->ops != fs->ops || m->volume_id != fs->volume_id) continue;
        uint32_t known = m == fs;
        for (unsigned j = 0; j < VFS_MAX_OPEN_FILES; ++j) {
            if (!files[j].in_use || files[j].node->fs != m) continue;
            if (files[j].node->inode == ino) return 1;
            ++known;
        }
        if (__atomic_load_n(&m->refs,__ATOMIC_ACQUIRE) != known) return 1;
    }
    return 0;
}

int vfs_mount_point(uint32_t index, char *out, size_t capacity) {
    STORAGE_GUARD(0);
    if (index >= mount_count || !out || length(mounts[index]->mount_point) >= capacity) return 0;
    copy(out, mounts[index]->mount_point);
    return 1;
}

static int unmount_at(uint32_t i) {
    vfs_filesystem_t *fs = mounts[i];
    if (__atomic_load_n(&fs->refs, __ATOMIC_ACQUIRE)) return 0;
    if (fs->ops->umount && fs->ops->umount(fs) != 1) return 0;
    while (i + 1 < mount_count) {
        mounts[i] = mounts[i+1];
        ++i;
    }
    mounts[--mount_count] = NULL;
    kfree(fs);
    return 1;
}

int vfs_umount(const char *path) {
    STORAGE_GUARD(0);
    if (!path) return 0;
    for (uint32_t i = 0; i < mount_count; ++i)
        if (equal(path, mounts[i]->mount_point)) return unmount_at(i);
    return 0;
}

int vfs_umount_type(const char *name) {
    STORAGE_GUARD(0);
    if (!name) return 0;
    for (uint32_t i = 0; i < mount_count; ++i)
        if (equal(name, mounts[i]->name) && __atomic_load_n(&mounts[i]->refs, __ATOMIC_ACQUIRE))
            return 0;
    for (uint32_t i = mount_count; i; --i)
        if (equal(name, mounts[i-1]->name) && !unmount_at(i-1)) return 0;
    return 1;
}

static vfs_filesystem_t *select_mount(const char *path) {
    vfs_filesystem_t *best = NULL;
    size_t longest = 0;
    for (uint32_t i = 0; i < mount_count; ++i) {
        const char *prefix = mounts[i]->mount_point;
        size_t n = 0;
        while (prefix[n] && prefix[n] == path[n]) ++n;
        if (!prefix[n] && n > longest && (n == 1 || !path[n] || path[n] == '/')) {
            best = mounts[i];
            longest = n;
        }
    }
    return best;
}

void vfs_node_put(vfs_node_t *node) {
    if (!node) return;
    vfs_filesystem_t *fs = node->fs;
    if (!__atomic_sub_fetch(&node->refcount, 1, __ATOMIC_ACQ_REL) &&
        node->ops && node->ops->release) node->ops->release(node);
    __atomic_sub_fetch(&fs->refs, 1, __ATOMIC_RELEASE);
}

/* Expand relative links from the directory containing the link. Restart at
 * the mount table for each expansion, with a bounded number of restarts. */
static char *expand_link(vfs_node_t *node, const char *path, const char *base, const char *tail) {
    char *result = kmalloc(2*VFS_PATH_MAX);
    if (!result) return NULL;
    char *target = result+VFS_PATH_MAX;
    if (!node->ops || !node->ops->readlink || !node->ops->readlink(node,target)) goto bad;
    size_t n = target[0] == '/' ? 1 : (size_t)(base-path);
    if (n > 1) --n;
    for (size_t i = 0; i < n; ++i) result[i] = path[i];
    const char *p = target;
    while (*p) {
        while (*p == '/') ++p;
        const char *s = p;
        while (*p && *p != '/') ++p;
        size_t len = p-s;
        if (!len || (len == 1 && *s == '.')) continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            while (n > 1 && result[n-1] != '/') --n;
            if (n > 1) --n;
            continue;
        }
        if (len >= VFS_NAME_MAX || n+(n>1)+len >= VFS_PATH_MAX) goto bad;
        if (n > 1) result[n++] = '/';
        while (s < p) result[n++] = *s++;
    }
    if (n == 1 && *tail == '/') ++tail;
    if (n+length(tail) >= VFS_PATH_MAX) goto bad;
    copy(result+n,tail);
    return result;
bad:
    kfree(result);
    return NULL;
}

static vfs_node_t *walk(const char *path, int follow, char **next) {
    if (!valid_path(path)) return NULL;
    vfs_filesystem_t *fs = select_mount(path);
    if (!fs) return NULL;
    vfs_node_t *node = fs->root;
    __atomic_add_fetch(&node->refcount, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&fs->refs, 1, __ATOMIC_RELAXED);
    const char *p = path + length(fs->mount_point);
    if (*p == '/') ++p;
    while (*p) {
        char component[VFS_NAME_MAX];
        const char *start = p;
        size_t n = 0;
        while (*p && *p != '/') component[n++] = *p++;
        component[n] = 0;
        vfs_node_t *child = NULL;
        if (node->type == VFS_TYPE_DIR && permitted(node,1) && node->ops && node->ops->finddir)
            child = node->ops->finddir(node, component);
        vfs_node_put(node);
        if (!child) return NULL;
        node = child;
        __atomic_add_fetch(&fs->refs, 1, __ATOMIC_RELAXED);
        if (node->type == VFS_TYPE_SYMLINK && (follow || *p)) {
            *next = expand_link(node,path,start,p);
            vfs_node_put(node);
            return NULL;
        }
        if (*p == '/') {
            if (node->type != VFS_TYPE_DIR) {
                vfs_node_put(node);
                return NULL;
            }
            ++p;
        }
    }
    return node;
}

static vfs_node_t *resolve_links(const char *path, int follow) {
    char *owned = NULL;
    for (unsigned i = 0; i <= 16; ++i) {
        char *next = NULL;
        vfs_node_t *node = walk(path,follow,&next);
        kfree(owned);
        if (!next) return node;
        path = owned = next;
    }
    kfree(owned);
    return NULL;
}

static vfs_node_t *resolve(const char *path) { return resolve_links(path,1); }

int vfs_searchable(const char *path) {
    STORAGE_GUARD(0);
    vfs_node_t *n = resolve(path);
    int ok = n && n->type == VFS_TYPE_DIR && permitted(n,1);
    vfs_node_put(n);
    return ok;
}

vfs_node_t *vfs_resolve_path(const char *path) {
    STORAGE_GUARD(NULL);
    vfs_node_t *node = resolve(path);
    if (node && node->ops && node->ops->pin) node->ops->pin(node);
    return node;
}

static int stat_node(vfs_node_t *node, vfs_stat_t *out) {
    out->uid = out->gid = 0;
    if (node->ops && node->ops->stat) return node->ops->stat(node, out) == 1;
    out->type = node->type;
    out->size = node->size;
    out->inode = node->inode;
    out->mode = node->type == VFS_TYPE_DIR ? 0755 : 0644;
    out->atime = out->mtime = out->ctime = 0;
    return 1;
}

int vfs_stat(const char *path, vfs_stat_t *out) {
    STORAGE_GUARD(0);
    if (!out) return 0;
    vfs_node_t *node = resolve(path);
    if (!node) return 0;
    int ok = stat_node(node, out);
    vfs_node_put(node);
    return ok;
}

int vfs_chmod(const char *path, uint32_t mode) {
    STORAGE_GUARD(0);
    vfs_node_t *n = resolve(path);
    if (!n) return 0;
    vfs_stat_t st;
    int ok = mode <= 0777 && n->ops && n->ops->chmod &&
             (!vfs_id(0) || (stat_node(n,&st) && st.uid == vfs_id(0))) && n->ops->chmod(n,mode);
    vfs_node_put(n);
    return ok;
}

int vfs_chown(const char *path, uint32_t uid, uint32_t gid) {
    STORAGE_GUARD(0);
    if (vfs_id(0) || uid == UINT32_MAX || gid == UINT32_MAX) return 0;
    vfs_node_t *n = resolve(path);
    if (!n) return 0;
    int ok = n->ops && n->ops->chown && n->ops->chown(n,uid,gid);
    vfs_node_put(n);
    return ok;
}

static vfs_node_t *resolve_parent(const char *path, const char **name) {
    size_t n = length(path);
    while (path[n-1] != '/') --n;
    *name = path+n;
    char parent[VFS_PATH_MAX];
    if (n > 1) --n;
    for (size_t i = 0; i < n; ++i) parent[i] = path[i];
    parent[n] = 0;
    return resolve(parent);
}

static int new_link(const char *from, const char *to, int symbolic) {
    if (!from || !*from || length(from) >= VFS_PATH_MAX ||
        !valid_path(to) || to[length(to)-1] == '/') return 0;
    vfs_filesystem_t *fs = select_mount(to);
    if (!fs || equal(to,fs->mount_point)) return 0;
    const char *name;
    vfs_node_t *dir = resolve_parent(to,&name);
    vfs_node_t *file = symbolic ? NULL : resolve(from);
    vfs_stat_t st;
    int ok = dir && dir->fs == fs && dir->type == VFS_TYPE_DIR && permitted(dir,3) && dir->ops &&
             dir->ops->link && (symbolic || (file && file->type == VFS_TYPE_FILE &&
             (!vfs_id(0) || (stat_node(file,&st) && st.uid == vfs_id(0))) &&
             file->fs->ops == fs->ops && file->fs->volume_id == fs->volume_id)) &&
             dir->ops->link(dir,name,file,symbolic ? from : NULL);
    vfs_node_put(dir);
    vfs_node_put(file);
    return ok;
}
int vfs_link(const char *from, const char *to) {
    STORAGE_GUARD(0);
    return new_link(from,to,0);
}
int vfs_symlink(const char *target, const char *to) {
    STORAGE_GUARD(0);
    return new_link(target,to,1);
}
int vfs_readlink(const char *path, char *out) {
    STORAGE_GUARD(0);
    vfs_node_t *node = resolve_links(path,0);
    int ok = node && out && node->type == VFS_TYPE_SYMLINK && node->ops &&
             node->ops->readlink && node->ops->readlink(node,out);
    vfs_node_put(node);
    return ok;
}

int vfs_rename(const char *from, const char *to) {
    STORAGE_GUARD(0);
    if (!valid_path(from) || !valid_path(to)) return 0;
    vfs_filesystem_t *a = select_mount(from), *b = select_mount(to);
    if (!a || !b || a->ops != b->ops || a->volume_id != b->volume_id ||
        equal(from, a->mount_point) || equal(to, b->mount_point) ||
        from[length(from)-1] == '/' || to[length(to)-1] == '/') return 0;
    if (vfs_id(0) && !a->ops->permissions) return 0;
    if (!a->ops->rename) {
        const char *name, *dest;
        vfs_node_t *src = resolve_parent(from,&name);
        vfs_node_t *dst = resolve_parent(to,&dest);
        int ok = src && dst && src->fs == a && dst->fs == b &&
                 src->type == VFS_TYPE_DIR && dst->type == VFS_TYPE_DIR &&
                 permitted(src,3) && permitted(dst,3) &&
                 src->ops && src->ops->move && src->ops->move(src,name,dst,dest);
        vfs_node_put(src);
        vfs_node_put(dst);
        return ok;
    }
    if (a->mount_point[1]) from += length(a->mount_point);
    if (b->mount_point[1]) to += length(b->mount_point);
    return a->ops->rename(a, from, to) == 1;
}

enum change { CREATE, UNLINK, MKDIR, RMDIR };
static int change_path(const char *path, enum change action, uint32_t mode) {
    if (!valid_path(path)) return 0;
    vfs_filesystem_t *fs = select_mount(path);
    if (!fs || equal(path, fs->mount_point)) return 0;
    if (vfs_id(0) && !fs->ops->permissions) return 0;
    if (path[length(path)-1] == '/') return 0;
    const char *name;
    vfs_node_t *dir = resolve_parent(path,&name);
    if (!dir) return 0;
    vfs_node_ops_t *ops = dir->ops;
    int ok = 0;
    if (dir->type == VFS_TYPE_DIR && dir->fs == fs && permitted(dir,3) && ops) {
        switch (action) {
        case CREATE: if (ops->create) ok = ops->create(dir, name, mode); break;
        case UNLINK: if (ops->unlink) ok = ops->unlink(dir, name); break;
        case MKDIR:  if (ops->mkdir) ok = ops->mkdir(dir, name, mode); break;
        case RMDIR:  if (ops->rmdir) ok = ops->rmdir(dir, name); break;
        }
    }
    vfs_node_put(dir);
    return ok == 1;
}

int vfs_create(const char *path, uint32_t mode) {
    STORAGE_GUARD(0);
    return change_path(path, CREATE, mode);
}
int vfs_unlink(const char *path) {
    STORAGE_GUARD(0);
    return change_path(path, UNLINK, 0);
}
int vfs_mkdir(const char *path, uint32_t mode) {
    STORAGE_GUARD(0);
    return change_path(path, MKDIR, mode);
}
int vfs_rmdir(const char *path) {
    STORAGE_GUARD(0);
    return change_path(path, RMDIR, 0);
}

static vfs_file_t *file_at(int fd) {
    if (fd < 0 || fd >= VFS_MAX_OPEN_FILES || !files[fd].in_use) return NULL;
    return &files[fd];
}

int vfs_open(const char *path, uint32_t flags) {
    return vfs_open_mode(path,flags,0644);
}

int vfs_open_mode(const char *path, uint32_t flags, uint32_t mode) {
    STORAGE_GUARD(-1);
    int execute = flags == VFS_O_EXEC;
    if (execute) flags = VFS_O_RDONLY;
    const uint32_t access = flags & (VFS_O_RDONLY | VFS_O_WRONLY | VFS_O_RDWR);
    if ((access != VFS_O_RDONLY && access != VFS_O_WRONLY && access != VFS_O_RDWR) ||
        (flags & ~(access | VFS_O_CREAT | VFS_O_TRUNC | VFS_O_APPEND | VFS_O_EXCL)) ||
        ((flags & VFS_O_EXCL) && !(flags & VFS_O_CREAT)) ||
        (access == VFS_O_RDONLY && (flags & (VFS_O_TRUNC | VFS_O_APPEND)))) return -1;
    int fd = 0;
    while (fd < VFS_MAX_OPEN_FILES && files[fd].in_use) ++fd;
    if (fd == VFS_MAX_OPEN_FILES) return -1;
    vfs_node_t *node = resolve(path);
    if (node && (flags & VFS_O_EXCL)) { vfs_node_put(node); return -1; }
    if (!node && (flags & VFS_O_CREAT) && change_path(path, CREATE, mode & 0777))
        node = resolve(path);
    if (!node) return -1;
    unsigned want = execute ? 1 : access == VFS_O_RDWR ? 6 : access == VFS_O_WRONLY ? 2 : 4;
    if (!permitted(node,want) || (node->type == VFS_TYPE_DIR && flags != VFS_O_RDONLY) ||
        (node->ops && node->ops->open && node->ops->open(node, flags) != 1)) {
        vfs_node_put(node);
        return -1;
    }
    if (node->ops && node->ops->pin) node->ops->pin(node);
    files[fd] = (vfs_file_t){ .node = node, .flags = flags, .refs = 1, .in_use = 1 };
    return fd;
}

int vfs_replace(int fd, const void *buf, uint32_t len) {
    STORAGE_GUARD(0);
    vfs_file_t *f = file_at(fd);
    if (!f || (f->flags & (VFS_O_RDONLY | VFS_O_APPEND)) ||
        !f->node->ops || !f->node->ops->replace) return 0;
    return f->node->ops->replace(f->node, buf, len);
}

int vfs_dup(int fd) {
    STORAGE_GUARD(-1);
    vfs_file_t *file = file_at(fd);
    if (!file || file->refs == UINT32_MAX) return -1;
    ++file->refs;
    return fd;
}

int vfs_close(int fd) {
    STORAGE_GUARD(0);
    vfs_file_t *file = file_at(fd);
    if (!file) return 0;
    if (--file->refs) return 1;
    vfs_node_t *node = file->node;
    int ok = !node->ops || !node->ops->close || node->ops->close(node) == 1;
    file->in_use = 0;
    file->node = NULL;
    vfs_node_put(node);
    return ok;
}

int vfs_is_tty(int fd) {
    STORAGE_GUARD(0);
    vfs_file_t *f = file_at(fd);
    return f && (f->node->flags & VFS_NODE_TTY);
}

uint32_t vfs_flags(int fd) {
    STORAGE_GUARD(0);
    vfs_file_t *f = file_at(fd);
    return f ? f->flags : 0;
}

int vfs_fstat(int fd, vfs_stat_t *out) {
    STORAGE_GUARD(0);
    vfs_file_t *f = file_at(fd);
    return f && out && stat_node(f->node, out);
}

int vfs_fsync(int fd) {
    STORAGE_GUARD(0);
    vfs_file_t *f = file_at(fd);
    if (!f || (f->node->flags & VFS_NODE_TTY)) return 0;
    vfs_filesystem_t *fs = f->node->fs;
    return !fs->ops->sync || fs->ops->sync(fs);
}

int64_t vfs_pread(int fd, void *buf, uint64_t size, uint64_t offset) {
    STORAGE_GUARD(-1);
    vfs_file_t *f = file_at(fd);
    if (!f || (f->flags & VFS_O_WRONLY) || f->node->type != VFS_TYPE_FILE ||
        (f->node->flags & VFS_NODE_TTY) || !f->node->ops || !f->node->ops->read ||
        (!buf && size) || offset > INT64_MAX || size > INT64_MAX - offset) return -1;
    return size ? f->node->ops->read(f->node, buf, offset, size) : 0;
}

int64_t vfs_read(int fd, void *buf, uint64_t size) {
    STORAGE_GUARD(-1);
    vfs_file_t *f = file_at(fd);
    if (!f || (!buf && size) || (f->flags & VFS_O_WRONLY) || f->node->type != VFS_TYPE_FILE ||
        !f->node->ops || !f->node->ops->read) return -1;
    if (!size) return 0;
    int64_t n = f->node->ops->read(f->node, buf, f->offset, size);
    if (n > 0) f->offset += n;
    return n;
}

int64_t vfs_write(int fd, const void *buf, uint64_t size) {
    STORAGE_GUARD(-1);
    vfs_file_t *f = file_at(fd);
    if (!f || (!buf && size) || (f->flags & VFS_O_RDONLY) || f->node->type != VFS_TYPE_FILE ||
        !f->node->ops || !f->node->ops->write) return -1;
    if (!size) return 0;
    uint64_t pos = f->offset;
    if (f->flags & VFS_O_APPEND) {
        vfs_stat_t st;
        if (!stat_node(f->node, &st)) return -1;
        pos = st.size;
    }
    if (pos > INT64_MAX || size > INT64_MAX - pos) return -1;
    int64_t n = f->node->ops->write(f->node, buf, pos, size);
    if (n > 0) f->offset = pos + n;
    return n;
}

int64_t vfs_seek(int fd, int64_t offset, int whence) {
    STORAGE_GUARD(-1);
    vfs_file_t *f = file_at(fd);
    if (!f) return -1;
    uint64_t base = 0;
    if (whence == VFS_SEEK_CUR) base = f->offset;
    else if (whence == VFS_SEEK_END) {
        vfs_stat_t st;
        if (f->node->type == VFS_TYPE_DIR || !stat_node(f->node, &st)) return -1;
        base = st.size;
    } else if (whence != VFS_SEEK_SET) return -1;
    if (base > INT64_MAX || offset < -(int64_t)base || offset > INT64_MAX - (int64_t)base)
        return -1;
    int64_t pos = (int64_t)base + offset;
    f->offset = pos;
    return pos;
}

int64_t vfs_tell(int fd) {
    STORAGE_GUARD(-1);
    vfs_file_t *f = file_at(fd);
    return f ? (int64_t)f->offset : -1;
}

int vfs_readdir(int fd, vfs_dirent_t *out) {
    STORAGE_GUARD(-1);
    vfs_file_t *f = file_at(fd);
    if (!f || !out || f->node->type != VFS_TYPE_DIR || f->offset > UINT32_MAX ||
        !f->node->ops || !f->node->ops->readdir) return -1;
    int result = f->node->ops->readdir(f->node, (uint32_t)f->offset, out);
    if (result == 1) ++f->offset;
    return result;
}
