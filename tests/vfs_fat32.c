/* make test-vfs: two in-memory FAT32 volumes; no disk or root access. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/fat32.h"
#include "../kernel/kheap.h"
#include "../kernel/vfs.h"
#include "../kernel/vfs_fat32.h"

enum { FAT = 32, STRIDE = 512, ROOT = FAT + STRIDE * 2, TOTAL = ROOT + 65525 };
static uint8_t disk[2][ROOT + 32][512];
static BLOCK_DEVICE dev = {.present=1, .sector_size=512};
static PARTITION_INFO parts[] = {
    {.present=1, .name="sd0p1", .parent=&dev, .sector_count=TOTAL},
    {.present=1, .name="sd1p1", .parent=&dev, .sector_count=TOTAL}
};
static int live, fail_alloc, fail_read, fail_write;

void *kmalloc(size_t n) {
    if (fail_alloc && --fail_alloc == 0) return NULL;
    ++live;
    return malloc(n);
}
void kfree(void *p) { if (p) --live; free(p); }
void console_printf(CONSOLE *c, const char *fmt, ...) { (void)c; (void)fmt; }
uint32_t partition_get_count(void) { return 2; }
PARTITION_INFO *partition_get(uint32_t i) { return i < 2 ? &parts[i] : NULL; }
PARTITION_INFO *partition_find_by_name(const char *s) {
    for (unsigned i = 0; i < 2; ++i) if (!strcmp(s, parts[i].name)) return &parts[i];
    return NULL;
}
int partition_read(PARTITION_INFO *p, uint64_t lba, uint32_t n, void *out) {
    assert(n == 1 && lba < ROOT + 32);
    if (fail_read && lba == ROOT) return 0;
    memcpy(out, disk[p-parts][lba], 512);
    return 1;
}
int partition_write(PARTITION_INFO *p, uint64_t lba, uint32_t n, const void *buf) {
    assert(n == 1 && lba < ROOT + 32);
    if (fail_write) return 0;
    memcpy(disk[p-parts][lba], buf, 512);
    return 1;
}
int block_flush(BLOCK_DEVICE *d) { return d == &dev; }

static void put32(uint8_t *p, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) p[i] = n >> (8 * i);
}

static void check_free(unsigned i, uint32_t used) {
    uint8_t expected[4];
    put32(expected, TOTAL - ROOT - used);
    assert(!memcmp(disk[i][1] + 488, expected, 4));
    assert(!memcmp(disk[i][7] + 488, expected, 4));
}

static void setup(unsigned i) {
    uint8_t *b = disk[i][0];
    b[12] = 2;
    b[13] = 1;
    b[14] = FAT;
    b[16] = 2;
    put32(b+32, TOTAL);
    put32(b+36, STRIDE);
    put32(b+44, 2);
    b[48] = 1;
    b[50] = 6;
    for (unsigned j = 1; j <= 7; j += 6) {
        uint8_t *info = disk[i][j];
        put32(info, 0x41615252);
        put32(info + 484, 0x61417272);
        put32(info + 488, TOTAL - ROOT - 2);
        put32(info + 508, 0xaa550000);
    }
    b[510] = 0x55;
    b[511] = 0xaa;
    for (int j = FAT; j < ROOT; j += STRIDE) memset(disk[i][j], 0xff, 16);
    uint8_t *root = disk[i][ROOT];
    memcpy(root, "DOCS       ", 11);
    root[11] = FAT32_ATTR_DIRECTORY;
    root[26] = 3;
    assert(fat32_create_file(NULL, &parts[i], "/TEST.TXT"));
    assert(fat32_write_file(NULL, &parts[i], "/TEST.TXT", i ? "disk1" : "disk0", 5));
    check_free(i, 3);
}

static void expect(const char *path, const char *data) {
    char buf[64];
    int fd = vfs_open(path, VFS_O_RDONLY);
    assert(fd >= 0);
    assert(vfs_read(fd, buf, UINT64_MAX) == (int64_t)strlen(data));
    assert(!memcmp(buf, data, strlen(data)));
    assert(!vfs_read(fd, buf, 1) && vfs_write(fd, buf, 1) == -1);
    assert(vfs_close(fd) && !vfs_close(fd));
}

int main(void) {
    setup(0);
    setup(1);
    /* Root volume selection prefers a volume containing init.elf. */
    assert(fat32_create_file(NULL, &parts[1], "/init.elf"));
    vfs_init();
    assert(vfs_fat32_register() && !vfs_fat32_register());
    assert(!vfs_mount("fat32", "/bad", "missing"));
    disk[0][0][510] = 0;
    assert(!vfs_mount("fat32", "/", "sd0p1"));
    disk[0][0][510] = 0x55;
    --parts[0].sector_count;
    assert(!vfs_mount("fat32", "/", "sd0p1") && !live);
    ++parts[0].sector_count;
    for (int i = 1; i <= 3; ++i) {
        fail_alloc = i;
        assert(!vfs_mount("fat32", "/", "sd0p1") && !live);
    }
    assert(vfs_fat32_mount_all() == 2);
    /* Logical root uses the init.elf volume while /sdXpY aliases stay valid. */
    vfs_stat_t root_st;
    assert(vfs_stat("/", &root_st) && root_st.type == VFS_TYPE_DIR);
    expect("/TEST.TXT", "disk1");
    expect("/sd0p1/TEST.TXT", "disk0");
    expect("/sd1p1/TEST.TXT", "disk1");
    int root_fd = vfs_open("/", VFS_O_RDONLY);
    vfs_dirent_t root_item;
    int seen_docs = 0, seen_test = 0, seen_init = 0;
    while (root_fd >= 0 && vfs_readdir(root_fd, &root_item) == 1) {
        if (!strcmp(root_item.name, "DOCS") && root_item.type == VFS_TYPE_DIR) seen_docs = 1;
        if (!strcmp(root_item.name, "TEST.TXT") && root_item.type == VFS_TYPE_FILE) seen_test = 1;
        if (!strcmp(root_item.name, "INIT.ELF") && root_item.type == VFS_TYPE_FILE) seen_init = 1;
    }
    assert(seen_docs && seen_test && seen_init && root_fd >= 0 && vfs_close(root_fd));
    assert(vfs_create("/rootfile.txt", 0644));
    assert(vfs_stat("/sd1p1/rootfile.txt", &root_st) && root_st.type == VFS_TYPE_FILE);
    assert(vfs_unlink("/rootfile.txt") && !vfs_stat("/rootfile.txt", &root_st));
    assert(vfs_mkdir("/rootdir", 0755) && vfs_stat("/sd1p1/rootdir", &root_st));
    int held_dir = vfs_open("/sd1p1/rootdir", VFS_O_RDONLY);
    assert(held_dir >= 0 && !vfs_rmdir("/rootdir"));
    assert(!fat32_rmdir(NULL, &parts[1], "/rootdir"));
    assert(vfs_dup(held_dir) == held_dir && vfs_close(held_dir));
    assert(!fat32_rmdir(NULL, &parts[1], "/rootdir"));
    assert(vfs_readdir(held_dir, &root_item) == 0 && vfs_close(held_dir));
    assert(!parts[1].live_dir_nodes);
    held_dir = vfs_open("/rootdir", VFS_O_RDONLY);
    assert(held_dir >= 0 && !vfs_rmdir("/sd1p1/rootdir"));
    assert(vfs_readdir(held_dir, &root_item) == 0 && vfs_close(held_dir));
    assert(vfs_rmdir("/rootdir") && !vfs_stat("/rootdir", &root_st));
    assert(vfs_mkdir("/dir", 0755) && vfs_mkdir("/sd0p1/dir", 0755));
    vfs_node_t *held_node = vfs_resolve_path("/dir");
    assert(held_node && !fat32_rmdir(NULL, &parts[1], "/dir"));
    assert(fat32_rmdir(NULL, &parts[0], "/dir"));
    vfs_node_put(held_node);
    assert(fat32_rmdir(NULL, &parts[1], "/dir"));
    const char *long_path = "/Мои документы/Long file name.txt";
    const char *alias_path = "/sd1p1/МОИ ДОКУМЕНТЫ/long FILE name.TXT";
    assert(vfs_mkdir("/Мои документы", 0755));
    int lfd = vfs_open(long_path, VFS_O_RDWR | VFS_O_CREAT);
    assert(lfd >= 0 && vfs_write(lfd, "shared", 6) == 6);
    assert(!vfs_unlink(alias_path) && vfs_close(lfd));
    expect(alias_path, "shared");
    lfd = vfs_open("/sd1p1/Мои документы", VFS_O_RDONLY);
    assert(lfd >= 0 && vfs_readdir(lfd, &root_item) == 1);
    assert(!strcmp(root_item.name, "Long file name.txt") && vfs_close(lfd));
    assert(vfs_unlink(alias_path) && !vfs_stat(long_path, &root_st));
    lfd = vfs_open("/Мои документы", VFS_O_RDONLY);
    assert(lfd >= 0 && !vfs_rmdir("/sd1p1/Мои документы"));
    assert(vfs_close(lfd) && vfs_rmdir("/sd1p1/Мои документы"));
    assert(!vfs_rmdir("/sd1p1") && !vfs_create("/sd0p1", 0));
    assert(!vfs_mount("fat32", "/sd0p1", "sd1p1"));
    assert(vfs_open("/sd0p10/test.txt", VFS_O_RDONLY) < 0);
    assert(vfs_open("/sd0p1/test.txt/", VFS_O_RDONLY) < 0);
    assert(vfs_open("/sd0p1/test.txt", VFS_O_RDONLY | VFS_O_TRUNC) < 0);
    dev.flags = BLOCK_FLAG_READ_ONLY;
    assert(!vfs_unlink("/sd0p1/test.txt") && !vfs_create("/sd0p1/empty", 0));
    assert(vfs_open("/sd0p1/test.txt", VFS_O_WRONLY | VFS_O_TRUNC) < 0);
    expect("/sd0p1/test.txt", "disk0");
    dev.flags = 0;
    disk[0][ROOT][26] = 0;
    assert(vfs_open("/sd0p1/docs/test.txt", VFS_O_RDONLY) < 0);
    disk[0][ROOT][26] = 3;
    expect("/sd1p1/TEST.TXT", "disk1");
    assert(vfs_mount("fat32", "/sd0p1/docs", "sd1p1"));
    expect("/sd0p1/docs/test.txt", "disk1");
    int alias = vfs_open("/sd0p1/docs/test.txt", VFS_O_RDONLY);
    assert(alias >= 0 && !vfs_unlink("/sd1p1/test.txt"));
    assert(!fat32_delete_file(NULL, &parts[1], "test.txt"));
    assert(!fat32_rename(NULL, &parts[1], "test.txt", "other.txt"));
    assert(vfs_close(alias) && !parts[1].live_file_nodes);
    assert(vfs_umount("/sd0p1/docs"));

    int baseline = live;
    const char *path = "/sd0p1/docs/test.txt";
    assert(!vfs_create("/sd0p1/../a", 0));
    int fd = vfs_open(path, VFS_O_CREAT | VFS_O_RDWR);
    assert(fd >= 0 && !vfs_umount("/sd0p1") && !vfs_umount_type("fat32"));
    assert(vfs_write(fd, "hello", 5) == 5);
    assert(vfs_seek(fd, -3, VFS_SEEK_END) == 2);
    assert(vfs_write(fd, "X", 1) == 1);
    int app = vfs_open(path, VFS_O_WRONLY | VFS_O_APPEND);
    char buf[32];
    assert(app >= 0 && vfs_read(app, buf, 1) < 0);
    assert(vfs_write(app, "!", 1) == 1 && vfs_close(app));
    assert(vfs_seek(fd, 0, VFS_SEEK_END) == 6);
    assert(vfs_seek(fd, INT64_MAX, VFS_SEEK_CUR) == -1 && vfs_tell(fd) == 6);
    assert(vfs_seek(fd, 0, VFS_SEEK_SET) == 0);
    assert(vfs_read(fd, buf, 6) == 6 && !memcmp(buf, "heXlo!", 6));
    fail_write = 1;
    assert(vfs_write(fd, "?", 1) == -1 && vfs_tell(fd) == 6);
    fail_write = 0;
    assert(vfs_close(fd));
    expect(path, "heXlo!");
    check_free(0, 4);
    expect("/sd0p1/test.txt", "disk0");
    assert(live == baseline);

    fd = vfs_open("/sd0p1/docs/", VFS_O_RDONLY);
    vfs_dirent_t item;
    fail_read = 0;
    assert(vfs_readdir(fd, &item) == 1 && !strcmp(item.name, "TEST.TXT") && item.size == 6);
    assert(vfs_readdir(fd, &item) == 0 && vfs_close(fd));
    fd = vfs_open("/sd0p1", VFS_O_RDONLY);
    fail_read = 1;
    assert(vfs_readdir(fd, &item) == -1 && !vfs_tell(fd));
    fail_read = 0;
    assert(vfs_readdir(fd, &item) == 1 && item.type == VFS_TYPE_DIR && vfs_close(fd));

    fd = vfs_open(path, VFS_O_RDWR | VFS_O_TRUNC);
    assert(fd >= 0 && vfs_seek(fd, 0, VFS_SEEK_END) == 0);
    check_free(0, 3);
    assert(vfs_seek(fd, 510, VFS_SEEK_SET) == 510);
    assert(vfs_write(fd, "abcd", 4) == 4);
    check_free(0, 5);
    assert(vfs_seek(fd, 508, VFS_SEEK_SET) == 508);
    assert(vfs_read(fd, buf, 10) == 6 && !memcmp(buf, "\0\0abcd", 6));
    assert(vfs_close(fd));
    fd = vfs_open(path, VFS_O_RDWR);
    assert(fd >= 0 && vfs_seek(fd, 511, VFS_SEEK_SET) == 511);
    assert(vfs_write(fd, "XY", 2) == 2);
    assert(vfs_seek(fd, 506, VFS_SEEK_SET) == 506);
    assert(vfs_read(fd, buf, 8) == 8 && !memcmp(buf, "\0\0\0\0aXYd", 8));
    assert(vfs_close(fd));
    check_free(0, 5);
    vfs_stat_t st;
    for (int i = 0; i < 300; ++i) {
        assert(vfs_stat(path, &st) && st.size == 514 && st.type == VFS_TYPE_FILE);
        assert(!vfs_stat("/sd0p1/docs/missing", &st));
    }
    assert(live == baseline);
    vfs_node_t *node = vfs_resolve_path(path);
    assert(node && !vfs_umount("/sd0p1") && !vfs_unlink(path));
    vfs_node_put(node);
    fail_write = 1;
    assert(!vfs_unlink(path));
    fail_write = 0;
    assert(vfs_stat(path, &st) && st.size == 514);
    assert(vfs_unlink(path) && !vfs_stat(path, &st));
    check_free(0, 3);
    check_free(1, 3);
    assert(vfs_umount_type("fat32") && !live);
    assert(vfs_mount("fat32", "/", "sd0p1"));
    expect("/test.txt", "disk0");
    assert(vfs_mkdir("/newdir", 0755));
    assert(vfs_stat("/newdir", &st) && st.type == VFS_TYPE_DIR);
    check_free(0, 4);
    fd = vfs_open("/newdir", VFS_O_RDONLY);
    assert(fd >= 0 && vfs_readdir(fd, &item) == 0 && vfs_close(fd));
    assert(!vfs_mkdir("/newdir", 0755) && !vfs_rmdir("/"));
    assert(vfs_mkdir("/newdir/sub", 0755));
    check_free(0, 5);
    assert(!vfs_rmdir("/newdir"));
    assert(vfs_rmdir("/newdir/sub"));
    check_free(0, 4);
    assert(vfs_rmdir("/newdir"));
    check_free(0, 3);
    fail_write = 1;
    assert(!vfs_mkdir("/newdir", 0755));
    fail_write = 0;
    check_free(0, 3);
    assert(vfs_mkdir("/newdir", 0755));
    assert(vfs_create("/newdir/f.txt", 0) && !vfs_rmdir("/newdir"));
    assert(vfs_unlink("/newdir/f.txt") && vfs_rmdir("/newdir"));
    check_free(0, 3);
    assert(vfs_umount("/") && !live);
    /* No init: use the first FAT32 partition. Never replace an existing /. */
    assert(fat32_delete_file(NULL, &parts[1], "/init.elf"));
    assert(vfs_fat32_mount_all() == 2);
    expect("/test.txt", "disk0");
    assert(vfs_umount_type("fat32") && !live);
    assert(vfs_mount("fat32", "/", "sd1p1"));
    assert(vfs_fat32_mount_all() == 2 && !vfs_fat32_mount_all());
    expect("/test.txt", "disk1");
    for (unsigned i = 2; i < PARTITION_MAX_PARTITIONS; ++i) {
        char mount[32];
        snprintf(mount, sizeof(mount), "/sd%up1", i);
        assert(vfs_mount("fat32", mount, "sd0p1"));
    }
    expect("/sd31p1/test.txt", "disk0");
    assert(vfs_umount_type("fat32") && !live);
    puts("PASS: FAT32 mounts, paths, lifetimes, readdir, seek, read/write, errors, unlink, mkdir/rmdir and FSInfo");
}
