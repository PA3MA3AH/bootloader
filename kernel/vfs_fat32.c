#include "vfs_fat32.h"
#include "vfs.h"
#include "fat32.h"
#include "kheap.h"
#include "storage.h"

/* A dirent's cluster may change on overwrite, even through another handle.
 * Keep the partition-relative path and look up fresh metadata for I/O. */
typedef struct {
    vfs_node_t node;
    int pinned_dir;
    char path[VFS_PATH_MAX];
} fat_node_t;

static vfs_node_ops_t node_ops;

static FAT32_FS *volume(vfs_node_t *node) {
    return node->fs->private_data;
}

static int child_path(vfs_node_t *dir, const char *name, char *out) {
    const char *base = ((fat_node_t *)dir)->path;
    size_t i = 0;
    while (base[i]) { out[i] = base[i]; ++i; }
    if (i > 1 && i + 1 < VFS_PATH_MAX) out[i++] = '/';
    while (*name && i + 1 < VFS_PATH_MAX) out[i++] = *name++;
    out[i] = 0;
    return !*name;
}

static void copy_name(char *out, const char *name) {
    while ((*out++ = *name++)) {}
}

static int refresh(vfs_node_t *node, FAT32_DIR_ENTRY *entry) {
    if (!fat32_lookup(volume(node), ((fat_node_t *)node)->path, entry)) return 0;
    if ((node->type == VFS_TYPE_DIR) != entry->is_dir) return 0;
    node->inode = entry->first_cluster;
    node->size = entry->size;
    return 1;
}

static vfs_node_t *new_node(vfs_filesystem_t *fs, const char *path) {
    FAT32_DIR_ENTRY entry;
    if (!fat32_lookup(fs->private_data, path, &entry)) return NULL;
    fat_node_t *item = kmalloc(sizeof(*item));
    if (!item) return NULL;
    vfs_node_t *node = &item->node;
    item->pinned_dir = 0;
    copy_name(item->path, path);
    copy_name(node->name, entry.name);
    node->fs = fs;
    node->ops = &node_ops;
    node->type = entry.is_dir ? VFS_TYPE_DIR : VFS_TYPE_FILE;
    node->inode = entry.first_cluster;
    node->size = entry.size;
    node->flags = 0;
    node->private_data = NULL;
    node->refcount = 1;
    if (!entry.is_dir)
        __atomic_add_fetch(&volume(node)->partition->live_file_nodes, 1, __ATOMIC_RELAXED);
    return node;
}

/* A transient parent used by change_path must not block its own rmdir.
 * The permanent mount root is never removable. */
static void pin(vfs_node_t *node) {
    fat_node_t *item = (fat_node_t *)node;
    if (node->type != VFS_TYPE_DIR || node == node->fs->root || item->pinned_dir) return;
    item->pinned_dir = 1;
    __atomic_add_fetch(&volume(node)->partition->live_dir_nodes, 1, __ATOMIC_RELAXED);
}

static void release(vfs_node_t *node) {
    if (node->type == VFS_TYPE_FILE)
        __atomic_sub_fetch(&volume(node)->partition->live_file_nodes, 1, __ATOMIC_RELEASE);
    if (((fat_node_t *)node)->pinned_dir)
        __atomic_sub_fetch(&volume(node)->partition->live_dir_nodes, 1, __ATOMIC_RELEASE);
    kfree((fat_node_t *)node);
}

static vfs_node_t *find_child(vfs_node_t *dir, const char *name) {
    char path[VFS_PATH_MAX];
    if (!child_path(dir, name, path)) return NULL;
    return new_node(dir->fs, path);
}

static uint32_t entry_mode(const FAT32_DIR_ENTRY *entry) {
    uint32_t mode = entry->is_dir ? 0755 : 0644;
    return (entry->attr & FAT32_ATTR_READ_ONLY) ? mode & ~0222U : mode;
}

static int node_stat(vfs_node_t *node, vfs_stat_t *out) {
    FAT32_DIR_ENTRY entry;
    if (!refresh(node, &entry)) return 0;
    out->mode = entry_mode(&entry);
    out->type = node->type;
    out->size = node->size;
    out->inode = node->inode;
    out->atime = out->mtime = out->ctime = 0;
    return 1;
}

static int read_dir(vfs_node_t *dir, uint32_t index, vfs_dirent_t *out) {
    FAT32_DIR_ENTRY entry;
    int status = fat32_readdir(volume(dir), (uint32_t)dir->inode, index, &entry);
    if (status != 1) return status;
    copy_name(out->name, entry.name);
    out->mode = entry_mode(&entry);
    out->type = entry.is_dir ? VFS_TYPE_DIR : VFS_TYPE_FILE;
    out->size = entry.size;
    out->inode = entry.first_cluster;
    return 1;
}

static int node_open(vfs_node_t *node, uint32_t flags) {
    if (flags & VFS_O_RDONLY) return 1;
    FAT32_DIR_ENTRY entry;
    PARTITION_INFO *part = volume(node)->partition;
    if (node->type != VFS_TYPE_FILE || (part->parent->flags & BLOCK_FLAG_READ_ONLY) ||
        !refresh(node, &entry) || (entry.attr & FAT32_ATTR_READ_ONLY)) return 0;
    if ((flags & VFS_O_TRUNC) && entry.size) {
        if (!fat32_write_file(NULL, part, ((fat_node_t *)node)->path, NULL, 0)) return 0;
        node->size = node->inode = 0;
    }
    return 1;
}

static int64_t node_read(vfs_node_t *node, void *buf, uint64_t offset, uint64_t size) {
    FAT32_DIR_ENTRY entry;
    if (!refresh(node, &entry)) return -1;
    return fat32_read_at(volume(node), &entry, buf, offset, size);
}

static int64_t node_write(vfs_node_t *node, const void *buf, uint64_t offset, uint64_t size) {
    FAT32_DIR_ENTRY entry;
    if ((volume(node)->partition->parent->flags & BLOCK_FLAG_READ_ONLY) ||
        offset > UINT32_MAX || size > UINT32_MAX - offset || !refresh(node, &entry) ||
        (entry.attr & FAT32_ATTR_READ_ONLY)) return -1;
    FAT32_FS *fs = volume(node);
    uint32_t end = (uint32_t)(offset + size);
    uint32_t total = end > entry.size ? end : entry.size;
    int ok;
    if (offset == 0 && end >= entry.size) {
        /* Full overwrite/truncate: no untranslated bytes to preserve. */
        ok = fat32_write_file(NULL, fs->partition, ((fat_node_t *)node)->path, buf, total);
    } else {
        /* Partial overwrite or extension: stream old data cluster by cluster
         * instead of allocating an image of the whole file in the kernel heap. */
        ok = fat32_write_patch(NULL, fs->partition, ((fat_node_t *)node)->path,
                               buf, (uint32_t)offset, (uint32_t)size);
    }
    if (!ok) return -1;
    node->size = total;
    return (int64_t)size;
}

static int create_file(vfs_node_t *dir, const char *name, uint32_t mode) {
    (void)mode;
    char path[VFS_PATH_MAX];
    PARTITION_INFO *part = volume(dir)->partition;
    return !(part->parent->flags & BLOCK_FLAG_READ_ONLY) && child_path(dir, name, path) &&
           fat32_create_file(NULL, part, path);
}

static int unlink_file(vfs_node_t *dir, const char *name) {
    char path[VFS_PATH_MAX];
    /* FAT nodes are path-based; never let a live handle bind to a reused name. */
    if (vfs_volume_busy(dir->fs)) return 0;
    PARTITION_INFO *part = volume(dir)->partition;
    return !(part->parent->flags & BLOCK_FLAG_READ_ONLY) && child_path(dir, name, path) &&
           fat32_delete_file(NULL, part, path);
}

static int mkdir_dir(vfs_node_t *dir, const char *name, uint32_t mode) {
    (void)mode;
    char path[VFS_PATH_MAX];
    PARTITION_INFO *part = volume(dir)->partition;
    return !(part->parent->flags & BLOCK_FLAG_READ_ONLY) && child_path(dir, name, path) &&
           fat32_mkdir(NULL, part, path);
}

static int rmdir_dir(vfs_node_t *dir, const char *name) {
    char path[VFS_PATH_MAX];
    if (vfs_volume_busy(dir->fs)) return 0;
    PARTITION_INFO *part = volume(dir)->partition;
    return !(part->parent->flags & BLOCK_FLAG_READ_ONLY) && child_path(dir, name, path) &&
           fat32_rmdir(NULL, part, path);
}

static int replace(vfs_node_t *n, const void *buf, uint32_t len) {
    if (!fat32_write_file(NULL, volume(n)->partition, ((fat_node_t *)n)->path, buf, len))
        return 0;
    n->size = len;
    return 1;
}

static vfs_node_ops_t node_ops = {
    .replace = replace,
    .open = node_open, .read = node_read, .write = node_write,
    .finddir = find_child, .readdir = read_dir, .stat = node_stat,
    .create = create_file, .unlink = unlink_file, .mkdir = mkdir_dir,
    .rmdir = rmdir_dir, .release = release, .pin = pin,
};

static int mount_volume(vfs_filesystem_t *fs, void *device) {
    PARTITION_INFO *part = device ? partition_find_by_name(device) : NULL;
    if (!part) return 0;
    FAT32_FS *vol = kmalloc(sizeof(*vol));
    if (!vol) return 0;
    if (!fat32_mount(part, vol)) {
        kfree(vol);
        return 0;
    }
    fs->private_data = vol;
    fs->volume_id = part;
    return 1;
}

static vfs_node_t *get_root(vfs_filesystem_t *fs) {
    return new_node(fs, "/");
}

static int unmount_volume(vfs_filesystem_t *fs) {
    if (fs->root) release(fs->root);
    kfree(fs->private_data);
    return 1;
}

static int rename_file(vfs_filesystem_t *fs, const char *from, const char *to) {
    FAT32_FS *vol = fs->private_data;
    return fat32_rename(NULL, vol->partition, from, to);
}

static int sync_volume(vfs_filesystem_t *fs) {
    FAT32_FS *vol = fs->private_data;
    return block_flush(vol->partition->parent);
}

int vfs_fat32_register(void) {
    static vfs_fs_ops_t ops = {
        .mount = mount_volume, .umount = unmount_volume, .get_root = get_root,
        .rename = rename_file, .sync = sync_volume,
    };
    return vfs_register_filesystem("fat32", &ops);
}

unsigned vfs_fat32_mount_all(void) {
    STORAGE_GUARD(0);
    /* Choose a root volume: prefer the one carrying init.elf, otherwise the
     * first valid FAT32 partition. It is mounted at "/" and also keeps its
     * /sdXpY alias so existing path-based callers remain compatible. */
    PARTITION_INFO *root = NULL;
    for (uint32_t i = 0; i < partition_get_count(); ++i) {
        PARTITION_INFO *part = partition_get(i);
        FAT32_FS fs;
        FAT32_DIR_ENTRY entry;
        if (!part || !fat32_mount(part, &fs)) continue;
        if (!root) root = part;
        if (fat32_lookup(&fs, "/init.elf", &entry) && !entry.is_dir) {
            root = part;
            break;
        }
    }
    if (root) vfs_mount("fat32", "/", root->name);

    unsigned mounted = 0;
    for (uint32_t i = 0; i < partition_get_count(); ++i) {
        PARTITION_INFO *part = partition_get(i);
        if (!part) continue;
        char path[PARTITION_NAME_MAX + 1] = "/";
        copy_name(path + 1, part->name);
        if (vfs_mount("fat32", path, part->name)) ++mounted;
    }
    return mounted;
}
