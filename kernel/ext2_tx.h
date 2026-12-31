/* Private to ext2.c. The storage mutex serializes entire operations.
 * Stage both versions of every modified block before starting disk I/O. */
typedef struct change_block {
    struct change_block *next;
    uint32_t id;
    uint8_t bytes[]; /* updated, original */
} change_block_t;

typedef struct {
    ext2_t *fs;
    change_block_t *head;
    uint8_t *sb;
} transaction_t;

static inline void put16(uint8_t *p, uint32_t v) {
    p[0] = v;
    p[1] = v >> 8;
}

static inline void put32(uint8_t *p, uint32_t v) {
    put16(p,v);
    put16(p+2,v>>16);
}

static inline uint8_t *edit(transaction_t *tx, uint32_t id) {
    ext2_t *fs = tx->fs;
    if (id >= fs->blocks) return NULL;
    for (change_block_t *p = tx->head; p; p = p->next)
        if (p->id == id) return p->bytes;
    change_block_t *p = kmalloc(sizeof(*p) + 2*fs->size);
    uint32_t sectors = fs->size/512;
    if (!p || !partition_read(fs->part, (uint64_t)id*sectors, sectors, p->bytes)) {
        kfree(p);
        return NULL;
    }
    for (unsigned i = 0; i < fs->size; ++i) p->bytes[fs->size+i] = p->bytes[i];
    p->id = id;
    p->next = tx->head;
    tx->head = p;
    return p->bytes;
}

static inline int begin_tx(transaction_t *tx, ext2_t *fs) {
    *tx = (transaction_t){.fs=fs};
    if (fs->failed || (fs->part->parent->flags & BLOCK_FLAG_READ_ONLY)) return 0;
    uint8_t *p = edit(tx,fs->first);
    if (!p) return 0;
    tx->sb = p + 1024%fs->size;
    if (u16(tx->sb+58) != 1) {
        kfree(tx->head);
        tx->head = NULL;
        return 0;
    }
    return 1;
}

static inline int write_back(ext2_t *fs, change_block_t *p, int original) {
    uint32_t sectors = fs->size/512;
    return partition_write(fs->part, (uint64_t)p->id*sectors, sectors,
                           p->bytes + (original ? fs->size : 0));
}

static inline int write_state(transaction_t *tx, int original, int clean) {
    ext2_t *fs = tx->fs;
    uint8_t *sb = tx->sb + (original ? fs->size : 0);
    put16(sb+58,clean);
    return partition_write(fs->part,2,2,sb) && block_flush(fs->part->parent);
}

/* Dirty must reach stable storage before any data changes. If a rollback
 * itself fails, stop writes and leave the volume for offline checking. */
static inline int commit_tx(transaction_t *tx) {
    ext2_t *fs = tx->fs;
    change_block_t *stop = tx->head;
    if (write_state(tx,1,0)) {
        while (stop && stop->id != fs->first) {
            change_block_t *p = stop;
            stop = stop->next;
            if (!write_back(fs,p,0)) goto undo;
        }
        if (block_flush(fs->part->parent) && write_state(tx,0,1)) return 1;
    }
undo:
    if (!write_state(tx,1,0)) {
        fs->failed = 1;
        return 0;
    }
    for (change_block_t *p = tx->head; p != stop; p = p->next)
        if (!write_back(fs,p,1)) fs->failed = 1;
    if (!block_flush(fs->part->parent) || fs->failed || !write_state(tx,1,1))
        fs->failed = 1;
    return 0;
}

static inline int end_tx(transaction_t *tx, int ok) {
    ok = ok && commit_tx(tx);
    while (tx->head) {
        change_block_t *p = tx->head;
        tx->head = p->next;
        kfree(p);
    }
    return ok;
}

static inline uint8_t *descriptor(transaction_t *tx, uint32_t i) {
    uint32_t slots = tx->fs->size/32;
    uint8_t *p = edit(tx,tx->fs->first+1+i/slots);
    return p ? p + i%slots*32 : NULL;
}

static inline uint32_t alloc_block(transaction_t *tx) {
    ext2_t *fs = tx->fs;
    if (u32(tx->sb+12) <= (vfs_id(0) ? u32(tx->sb+8) : 0)) return 0;
    for (uint32_t i = 0; i < fs->groups; ++i) {
        uint8_t *d = descriptor(tx,i);
        if (!d) return 0;
        if (!u16(d+12)) continue;
        group_t *g = &fs->group[i];
        uint8_t *map = edit(tx,g->bitmap);
        if (!map) return 0;
        for (uint32_t b = g->first_data; b < g->end; ++b) {
            uint32_t j = (b-fs->first)%fs->bpg;
            if (bit(map,j)) continue;
            if (!usable(fs,b)) return 0;
            uint8_t *data = edit(tx,b);
            if (!data) return 0;
            for (unsigned k = 0; k < fs->size; ++k) data[k] = 0;
            map[j/8] |= 1U << (j%8);
            put16(d+12,u16(d+12)-1);
            put32(tx->sb+12,u32(tx->sb+12)-1);
            return b;
        }
        return 0;
    }
    return 0;
}

static inline int free_block(transaction_t *tx, uint32_t b) {
    ext2_t *fs = tx->fs;
    if (!usable(fs,b)) return 0;
    uint32_t i = (b-fs->first)/fs->bpg, j = (b-fs->first)%fs->bpg;
    uint8_t *d = descriptor(tx,i), *map = edit(tx,fs->group[i].bitmap);
    if (!d || !map || !bit(map,j)) return 0;
    map[j/8] &= ~(1U << (j%8));
    put16(d+12,u16(d+12)+1);
    put32(tx->sb+12,u32(tx->sb+12)+1);
    return 1;
}

static inline uint8_t *edit_inode(transaction_t *tx, uint32_t num) {
    ext2_t *fs = tx->fs;
    if (!num || num > fs->inodes) return NULL;
    uint32_t pos = ((num-1)%fs->per_group)*fs->inode_size;
    group_t *g = &fs->group[(num-1)/fs->per_group];
    uint8_t *raw = edit(tx,g->table+pos/fs->size);
    return raw ? raw+pos%fs->size : NULL;
}

static inline void set_owner(uint8_t *raw, uint32_t uid, uint32_t gid) {
    put16(raw+2,uid);
    put16(raw+24,gid);
    put16(raw+120,uid>>16);
    put16(raw+122,gid>>16);
}

static inline uint32_t alloc_inode(transaction_t *tx, uint16_t mode) {
    ext2_t *fs = tx->fs;
    if (!u32(tx->sb+16)) return 0;
    for (uint32_t i = 0; i < fs->groups; ++i) {
        uint8_t *d = descriptor(tx,i);
        if (!d) return 0;
        if (!u16(d+14)) continue;
        uint8_t *map = edit(tx,fs->group[i].imap);
        if (!map) return 0;
        for (uint32_t j = 0; j < fs->per_group; ++j) {
            uint32_t num = i*fs->per_group+j+1;
            if (num < fs->first_ino || bit(map,j)) continue;
            uint8_t *raw = edit_inode(tx,num);
            if (!raw) return 0;
            for (unsigned k = 0; k < fs->inode_size; ++k) raw[k] = 0;
            int dir = (mode & 0xf000) == 0x4000;
            put16(raw,mode);
            set_owner(raw,vfs_id(0),vfs_id(1));
            put16(raw+26,dir ? 2 : 1);
            map[j/8] |= 1U << (j%8);
            put16(d+14,u16(d+14)-1);
            put32(tx->sb+16,u32(tx->sb+16)-1);
            if (dir) put16(d+16,u16(d+16)+1);
            return num;
        }
        return 0;
    }
    return 0;
}

static inline int free_inode(transaction_t *tx, uint32_t num) {
    ext2_t *fs = tx->fs;
    if (num < fs->first_ino || num > fs->inodes) return 0;
    uint32_t i = (num-1)/fs->per_group, j = (num-1)%fs->per_group;
    uint8_t *d = descriptor(tx,i), *map = edit(tx,fs->group[i].imap);
    uint8_t *raw = edit_inode(tx,num);
    if (!d || !map || !raw || !bit(map,j) || u16(raw+26) ||
        u32(raw+28) || u32(raw+104)) return 0;
    if ((u16(raw) & 0xf000) == 0x4000) {
        if (!u16(d+16)) return 0;
        put16(d+16,u16(d+16)-1);
    }
    for (unsigned k = 0; k < fs->inode_size; ++k) raw[k] = 0;
    map[j/8] &= ~(1U << (j%8));
    put16(d+14,u16(d+14)+1);
    put32(tx->sb+16,u32(tx->sb+16)+1);
    return 1;
}
