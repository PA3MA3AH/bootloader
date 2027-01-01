/* Classic ext2, 1/2/4 KiB blocks. No journal or extents.
 * The storage mutex protects the per-volume scratch block. */
#include "partition.h"
#include "vfs.h"
#include "kheap.h"
#include "sysfs.h"

typedef struct {
    uint32_t first_data, end, bitmap, imap, table;
} group_t;

typedef struct ext2_volume {
    PARTITION_INFO *part;
    struct ext2_volume *next;
    unsigned refs;
    uint32_t blocks, inodes, size, per_group, inode_size;
    uint32_t first, bpg, groups, table_blocks, first_ino, features, ro_features;
    int failed;
    uint8_t buf[4096];
    group_t group[];
} ext2_t;

/* Aliases of the same partition must share the failed-write latch. */
static ext2_t *volumes;

typedef struct {
    vfs_node_t node;
    uint32_t pointers[15];
    uint32_t uid, gid;
    uint16_t mode;
} inode_t;

static vfs_node_ops_t ops;
static uint32_t u16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t u32(const uint8_t *p) { return u16(p) | u16(p+2) << 16; }

static int block(ext2_t *fs, uint32_t n) {
    return n && n < fs->blocks &&
        partition_read(fs->part, (uint64_t)n * (fs->size / 512), fs->size / 512, fs->buf);
}

static int bit(const uint8_t *map, uint32_t i) {
    return (map[i/8] >> (i%8)) & 1;
}

static int power_of(uint32_t n, unsigned base) {
    while (n > 1 && !(n % base)) n /= base;
    return n == 1;
}

static int usable(ext2_t *fs, uint32_t n) {
    if (!n || n >= fs->blocks) return 0;
    group_t *g = &fs->group[(n-fs->first)/fs->bpg];
    return n >= g->first_data && n != g->bitmap && n != g->imap &&
           (n < g->table || n-g->table >= fs->table_blocks);
}

static int allocated(ext2_t *fs, uint32_t n) {
    return usable(fs, n) && block(fs, fs->group[(n-fs->first)/fs->bpg].bitmap) &&
           bit(fs->buf, (n-fs->first)%fs->bpg);
}

/* Restrict metadata to its own group. Sparse superblocks also reserve
 * space for backup descriptors and online-resize descriptor blocks. */
static int check_groups(ext2_t *fs, const uint8_t *sb) {
    uint64_t free_b = 0, free_i = 0;
    uint32_t slots = fs->size/32;
    uint32_t prefix = 1 + (fs->groups+slots-1)/slots + u16(sb+206);
    for (uint32_t i = 0; i < fs->groups; ++i) {
        if (!block(fs, fs->first+1+i/slots)) return 0;
        const uint8_t *d = fs->buf + i%slots*32;
        group_t *g = &fs->group[i];
        uint32_t start = fs->first+i*fs->bpg;
        g->end = start + (fs->blocks-start < fs->bpg ? fs->blocks-start : fs->bpg);
        g->first_data = start;
        if (!(fs->ro_features & 1) || !i || power_of(i,3) || power_of(i,5) || power_of(i,7)) {
            if (prefix >= g->end-start) return 0;
            g->first_data += prefix;
        }
        g->bitmap = u32(d);
        g->imap = u32(d+4);
        g->table = u32(d+8);
        if (g->table < g->first_data || g->table >= g->end ||
            fs->table_blocks > g->end-g->table || g->bitmap == g->imap) return 0;
        for (unsigned j = 0; j < 2; ++j) {
            uint32_t b = j ? g->imap : g->bitmap;
            if (b < g->first_data || b >= g->end ||
                (b >= g->table && b-g->table < fs->table_blocks)) return 0;
        }
        uint32_t nb = u16(d+12), ni = u16(d+14);
        if (ni > fs->per_group || u16(d+16) > fs->per_group-ni) return 0;
        free_b += nb;
        free_i += ni;
        if (!block(fs, g->bitmap)) return 0;
        for (uint32_t b = start; b < g->end; ++b)
            if (!bit(fs->buf,b-start) && (!usable(fs,b) || !nb--)) return 0;
        if (nb || !block(fs, g->imap)) return 0;
        for (uint32_t j = 0; j < fs->per_group; ++j)
            if (!bit(fs->buf,j) && ((!i && j+1 < fs->first_ino) || !ni--)) return 0;
        if (ni) return 0;
    }
    return free_b == u32(sb+12) && free_i == u32(sb+16);
}

#include "ext2_tx.h"

static int mount_ext(vfs_filesystem_t *mount, void *device) {
    PARTITION_INFO *part = device;
    for (ext2_t *fs = volumes; fs; fs = fs->next) {
        if (fs->part != part) continue;
        if (fs->failed) return 0;
        ++fs->refs;
        mount->private_data = fs;
        mount->volume_id = part;
        return 1;
    }
    uint8_t sb[1024];
    if (!part || !part->parent || part->parent->sector_size != 512 ||
        part->sector_count < 4 || !partition_read(part, 2, 2, sb) ||
        u16(sb+56) != 0xef53 || u16(sb+58) != 1 || u32(sb+24) > 2 ||
        u32(sb+72) != 0 || u32(sb+76) > 1 || (u32(sb+92) & ~0x38U) || (u32(sb+96) & ~2U) ||
        (u32(sb+100) & ~3U) || (!(u32(sb+92)&16) && u16(sb+206))) return 0;
    uint32_t size = 1024U << u32(sb+24), blocks = u32(sb+4);
    uint32_t isize = u32(sb+76) ? u16(sb+88) : 128;
    uint32_t first = u32(sb+20), bpg = u32(sb+32), ipg = u32(sb+40);
    uint32_t first_ino = u32(sb+76) ? u32(sb+84) : 11;
    if (first != (size == 1024) || blocks <= first || u32(sb+8) > blocks ||
        (uint64_t)blocks * (size/512) > part->sector_count ||
        u32(sb+28) != u32(sb+24) || u32(sb+36) != bpg ||
        !bpg || bpg > size*8 || bpg%8 || ipg < 11 || ipg > size*8 ||
        first_ino != 11 || isize < 128 || isize > size || size % isize ||
        ipg % (size/isize)) return 0;
    uint32_t groups = 1 + (blocks-first-1)/bpg;
    if ((uint64_t)groups*ipg != u32(sb)) return 0;
    ext2_t *fs = kcalloc(1, sizeof(*fs) + groups*sizeof(group_t));
    if (!fs) return 0;
    fs->part = part;
    fs->size = size;
    fs->blocks = blocks;
    fs->inodes = u32(sb);
    fs->per_group = ipg;
    fs->first = first;
    fs->bpg = bpg;
    fs->groups = groups;
    fs->table_blocks = ipg/(size/isize);
    fs->first_ino = first_ino;
    fs->features = u32(sb+96);
    fs->ro_features = u32(sb+100);
    fs->inode_size = isize;
    if (!check_groups(fs, sb)) { kfree(fs); return 0; }
    fs->next = volumes;
    fs->refs = 1;
    volumes = fs;
    mount->private_data = fs;
    mount->volume_id = part;
    return 1;
}

static int load_inode(vfs_filesystem_t *mount, uint32_t num, inode_t *out) {
    ext2_t *fs = mount->private_data;
    if ((num < fs->first_ino && num != 2) || num > fs->inodes) return 0;
    uint32_t group = (num - 1) / fs->per_group;
    if (!block(fs, fs->group[group].imap) || !bit(fs->buf, (num-1)%fs->per_group)) return 0;
    uint32_t table = fs->group[group].table;
    uint64_t off = (uint64_t)((num-1) % fs->per_group) * fs->inode_size;
    if (!table || table + off / fs->size >= fs->blocks ||
        !block(fs, table + off / fs->size)) return 0;
    const uint8_t *raw = fs->buf + off % fs->size;
    uint32_t type = u16(raw) & 0xf000;
    if (!u16(raw+26) || u32(raw+20) || (type != 0x4000 && type != 0x8000 && type != 0xa000) ||
        (type == 0xa000 && (!u32(raw+4) || u32(raw+4) >= VFS_PATH_MAX)) ||
        (type == 0x4000 && (!u32(raw+4) || u32(raw+4)%fs->size)) ||
        (type == 0x8000 && u32(raw+108) && !(fs->ro_features & 2))) return 0;
    *out = (inode_t){.mode = u16(raw) & 07777,
                     .uid=u16(raw+2) | (u16(raw+120)<<16),
                     .gid=u16(raw+24) | (u16(raw+122)<<16)};
    out->node.fs = mount;
    out->node.ops = &ops;
    out->node.inode = num;
    out->node.size = u32(raw+4);
    if (type == 0x8000) out->node.size |= (uint64_t)u32(raw+108) << 32;
    out->node.refcount = 1;
    out->node.type = type == 0x4000 ? VFS_TYPE_DIR :
                     type == 0xa000 ? VFS_TYPE_SYMLINK : VFS_TYPE_FILE;
    for (unsigned i = 0; i < 15; ++i) out->pointers[i] = u32(raw + 40 + i * 4);
    uint64_t count = fs->size/4;
    return out->node.size <= (12 + count + count*count + count*count*count)*fs->size;
}

/* path[0] indexes i_block; the remaining entries index pointer blocks. */
static unsigned block_path(ext2_t *fs, uint64_t index, uint32_t path[4]) {
    if (index < 12) { path[0] = index; return 1; }
    index -= 12;
    uint64_t count = fs->size/4, span = count;
    for (unsigned level = 1; level <= 3; ++level, span *= count) {
        if (index >= span) { index -= span; continue; }
        path[0] = 11 + level;
        for (unsigned i = level; i; --i) {
            path[i] = index % count;
            index /= count;
        }
        return level + 1;
    }
    return 0;
}

static int data_block(vfs_node_t *n, uint64_t index) {
    ext2_t *fs = n->fs->private_data;
    inode_t *file = (inode_t *)n;
    uint32_t path[4], seen[4];
    unsigned depth = block_path(fs,index,path);
    if (!depth) return 0;
    uint32_t id = file->pointers[path[0]];
    for (unsigned i = 0; id && i < depth; ++i) {
        for (unsigned j = 0; j < i; ++j) if (seen[j] == id) return 0;
        seen[i] = id;
        if (!allocated(fs,id) || !block(fs,id)) return 0;
        if (i+1 == depth) return 1;
        id = u32(fs->buf + path[i+1]*4);
    }
    if (n->type == VFS_TYPE_DIR) return 0;
    for (unsigned i = 0; i < fs->size; ++i) fs->buf[i] = 0;
    return 1;
}

/* A different open description may have changed this inode. */
static int refresh(vfs_node_t *n) {
    inode_t current;
    if (!load_inode(n->fs,n->inode,&current) || current.node.type != n->type) return 0;
    inode_t *item = (inode_t *)n;
    n->size = current.node.size;
    item->mode = current.mode;
    item->uid = current.uid;
    item->gid = current.gid;
    for (unsigned i = 0; i < 15; ++i) item->pointers[i] = current.pointers[i];
    return 1;
}

static int64_t read_file(vfs_node_t *n, void *buf, uint64_t off, uint64_t len) {
    if (!refresh(n)) return -1;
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

typedef struct {
    uint32_t offset, split;
    unsigned length;
} slot_t;

/* For insertion remember the first gap, but continue to check for duplicate
 * names (including unsupported file types) and malformed records. */
static int scan(vfs_node_t *dir, const char *name, uint32_t index, vfs_dirent_t *out,
                slot_t *slot) {
    if (!refresh(dir)) return -1;
    ext2_t *fs = dir->fs->private_data;
    if (slot) {
        *slot = (slot_t){.offset=dir->size};
        while (name[slot->length]) ++slot->length;
    }
    for (uint32_t off = 0; off < dir->size;) {
        if (!data_block(dir, off / fs->size)) return -1;
        for (unsigned pos = 0; pos < fs->size && off < dir->size;) {
            const uint8_t *r = fs->buf + pos;
            if (fs->size-pos < 8 || dir->size-off < 8) return -1;
            uint32_t id = u32(r), rec = u16(r+4), len = r[6];
            if (rec < 8+len || rec % 4 || rec > fs->size-pos || rec > dir->size-off ||
                id > fs->inodes || (id && (!len || r[7] > ((fs->features&2) ? 7 : 0)))) return -1;
            if (id) for (unsigned j = 0; j < len; ++j)
                if (!r[8+j] || r[8+j] == '/') return -1;
            unsigned used = id ? (11+len)&~3U : 0;
            if (slot && slot->offset == dir->size && rec >= used+8+slot->length) {
                slot->offset = off;
                slot->split = used;
            }
            pos += rec;
            off += rec;
            if (!id || !len || (len == 1 && r[8] == '.') ||
                (len == 2 && r[8] == '.' && r[9] == '.')) continue;
            if (!slot && out && r[7] > 2 && r[7] != 7) continue;
            unsigned j = 0;
            while (j < len && r[8+j] && r[8+j] != '/' &&
                   (!name || (uint8_t)name[j] == r[8+j])) ++j;
            if (j != len || (name && name[j]) || index--) continue;
            if (slot) { slot->offset = off-rec; return 1; }
            if (!out) return 1;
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
    return scan(dir, NULL, i, out, NULL);
}
static vfs_node_t *get(vfs_filesystem_t *fs, const char *name, uint32_t id) {
    inode_t *item = kmalloc(sizeof(*item));
    if (!item || !load_inode(fs, id, item)) { kfree(item); return NULL; }
    for (unsigned i = 0; (item->node.name[i] = name[i]); ++i) {}
    return &item->node;
}
static vfs_node_t *lookup(vfs_node_t *dir, const char *name) {
    vfs_dirent_t entry;
    return scan(dir, name, 0, &entry, NULL) == 1 ? get(dir->fs, name, entry.inode) : NULL;
}

static uint8_t *edit_data(transaction_t *tx, uint8_t *raw, uint64_t index) {
    ext2_t *fs = tx->fs;
    uint32_t path[4], seen[4];
    unsigned depth = block_path(fs,index,path);
    uint8_t *p = raw+40;
    if (!depth) return NULL;
    for (unsigned i = 0; i < depth; ++i) {
        uint8_t *entry = p + path[i]*4;
        uint32_t id = u32(entry);
        if (!id) {
            if (u32(raw+28) > UINT32_MAX-fs->size/512 || !(id = alloc_block(tx))) return NULL;
            put32(entry,id);
            put32(raw+28,u32(raw+28)+fs->size/512);
        } else {
            if (!usable(fs,id)) return NULL;
            group_t *g = &fs->group[(id-fs->first)/fs->bpg];
            uint8_t *map = edit(tx,g->bitmap);
            if (!map || !bit(map,(id-fs->first)%fs->bpg)) return NULL;
        }
        for (unsigned j = 0; j < i; ++j) if (seen[j] == id) return NULL;
        seen[i] = id;
        if (!(p = edit(tx,id))) return NULL;
    }
    return p;
}

static void record(ext2_t *fs, uint8_t *r, uint32_t ino, unsigned len,
                   unsigned type, const char *name) {
    put32(r,ino);
    put16(r+4,len);
    unsigned n = 0;
    while (name[n]) { r[8+n] = name[n]; ++n; }
    r[6] = n;
    r[7] = (fs->features & 2) ? type : 0;
}

/* Indexed directories, ACLs and special inode flags require independent
 * update logic. Keep them readable without silently dropping metadata. */
static int mutable_inode(const uint8_t *raw) {
    return raw && !u32(raw+32) && !u32(raw+104);
}

static int insert(transaction_t *tx, uint8_t *parent, slot_t slot, const char *name,
                  uint32_t ino, unsigned type) {
    ext2_t *fs = tx->fs;
    uint32_t size = u32(parent+4);
    uint8_t *p = edit_data(tx,parent,slot.offset/fs->size);
    if (!p) return 0;
    p += slot.offset%fs->size;
    unsigned len = u16(p+4);
    if (slot.offset == size) {
        if (size > UINT32_MAX-fs->size) return 0;
        put32(parent+4,size+fs->size);
        len = fs->size;
    } else if (slot.split) {
        put16(p+4,slot.split);
        p += slot.split;
        len -= slot.split;
    }
    if (len < 8+slot.length || len > fs->size-slot.offset%fs->size-slot.split) return 0;
    record(fs,p,ino,len,type,name);
    return 1;
}

static int make_entry(vfs_node_t *dir, const char *name, uint32_t mode, int directory) {
    slot_t slot;
    transaction_t tx;
    ext2_t *fs = dir->fs->private_data;
    if (scan(dir,name,0,NULL,&slot) != 0 || !begin_tx(&tx,fs)) return 0;
    uint8_t *parent = edit_inode(&tx,dir->inode);
    uint32_t ino = alloc_inode(&tx,(mode & 0777) | (directory ? 0040000 : 0100000));
    int ok = mutable_inode(parent) && ino;
    if (ok && directory) {
        uint8_t *child = edit_inode(&tx,ino);
        uint8_t *p = edit_data(&tx,child,0);
        ok = p && u16(parent+26) < 65535;
        if (ok) {
            record(fs,p,ino,12,2,".");
            record(fs,p+12,dir->inode,fs->size-12,2,"..");
            put32(child+4,fs->size);
            put16(parent+26,u16(parent+26)+1);
        }
    }
    return end_tx(&tx,ok && insert(&tx,parent,slot,name,ino,directory ? 2 : 1));
}

static int create_node(vfs_node_t *dir, const char *name, uint32_t mode) {
    return make_entry(dir,name,mode,0);
}
static int mkdir_node(vfs_node_t *dir, const char *name, uint32_t mode) {
    return make_entry(dir,name,mode,1);
}

static int link_node(vfs_node_t *dir, const char *name, vfs_node_t *file, const char *target) {
    transaction_t tx;
    slot_t slot;
    if (scan(dir,name,0,NULL,&slot) != 0 || !begin_tx(&tx,dir->fs->private_data)) return 0;
    uint8_t *parent = edit_inode(&tx,dir->inode);
    if (!mutable_inode(parent)) return end_tx(&tx,0);
    if (file) {
        uint8_t *raw = edit_inode(&tx,file->inode);
        if (!mutable_inode(raw) || u16(raw+26) >= 32000) return end_tx(&tx,0);
        put16(raw+26,u16(raw+26)+1);
        return end_tx(&tx,insert(&tx,parent,slot,name,file->inode,1));
    }
    uint32_t ino = alloc_inode(&tx,0120777);
    if (!ino) return end_tx(&tx,0);
    uint8_t *raw = edit_inode(&tx,ino);
    unsigned len = 0;
    while (target[len]) ++len;
    put32(raw+4,len);
    uint8_t *p = len < 60 ? raw+40 : edit_data(&tx,raw,0);
    if (!p) return end_tx(&tx,0);
    for (unsigned i = 0; i < len; ++i) p[i] = target[i];
    return end_tx(&tx,insert(&tx,parent,slot,name,ino,7));
}

static int read_link(vfs_node_t *node, char *out) {
    if (!refresh(node) || node->type != VFS_TYPE_SYMLINK) return 0;
    ext2_t *fs = node->fs->private_data;
    if (node->size < 60) {
        /* load_inode left the containing inode block in the scratch buffer. */
        unsigned pos = ((node->inode-1)%fs->per_group)*fs->inode_size%fs->size;
        if (u32(fs->buf+pos+28)) return 0;
        for (unsigned i = 0; i < node->size; ++i) out[i] = fs->buf[pos+40+i];
    } else if (read_file(node,out,0,node->size) != (int64_t)node->size) return 0;
    for (unsigned i = 0; i < node->size; ++i) if (!out[i]) return 0;
    out[node->size] = 0;
    return 1;
}
/* At most three pointer blocks are live on this walk. Keep their buffers
 * off the kernel stack and avoid staging unmodified file contents. */
static int drop_tree(transaction_t *tx, uint32_t id, unsigned level, uint32_t *left) {
    ext2_t *fs = tx->fs;
    if (!id) return 1;
    if (*left < fs->size/512 || !free_block(tx,id)) return 0;
    *left -= fs->size/512;
    if (!level) return 1;
    uint8_t *p = kmalloc(fs->size);
    if (!p) return 0;
    int ok = partition_read(fs->part,(uint64_t)id*(fs->size/512),fs->size/512,p);
    for (unsigned i = 0; ok && i < fs->size; i += 4)
        ok = drop_tree(tx,u32(p+i),level-1,left);
    kfree(p);
    return ok;
}

static int truncate_inode(transaction_t *tx, uint8_t *raw) {
    uint32_t left = u32(raw+28);
    if ((u16(raw)&0xf000) == 0xa000 && u32(raw+4) < 60) return !left;
    for (unsigned i = 0; i < 15; ++i) {
        uint8_t *entry = raw+40+i*4;
        if (!drop_tree(tx,u32(entry),i < 12 ? 0 : i-11,&left)) return 0;
        put32(entry,0);
    }
    if (left) return 0;
    put32(raw+28,0);
    put32(raw+4,0);
    put32(raw+108,0);
    return 1;
}

static uint8_t *find_record(transaction_t *tx, uint8_t *parent, slot_t slot) {
    uint8_t *p = edit_data(tx,parent,slot.offset/tx->fs->size);
    return p ? p+slot.offset%tx->fs->size : NULL;
}

static void erase_record(uint8_t *p) {
    put32(p,0);
    put16(p+6,0);
}

static int sticky(vfs_node_t *dir, inode_t *item) {
    inode_t *parent = (inode_t *)dir;
    return (parent->mode & 01000) && vfs_id(0) && vfs_id(0) != parent->uid && vfs_id(0) != item->uid;
}
static int remove_node(vfs_node_t *parent, const char *name, int directory) {
    slot_t slot;
    transaction_t tx;
    if (scan(parent,name,0,NULL,&slot) != 1 || !begin_tx(&tx,parent->fs->private_data))
        return 0;
    uint8_t *dir = edit_inode(&tx,parent->inode);
    uint8_t *r = mutable_inode(dir) ? find_record(&tx,dir,slot) : NULL;
    uint32_t ino = r ? u32(r) : 0;
    inode_t child;
    if (ino < tx.fs->first_ino || !load_inode(parent->fs,ino,&child) ||
        sticky(parent,&child) || (child.node.type == VFS_TYPE_DIR) != directory) return end_tx(&tx,0);
    uint8_t *raw = edit_inode(&tx,ino);
    if (!mutable_inode(raw)) return end_tx(&tx,0);
    unsigned links = u16(raw+26);
    if (directory) {
        if (links != 2 || u16(dir+26) < 3 || scan(&child.node,NULL,0,NULL,NULL) != 0)
            return end_tx(&tx,0);
        put16(dir+26,u16(dir+26)-1);
        links = 1;
    }
    erase_record(r);
    put16(raw+26,--links);
    return end_tx(&tx,links || (!vfs_inode_busy(parent->fs,ino) &&
                   truncate_inode(&tx,raw) && free_inode(&tx,ino)));
}

static int unlink_node(vfs_node_t *dir, const char *name) {
    return remove_node(dir,name,0);
}
static int rmdir_node(vfs_node_t *dir, const char *name) {
    return remove_node(dir,name,1);
}

static int move_node(vfs_node_t *src, const char *name, vfs_node_t *dst, const char *dest) {
    slot_t source, target;
    transaction_t tx;
    if (scan(src,name,0,NULL,&source) != 1 || scan(dst,dest,0,NULL,&target) != 0 ||
        !begin_tx(&tx,src->fs->private_data)) return 0;
    uint8_t *a = edit_inode(&tx,src->inode), *b = edit_inode(&tx,dst->inode);
    if (!mutable_inode(a) || !mutable_inode(b)) return end_tx(&tx,0);
    uint8_t *r = find_record(&tx,a,source);
    uint32_t ino = r ? u32(r) : 0;
    inode_t item;
    if (ino < tx.fs->first_ino || !load_inode(src->fs,ino,&item) ||
        sticky(src,&item) || !mutable_inode(edit_inode(&tx,ino))) return end_tx(&tx,0);
    int dir = item.node.type == VFS_TYPE_DIR;
    if (dir && src->inode != dst->inode) return end_tx(&tx,0);
    unsigned type = dir ? 2 : item.node.type == VFS_TYPE_SYMLINK ? 7 : 1;
    if (!insert(&tx,b,target,dest,ino,type)) return end_tx(&tx,0);
    erase_record(r);
    return end_tx(&tx,1);
}

static int update_file(vfs_node_t *n, const uint8_t *data, uint64_t off, uint64_t len,
                       int truncate) {
    ext2_t *fs = n->fs->private_data;
    transaction_t tx;
    if (n->type != VFS_TYPE_FILE || off > INT64_MAX || len > INT64_MAX-off ||
        (off+len > INT32_MAX && !(fs->ro_features & 2)) ||
        !refresh(n) || !begin_tx(&tx,fs)) return 0;
    uint8_t *raw = edit_inode(&tx,n->inode);
    int ok = mutable_inode(raw) && (!truncate || truncate_inode(&tx,raw));
    uint64_t old = truncate ? 0 : n->size;
    if (ok && off > old && old%fs->size) {
        /* Don't expose old tail bytes when extending a partial last block. */
        uint8_t *p = edit_data(&tx,raw,old/fs->size);
        ok = p != NULL;
        if (ok) for (unsigned i = old%fs->size; i < fs->size; ++i) p[i] = 0;
    }
    while (ok && len) {
        uint8_t *p = edit_data(&tx,raw,off/fs->size);
        if (!p) { ok = 0; break; }
        unsigned pos = off%fs->size;
        while (pos < fs->size && len) {
            p[pos++] = *data++;
            ++off;
            --len;
        }
    }
    if (ok && off > old) {
        put32(raw+4,off);
        put32(raw+108,off>>32);
    }
    return end_tx(&tx,ok);
}

static int64_t write_file(vfs_node_t *n, const void *buf, uint64_t off, uint64_t len) {
    return update_file(n,buf,off,len,0) ? (int64_t)len : -1;
}
static int replace_file(vfs_node_t *n, const void *buf, uint32_t len) {
    return update_file(n,buf,0,len,1);
}
static int open_node(vfs_node_t *node, uint32_t flags) {
    ext2_t *fs = node->fs->private_data;
    if (flags & VFS_O_RDONLY) return 1;
    if (fs->failed || (fs->part->parent->flags & BLOCK_FLAG_READ_ONLY)) return 0;
    return !(flags & VFS_O_TRUNC) || replace_file(node,NULL,0);
}
static int stat_node(vfs_node_t *n, vfs_stat_t *out) {
    if (!refresh(n)) return 0;
    inode_t *item = (inode_t *)n;
    *out = (vfs_stat_t){.size=n->size, .type=n->type, .inode=n->inode, .mode=item->mode,
                        .uid=item->uid, .gid=item->gid};
    return 1;
}
static int change_attributes(vfs_node_t *n, uint32_t uid, uint32_t gid, uint32_t mode) {
    transaction_t tx;
    if (!begin_tx(&tx,n->fs->private_data)) return 0;
    uint8_t *raw = edit_inode(&tx,n->inode);
    if (!mutable_inode(raw)) return end_tx(&tx,0);
    if (mode == UINT32_MAX) {
        set_owner(raw,uid,gid);
        put16(raw,u16(raw) & ~06000U);
    } else put16(raw,(u16(raw) & ~06777U) | mode);
    return end_tx(&tx,1);
}
static int change_owner(vfs_node_t *n, uint32_t uid, uint32_t gid) {
    return change_attributes(n,uid,gid,UINT32_MAX);
}
static int change_mode(vfs_node_t *n, uint32_t mode) {
    return change_attributes(n,0,0,mode);
}
static void release(vfs_node_t *n) { kfree(n); }
static vfs_node_ops_t ops = {.finddir=lookup, .open=open_node, .stat=stat_node,
                              .create=create_node, .mkdir=mkdir_node,
                              .chmod=change_mode, .chown=change_owner,
                              .unlink=unlink_node, .rmdir=rmdir_node, .move=move_node,
                              .link=link_node, .readlink=read_link,
                              .write=write_file, .replace=replace_file,
                              .read=read_file, .readdir=list, .release=release};
static vfs_node_t *root(vfs_filesystem_t *fs) { return get(fs, "/", 2); }
static int unmount(vfs_filesystem_t *fs) {
    kfree(fs->root);
    ext2_t *volume = fs->private_data;
    if (!--volume->refs) {
        ext2_t **p = &volumes;
        while (*p != volume) p = &(*p)->next;
        *p = volume->next;
        kfree(volume);
    }
    return 1;
}
static int sync_volume(vfs_filesystem_t *fs) {
    ext2_t *v = fs->private_data;
    return !v->failed && block_flush(v->part->parent);
}
void ext2_init(void) {
    static vfs_fs_ops_t fs = {.mount=mount_ext, .get_root=root, .umount=unmount,
                              .permissions=1, .sync=sync_volume};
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
