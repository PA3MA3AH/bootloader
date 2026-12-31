/* Read-only ext2, classic 1/2/4 KiB blocks. No journal, extents or symlinks.
 * The storage mutex protects the per-volume scratch block. */
#include "partition.h"
#include "vfs.h"
#include "kheap.h"
#include "sysfs.h"

typedef struct {
    PARTITION_INFO *part;
    uint32_t blocks, inodes, size, per_group, inode_size;
    uint8_t buf[4096];
} ext2_t;

typedef struct {
    vfs_node_t node;
    uint32_t pointers[13];
    uint16_t mode;
} inode_t;

static vfs_node_ops_t ops;
static uint32_t u16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t u32(const uint8_t *p) { return u16(p) | u16(p+2) << 16; }

static int block(ext2_t *fs, uint32_t n) {
    return n && n < fs->blocks &&
        partition_read(fs->part, (uint64_t)n * (fs->size / 512), fs->size / 512, fs->buf);
}

static int mount_ext(vfs_filesystem_t *mount, void *device) {
    PARTITION_INFO *part = device;
    uint8_t sb[1024];
    if (!part || part->parent->sector_size != 512 || !partition_read(part, 2, 2, sb) ||
        u16(sb+56) != 0xef53 || u16(sb+58) != 1 || u32(sb+24) > 2 ||
        (u32(sb+92) & 4) || (u32(sb+96) & ~2U) || (u32(sb+100) & ~7U)) return 0;
    uint32_t size = 1024U << u32(sb+24), blocks = u32(sb+4);
    uint32_t isize = u32(sb+76) ? u16(sb+88) : 128;
    if (!blocks || (uint64_t)blocks * (size/512) > part->sector_count ||
        isize < 128 || isize > size || size % isize || !u32(sb+40)) return 0;
    ext2_t *fs = kmalloc(sizeof(*fs));
    if (!fs) return 0;
    fs->part = part;
    fs->size = size;
    fs->blocks = blocks;
    fs->inodes = u32(sb);
    fs->per_group = u32(sb+40);
    fs->inode_size = isize;
    mount->private_data = fs;
    mount->volume_id = part;
    return 1;
}

static int load_inode(vfs_filesystem_t *mount, uint32_t num, inode_t *out) {
    ext2_t *fs = mount->private_data;
    if (!num || num > fs->inodes) return 0;
    uint32_t group = (num - 1) / fs->per_group;
    uint32_t slots = fs->size / 32;
    if (!block(fs, (fs->size == 1024 ? 2 : 1) + group / slots)) return 0;
    uint32_t table = u32(fs->buf + group % slots * 32 + 8);
    uint64_t off = (uint64_t)((num-1) % fs->per_group) * fs->inode_size;
    if (!table || table + off / fs->size >= fs->blocks ||
        !block(fs, table + off / fs->size)) return 0;
    const uint8_t *raw = fs->buf + off % fs->size;
    uint32_t type = u16(raw) & 0xf000;
    if ((type != 0x4000 && type != 0x8000) || (type == 0x8000 && u32(raw+108))) return 0;
    *out = (inode_t){.mode = u16(raw) & 0555};
    out->node.fs = mount;
    out->node.ops = &ops;
    out->node.inode = num;
    out->node.size = u32(raw+4);
    out->node.refcount = 1;
    out->node.type = type == 0x4000 ? VFS_TYPE_DIR : VFS_TYPE_FILE;
    for (unsigned i = 0; i < 13; ++i) out->pointers[i] = u32(raw + 40 + i * 4);
    return out->node.size <= (12 + fs->size / 4) * fs->size;
}

static int data_block(vfs_node_t *n, unsigned index) {
    ext2_t *fs = n->fs->private_data;
    inode_t *file = (inode_t *)n;
    uint32_t id = 0;
    if (index < 12) id = file->pointers[index];
    else if (file->pointers[12]) {
        if (index-12 >= fs->size/4 || !block(fs, file->pointers[12])) return 0;
        id = u32(fs->buf + (index-12)*4);
    }
    if (id) return block(fs, id);
    for (unsigned i = 0; i < fs->size; ++i) fs->buf[i] = 0;
    return 1;
}

static int64_t read_file(vfs_node_t *n, void *buf, uint64_t off, uint64_t len) {
    ext2_t *fs = n->fs->private_data;
    uint64_t done = 0;
    while (off < n->size && done < len) {
        if (!data_block(n, off / fs->size)) return -1;
        unsigned i = off % fs->size;
        while (i < fs->size && off < n->size && done < len) {
            ((uint8_t *)buf)[done++] = fs->buf[i++];
            ++off;
        }
    }
    return done;
}

static int scan(vfs_node_t *dir, const char *name, uint32_t index, vfs_dirent_t *out) {
    ext2_t *fs = dir->fs->private_data;
    for (uint32_t off = 0; off < dir->size;) {
        if (!data_block(dir, off / fs->size)) return -1;
        for (unsigned pos = 0; pos < fs->size && off < dir->size;) {
            const uint8_t *r = fs->buf + pos;
            if (fs->size-pos < 8 || dir->size-off < 8) return -1;
            uint32_t id = u32(r), rec = u16(r+4), len = r[6];
            if (rec < 8+len || rec % 4 || rec > fs->size-pos || rec > dir->size-off) return -1;
            pos += rec;
            off += rec;
            if (!id || !len || (len == 1 && r[8] == '.') ||
                (len == 2 && r[8] == '.' && r[9] == '.')) continue;
            if (r[7] > 2) continue;
            unsigned j = 0;
            while (j < len && r[8+j] && r[8+j] != '/' &&
                   (!name || (uint8_t)name[j] == r[8+j])) ++j;
            if (j != len || (name && name[j]) || index--) continue;
            *out = (vfs_dirent_t){.inode = id};
            for (j = 0; j < len; ++j) out->name[j] = r[8+j];
            inode_t child;
            if (!load_inode(dir->fs, id, &child)) return -1;
            out->size = child.node.size;
            out->type = child.node.type;
            out->mode = child.mode;
            return 1;
        }
    }
    return 0;
}

static int list(vfs_node_t *dir, uint32_t i, vfs_dirent_t *out) {
    return scan(dir, NULL, i, out);
}
static vfs_node_t *get(vfs_filesystem_t *fs, const char *name, uint32_t id) {
    inode_t *item = kmalloc(sizeof(*item));
    if (!item || !load_inode(fs, id, item)) { kfree(item); return NULL; }
    for (unsigned i = 0; (item->node.name[i] = name[i]); ++i) {}
    return &item->node;
}
static vfs_node_t *lookup(vfs_node_t *dir, const char *name) {
    vfs_dirent_t entry;
    return scan(dir, name, 0, &entry) == 1 ? get(dir->fs, name, entry.inode) : NULL;
}
static int open_node(vfs_node_t *node, uint32_t flags) {
    (void)node;
    return flags == VFS_O_RDONLY;
}
static int stat_node(vfs_node_t *n, vfs_stat_t *out) {
    *out = (vfs_stat_t){.size=n->size, .type=n->type, .inode=n->inode, .mode=((inode_t *)n)->mode};
    return 1;
}
static void release(vfs_node_t *n) { kfree(n); }
static vfs_node_ops_t ops = {.finddir=lookup, .open=open_node, .stat=stat_node,
                              .read=read_file, .readdir=list, .release=release};
static vfs_node_t *root(vfs_filesystem_t *fs) { return get(fs, "/", 2); }
static int unmount(vfs_filesystem_t *fs) {
    kfree(fs->root);
    kfree(fs->private_data);
    return 1;
}
void ext2_init(void) {
    static vfs_fs_ops_t fs = {.mount=mount_ext, .get_root=root, .umount=unmount};
    if (!vfs_register_filesystem("ext2", &fs)) return;
    ext2_mount_all();
}

void ext2_mount_all(void) {
    for (unsigned i = 0; i < partition_get_count(); ++i) {
        PARTITION_INFO *p = partition_get(i);
        if (!p || p->type != 0x83) continue;
        char path[PARTITION_NAME_MAX+1] = "/";
        for (unsigned j = 0; (path[j+1] = p->name[j]); ++j) {}
        vfs_mount("ext2", path, p);
    }
}
