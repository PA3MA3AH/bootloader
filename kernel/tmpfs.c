#include "sysfs.h"
#include "vfs.h"
#include "kheap.h"

/* Bounded RAM disk. The mount owns one reference to each linked inode.
 * The VFS storage lock serializes lookup, resize and removal. */
#define TMP_BYTES (4U << 20)
#define TMP_NODES 256
typedef struct entry {
    vfs_node_t node;
    struct entry *next, *parent;
    uint8_t *data;
    uint32_t mode, uid, gid;
} entry_t;
typedef struct {
    entry_t *entries;
    unsigned count;
    uint64_t bytes, serial;
} tmpfs_t;
static vfs_node_ops_t ops;

static entry_t **find(vfs_node_t *parent, const char *name) {
    tmpfs_t *fs = parent->fs->private_data;
    entry_t **p = &fs->entries;
    while (*p) {
        if ((*p)->parent == (entry_t *)parent) {
            const char *a = (*p)->node.name, *b = name;
            while (*a && *a == *b) { ++a; ++b; }
            if (*a == *b) break;
        }
        p = &(*p)->next;
    }
    return p;
}

static vfs_node_t *lookup(vfs_node_t *dir, const char *name) {
    entry_t *e = *find(dir, name);
    if (!e) return NULL;
    __atomic_add_fetch(&e->node.refcount, 1, __ATOMIC_RELAXED);
    return &e->node;
}

static int add(vfs_filesystem_t *mount, vfs_node_t *dir, const char *name,
               uint32_t mode, uint32_t type) {
    tmpfs_t *fs = mount->private_data;
    if (fs->count >= TMP_NODES || (dir && *find(dir, name))) return 0;
    entry_t *e = kcalloc(1, sizeof(*e));
    if (!e) return 0;
    e->parent = (entry_t *)dir;
    e->node = (vfs_node_t){.ops = &ops, .fs = mount, .refcount = 1,
                          .inode = ++fs->serial, .type = type};
    for (size_t i = 0; (e->node.name[i] = name[i]); ++i) {}
    e->mode = mode;
    e->uid = vfs_id(0);
    e->gid = vfs_id(1);
    e->next = fs->entries;
    fs->entries = e;
    ++fs->count;
    return 1;
}

static int create(vfs_node_t *dir, const char *name, uint32_t mode) {
    return add(dir->fs, dir, name, mode, VFS_TYPE_FILE);
}
static int mkdir_dir(vfs_node_t *dir, const char *name, uint32_t mode) {
    return add(dir->fs, dir, name, mode, VFS_TYPE_DIR);
}

static void truncate_file(entry_t *e) {
    tmpfs_t *fs = e->node.fs->private_data;
    fs->bytes -= e->node.size;
    kfree(e->data);
    e->data = NULL;
    e->node.size = 0;
}

static int sticky(entry_t *e) {
    return (e->parent->mode & 01000) && vfs_id(0) && vfs_id(0) != e->uid &&
           vfs_id(0) != e->parent->uid;
}

static int drop(vfs_node_t *dir, const char *name, uint32_t type) {
    tmpfs_t *fs = dir->fs->private_data;
    entry_t **link = find(dir, name), *e = *link;
    if (e && sticky(e)) return 0;
    if (!e || e->node.type != type ||
        __atomic_load_n(&e->node.refcount, __ATOMIC_ACQUIRE) != 1) return 0;
    for (entry_t *p = fs->entries; p; p = p->next) if (p->parent == e) return 0;
    *link = e->next;
    truncate_file(e);
    kfree(e);
    --fs->count;
    return 1;
}

static int unlink_file(vfs_node_t *dir, const char *name) {
    return drop(dir, name, VFS_TYPE_FILE);
}
static int rmdir_dir(vfs_node_t *dir, const char *name) {
    return drop(dir, name, VFS_TYPE_DIR);
}
static int change_mode(vfs_node_t *n, uint32_t mode) {
    entry_t *e = (entry_t *)n;
    e->mode = (e->mode & 01000) | (mode & 0777);
    return 1;
}
static int change_owner(vfs_node_t *n, uint32_t uid, uint32_t gid) {
    entry_t *e = (entry_t *)n;
    e->uid = uid;
    e->gid = gid;
    return 1;
}
static int open_node(vfs_node_t *n, uint32_t flags) {
    if (flags & VFS_O_TRUNC) truncate_file((entry_t *)n);
    return 1;
}
static int stat_node(vfs_node_t *n, vfs_stat_t *out) {
    entry_t *e = (entry_t *)n;
    *out = (vfs_stat_t){.type=n->type, .inode=n->inode, .size=n->size,
                        .mode=e->mode, .uid=e->uid, .gid=e->gid};
    return 1;
}
static int list(vfs_node_t *dir, uint32_t index, vfs_dirent_t *out) {
    tmpfs_t *fs = dir->fs->private_data;
    for (entry_t *e = fs->entries; e; e = e->next) {
        if (e->parent != (entry_t *)dir || index--) continue;
        *out = (vfs_dirent_t){.type=e->node.type, .inode=e->node.inode,
                              .size=e->node.size, .mode=e->mode};
        for (size_t i = 0; (out->name[i] = e->node.name[i]); ++i) {}
        return 1;
    }
    return 0;
}
static int64_t read_file(vfs_node_t *n, void *buf, uint64_t off, uint64_t len) {
    if (off >= n->size) return 0;
    if (len > n->size - off) len = n->size - off;
    for (size_t i = 0; i < len; ++i) ((uint8_t *)buf)[i] = ((entry_t *)n)->data[off+i];
    return len;
}
static int64_t write_file(vfs_node_t *n, const void *buf, uint64_t off, uint64_t len) {
    entry_t *e = (entry_t *)n;
    tmpfs_t *fs = n->fs->private_data;
    if (off > TMP_BYTES || len > TMP_BYTES - off) return -1;
    uint64_t end = off + len;
    if (end > n->size) {
        if (end - n->size > TMP_BYTES - fs->bytes) return -1;
        uint8_t *p = krealloc(e->data, end);
        if (!p) return -1;
        for (size_t i = n->size; i < off; ++i) p[i] = 0;
        e->data = p;
        fs->bytes += end - n->size;
        n->size = end;
    }
    for (size_t i = 0; i < len; ++i) e->data[off+i] = ((const uint8_t *)buf)[i];
    return len;
}
static int replace(vfs_node_t *n, const void *buf, uint32_t len) {
    entry_t *e = (entry_t *)n;
    tmpfs_t *fs = n->fs->private_data;
    if (len > TMP_BYTES - fs->bytes + n->size) return 0;
    uint8_t *copy = len ? kmalloc(len) : NULL;
    if (len && !copy) return 0;
    for (unsigned i = 0; i < len; ++i) copy[i] = ((const uint8_t *)buf)[i];
    truncate_file(e);
    e->data = copy;
    n->size = len;
    fs->bytes += len;
    return 1;
}
static int move_file(vfs_node_t *dir, const char *name, vfs_node_t *dst, const char *to) {
    entry_t *e = *find(dir,name);
    if (dir != dst || !e || e->node.type != VFS_TYPE_FILE || sticky(e) || *find(dir,to)) return 0;
    for (unsigned j = 0; (e->node.name[j] = to[j]); ++j) {}
    return 1;
}
static vfs_node_ops_t ops = {
    .move=move_file, .chown=change_owner,
    .replace=replace,
    .finddir=lookup, .open=open_node, .stat=stat_node, .readdir=list,
    .create=create, .mkdir=mkdir_dir, .unlink=unlink_file, .rmdir=rmdir_dir,
    .read=read_file, .write=write_file, .chmod=change_mode
};
static int mount_tmp(vfs_filesystem_t *fs, void *device) {
    (void)device;
    fs->private_data = kcalloc(1, sizeof(tmpfs_t));
    return fs->private_data != NULL;
}
static vfs_node_t *root(vfs_filesystem_t *fs) {
    if (!add(fs, NULL, "/", 01777, VFS_TYPE_DIR)) return NULL;
    return &((tmpfs_t *)fs->private_data)->entries->node;
}
static int unmount(vfs_filesystem_t *mount) {
    tmpfs_t *fs = mount->private_data;
    while (fs->entries) {
        entry_t *e = fs->entries;
        fs->entries = e->next;
        truncate_file(e);
        kfree(e);
    }
    kfree(fs);
    return 1;
}
int tmpfs_init(void) {
    static vfs_fs_ops_t fs = {.mount=mount_tmp, .umount=unmount, .get_root=root,
                              .permissions=1};
    return vfs_register_filesystem("tmpfs", &fs) && vfs_mount("tmpfs", "/tmp", NULL);
}
