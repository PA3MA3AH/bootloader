/* Exercise disposable mke2fs fixtures in memory; export successful changes
 * for an independent, read-only e2fsck pass. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/ext2.c"

static BLOCK_DEVICE dev = {.present=1, .sector_size=512};
static PARTITION_INFO part = {.present=1, .parent=&dev, .name="sd0p1", .type=0x83};
static unsigned char *image;
static int live, reads, fail_read;
static int writes, fail_write, allocations, fail_alloc, persistent;
void *kmalloc(size_t n) {
    if (++allocations == fail_alloc) return NULL;
    void *p = malloc(n);
    if (p) ++live;
    return p;
}
void *kcalloc(size_t n, size_t s) {
    void *p = kmalloc(n*s);
    return p ? memset(p,0,n*s) : NULL;
}
void kfree(void *p) { if (p) --live; free(p); }
uint32_t partition_get_count(void) { return 1; }
PARTITION_INFO *partition_get(uint32_t n) { return n ? NULL : &part; }
int partition_read(PARTITION_INFO *p, uint64_t lba, uint32_t count, void *out) {
    assert(p == &part && count && count <= 8 && lba <= p->sector_count - count);
    if (++reads == fail_read) return 0;
    memcpy(out, image + lba*512, count*512);
    return 1;
}

int block_flush(BLOCK_DEVICE *d) {
    assert(d == &dev);
    return ++writes != fail_write;
}

int partition_write(PARTITION_INFO *p, uint64_t lba, uint32_t count, const void *buf) {
    assert(p == &part && count && count <= 8 && lba <= p->sector_count - count);
    int ok = ++writes != fail_write && (!persistent || writes < persistent);
    memcpy(image + lba*512, buf, count*(ok ? 512 : 256));
    return ok;
}

static int fd_fault;
static int do_mkdir(void) { return vfs_mkdir("/vol/fault",0755); }
static int do_rename(void) { return vfs_rename("/vol/sub/pattern","/vol/another"); }
static int do_unlink(void) { return vfs_unlink("/vol/sparse"); }
static int do_replace(void) { return vfs_replace(fd_fault,"changed",7); }
static int do_link(void) { return vfs_symlink("sub/pattern","/vol/soft"); }
static void check_faults(int (*op)(void), int *totals) {
    size_t bytes = part.sector_count*512;
    unsigned char *before = malloc(bytes);
    assert(before);
    memcpy(before,image,bytes);
    int baseline = live;
    reads = writes = allocations = 0;
    assert(op() && live == baseline);
    int points[] = {reads,writes,allocations};
    int *fail[] = {&fail_read,&fail_write,&fail_alloc};
    memcpy(image,before,bytes);
    for (unsigned kind = 0; kind < 3; ++kind) {
        assert(points[kind] > 0);
        totals[kind] += points[kind];
        for (int i = 1; i <= points[kind]; ++i) {
            reads = writes = allocations = 0;
            *fail[kind] = i;
            assert(!op() && live == baseline && !memcmp(image,before,bytes));
        }
        *fail[kind] = 0;
    }
    free(before);
}

static void check_blocks(ext2_t *fs) {
    transaction_t tx;
    unsigned long bytes = part.sector_count*512;
    unsigned char *before = malloc(bytes);
    assert(before);
    memcpy(before,image,bytes);
    writes = 0;
    assert(begin_tx(&tx,fs));
    uint32_t b = alloc_block(&tx);
    assert(b && end_tx(&tx,1) && allocated(fs,b));
    int points = writes;
    assert(begin_tx(&tx,fs) && free_block(&tx,b) && !free_block(&tx,b));
    assert(!free_block(&tx,fs->group[0].bitmap) && end_tx(&tx,1));
    assert(!allocated(fs,b));
    memcpy(image,before,bytes);
    for (fail_write = 1; fail_write <= points; ++fail_write) {
        writes = 0;
        assert(begin_tx(&tx,fs) && alloc_block(&tx) == b && !end_tx(&tx,1));
        assert(!fs->failed && !memcmp(before,image,bytes));
    }
    fail_write = 0;
    assert(begin_tx(&tx,fs));
    uint32_t a = alloc_inode(&tx,0100644), dir = alloc_inode(&tx,0040755);
    assert(a >= fs->first_ino && dir > a && !free_inode(&tx,2) && !free_inode(&tx,a));
    assert(u16(edit_inode(&tx,dir)+26) == 2);
    put16(edit_inode(&tx,a)+26,0);
    put16(edit_inode(&tx,dir)+26,0);
    assert(free_inode(&tx,a) && !free_inode(&tx,a) && free_inode(&tx,dir));
    assert(end_tx(&tx,1) && !memcmp(before,image,bytes));
    assert(begin_tx(&tx,fs));
    put32(tx.sb+12,0);
    put32(tx.sb+16,0);
    assert(!alloc_block(&tx) && !alloc_inode(&tx,0100644));
    assert(!end_tx(&tx,0) && !memcmp(before,image,bytes));
    if (fs->groups > 1) {
        assert(begin_tx(&tx,fs));
        uint8_t *d = descriptor(&tx,0);
        assert(d);
        put16(d+12,0);
        put16(d+14,0);
        assert(alloc_block(&tx) >= fs->group[1].first_data);
        assert(alloc_inode(&tx,0100644) > fs->per_group);
        assert(!end_tx(&tx,0) && !memcmp(before,image,bytes));
    }
    free(before);
}

static void check_pointers(ext2_t *fs) {
    int fd = vfs_open("/vol/sub/pattern",VFS_O_RDWR);
    vfs_stat_t st;
    assert(fd >= 0 && vfs_fstat(fd,&st));
    uint32_t i = st.inode-1;
    group_t *g = &fs->group[i/fs->per_group];
    uint8_t *ptr = image + g->table*fs->size + (i%fs->per_group)*fs->inode_size + 40;
    uint32_t saved = u32(ptr);
    uint32_t bad[] = {fs->blocks,g->bitmap,g->imap,g->table,fs->first+1};
    for (unsigned j = 0; j < sizeof(bad)/sizeof(*bad); ++j) {
        put32(ptr,bad[j]);
        unsigned char c;
        writes = 0;
        assert(vfs_read(fd,&c,1) < 0 && vfs_write(fd,"x",1) < 0 && !writes);
    }
    put32(ptr,saved);
    assert(vfs_close(fd));
}

static uint32_t ids(int group) { return group ? 87654 : 98765; }
static int member(uint32_t gid) { return gid == 0; }
static void check_access(void) {
    assert(vfs_mkdir("/vol/private",0700) && vfs_create("/vol/private/key",0644));
    assert(vfs_mkdir("/vol/shared",0777) && vfs_create("/vol/shared/group",0640));
    assert(vfs_symlink("../private/key","/vol/shared/ref"));
    vfs_set_credentials(ids);
    vfs_stat_t st;
    assert(!vfs_stat("/vol/shared/ref",&st) && !vfs_searchable("/vol/private"));
    assert(vfs_open("/vol/shared/group",VFS_O_RDONLY) < 0);
    vfs_set_group_check(member);
    int fd = vfs_open("/vol/shared/group",VFS_O_RDONLY);
    assert(fd >= 0 && vfs_close(fd) && vfs_open("/vol/shared/group",VFS_O_EXEC) < 0);
    assert(vfs_open("/vol/shared/group",VFS_O_WRONLY|VFS_O_TRUNC) < 0);
    assert(!vfs_link("/vol/shared/group","/vol/shared/not-mine"));
    assert(vfs_create("/vol/shared/user",0700) && vfs_stat("/vol/shared/user",&st));
    assert(st.uid == 98765 && st.gid == 87654);
    fd = vfs_open("/vol/shared/user",VFS_O_EXEC);
    assert(fd >= 0 && vfs_close(fd));
    vfs_set_group_check(NULL);
    vfs_set_credentials(NULL);
}

static void reject(unsigned offset, unsigned char mask) {
    image[offset] ^= mask;
    assert(!vfs_mount("ext2", "/vol", &part) && !live);
    image[offset] ^= mask;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    FILE *f = fopen(argv[1], "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    long bytes = ftell(f);
    assert(bytes > 4096);
    rewind(f);
    image = malloc(bytes);
    assert(image && fread(image, bytes, 1, f) == 1 && !fclose(f));
    part.sector_count = dev.total_sectors = bytes / 512;
    vfs_init();
    ext2_init();
    assert(vfs_umount("/sd0p1") && !live);
    reject(1024+56, 1); /* magic */
    reject(1024+58, 1); /* dirty */
    reject(1024+96, 64); /* extents */
    reject(1024+20, 1); /* first data block */
    reject(1024+12, 1); /* available block count */
    reject(1024+40, 1); /* inodes per group */
    unsigned size = 1024U << u32(image+1024+24);
    unsigned gd = size == 1024 ? 2048 : size;
    reject(gd+11, 1); /* inode table past the group */
    reject(gd+12, 1); /* bitmap vs descriptor */
    reject(u32(image+gd)*size, 1); /* metadata block marked free */
    reject(u32(image+gd+4)*size, 2); /* root inode marked free */
    if (size == 1024) reject(gd+32+11, 1); /* non-root group */
    --part.sector_count;
    assert(!vfs_mount("ext2", "/vol", &part) && !live);
    ++part.sector_count;
    reads = 0;
    assert(vfs_mount("ext2", "/vol", &part));
    int points = reads;
    vfs_node_t *node = vfs_resolve_path("/vol");
    assert(node);
    check_blocks(node->fs->private_data);
    check_pointers(node->fs->private_data);
    vfs_node_put(node);
    int fd = vfs_open("/vol/sub/pattern", VFS_O_RDONLY);
    unsigned char buf[64];
    assert(fd >= 0 && vfs_seek(fd, 16632, 0) == 16632);
    assert(vfs_read(fd, buf, sizeof(buf)) == 8 && buf[0] == 248 && buf[7] == 255);
    assert(!vfs_read(fd, buf, 1) && vfs_close(fd));
    fd = vfs_open("/vol/sparse", VFS_O_RDONLY);
    assert(fd >= 0);
    uint64_t count = size/4, start = 12;
    for (int i = 0; i < 3; ++i) {
        int64_t offset = start*size - 2;
        assert(vfs_seek(fd, offset, 0) == offset);
        assert(vfs_read(fd,buf,3) == 3 && !buf[0] && buf[1] == 10+i && buf[2] == 20+i);
        assert(vfs_seek(fd,offset/2,0) == offset/2 && vfs_read(fd,buf,1) == 1 && !buf[0]);
        start += i ? count*count : count;
    }
    assert(vfs_close(fd));
    assert(vfs_mkdir("/vol/new",0750) && !vfs_mkdir("/vol/new",0750));
    for (unsigned i = 0; i < 180; ++i) {
        char path[80];
        snprintf(path,sizeof(path),"/vol/new/file-with-long-name-%03u",i);
        assert(vfs_create(path,0640) && !vfs_create(path,0640));
    }
    vfs_stat_t st;
    assert(vfs_stat("/vol/new/file-with-long-name-179",&st) && st.mode == 0640 && !st.size);
    const char *path = "/vol/new/written";
    fd = vfs_open(path,VFS_O_CREAT|VFS_O_RDWR|VFS_O_EXCL);
    int app = vfs_open(path,VFS_O_WRONLY|VFS_O_APPEND);
    assert(fd >= 0 && app >= 0 && vfs_open(path,VFS_O_CREAT|VFS_O_EXCL|VFS_O_RDWR) < 0);
    assert(vfs_write(fd,"abc",3) == 3 && vfs_write(app,"de",2) == 2);
    assert(vfs_seek(fd,1,0) == 1 && vfs_write(fd,"Z",1) == 1);
    assert(!vfs_seek(fd,0,0) && vfs_read(fd,buf,6) == 5 && !memcmp(buf,"aZcde",5));
    int64_t large = (12+count+count*count)*size;
    assert(vfs_seek(fd,large-1,0) == large-1 && vfs_write(fd,"xy",2) == 2);
    assert(vfs_seek(fd,-3,2) == large-2 && vfs_read(fd,buf,3) == 3 && !memcmp(buf,"\0xy",3));
    assert(vfs_replace(fd,"new",3) && vfs_write(app,"!",1) == 1 && vfs_close(app));
    assert(!vfs_seek(fd,0,0) && vfs_read(fd,buf,5) == 4 && !memcmp(buf,"new!",4));
    app = vfs_open(path,VFS_O_TRUNC|VFS_O_WRONLY);
    assert(app >= 0 && vfs_close(app) && vfs_fstat(fd,&st) && !st.size);
    assert(vfs_seek(fd,large,0) == large && vfs_write(fd,"X",1) == 1 && vfs_close(fd));
    dev.flags = BLOCK_FLAG_READ_ONLY;
    assert(vfs_open(path,VFS_O_RDWR) < 0 && !vfs_create("/vol/ro",0644));
    dev.flags = 0;
    assert(!vfs_rmdir("/vol/new") && !vfs_unlink("/vol/new"));
    assert(vfs_mount("ext2","/alias",&part));
    fd = vfs_open("/alias/new/written",VFS_O_RDONLY);
    assert(fd >= 0 && !vfs_unlink(path));
    assert(!vfs_rename(path,"/vol/sparse") && vfs_rename(path,"/vol/moved"));
    assert(!vfs_stat(path,&st) && vfs_stat("/alias/moved",&st) && st.size == (uint64_t)large+1);
    assert(!vfs_unlink("/vol/moved") && vfs_close(fd) && vfs_unlink("/vol/moved"));
    assert(vfs_mkdir("/vol/empty",0755) && vfs_rename("/vol/empty","/vol/empty2"));
    fd = vfs_open("/alias/empty2",VFS_O_RDONLY);
    assert(fd >= 0 && !vfs_rmdir("/vol/empty2") && vfs_close(fd));
    assert(vfs_rmdir("/vol/empty2") && vfs_umount("/alias"));
    assert(vfs_link("/vol/sub/pattern","/vol/hard") && !vfs_link("/vol/sub","/vol/bad"));
    assert(vfs_symlink("../hard","/vol/new/short") && vfs_symlink("/vol/sub","/vol/symdir"));
    char target[VFS_PATH_MAX];
    assert(vfs_readlink("/vol/new/short",target) && !strcmp(target,"../hard"));
    assert(vfs_stat("/vol/symdir/pattern",&st) && st.size == 16640);
    uint64_t ino = st.inode;
    assert(vfs_stat("/vol/new/short",&st) && st.inode == ino);
    assert(vfs_unlink("/vol/hard") && !vfs_stat("/vol/new/short",&st));
    assert(vfs_unlink("/vol/new/short") && vfs_stat("/vol/sub/pattern",&st));
    assert(vfs_symlink("cycle","/vol/cycle") && !vfs_stat("/vol/cycle",&st));
    const char *longname = "././././././././././././././././././././././././././././././sub/pattern";
    assert(vfs_symlink(longname,"/vol/long") && vfs_stat("/vol/long",&st) && st.inode == ino);
    assert(vfs_readlink("/vol/long",target) && !strcmp(longname,target));
    assert(vfs_link("/vol/sub/pattern","/vol/new/hard"));
    check_access();
    int totals[3] = {0};
    check_faults(do_mkdir,totals);
    check_faults(do_rename,totals);
    check_faults(do_unlink,totals);
    check_faults(do_link,totals);
    fd_fault = vfs_open("/vol/sub/pattern",VFS_O_RDWR);
    assert(fd_fault >= 0);
    check_faults(do_replace,totals);
    assert(vfs_close(fd_fault));
    printf("PASS: %d reads, %d writes/flushes, %d allocation failures rolled back\n",
           totals[0], totals[1], totals[2]);
    assert(vfs_umount("/vol") && !live);
    for (fail_read = 1; fail_read <= points; ++fail_read) {
        reads = 0;
        assert(!vfs_mount("ext2", "/vol", &part) && !live);
    }
    printf("PASS: ext2 %u-byte blocks, EOF, invalid volumes, %d mount read faults\n",
           1024U << u32(image+1024+24), points);
    f = fopen(argv[1],"r+b");
    assert(f && fwrite(image,bytes,1,f) == 1 && !fclose(f));
    fail_read = 0;
    assert(vfs_mount("ext2","/vol",&part));
    assert(vfs_mount("ext2","/alias",&part));
    persistent = 4;
    writes = 0;
    assert(!do_mkdir() && !u16(image+1024+58));
    persistent = 0;
    writes = 0;
    assert(!do_mkdir() && !vfs_create("/alias/newfile",0644) && !writes);
    assert(vfs_umount("/vol") && vfs_umount("/alias") && !live);
    assert(!vfs_mount("ext2","/vol",&part) && !live);
    free(image);
}
