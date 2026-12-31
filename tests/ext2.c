#include "check.h"
#include "../kernel/vfs.h"
#include "../kernel/sysfs.h"
#include "../kernel/process.h"
#include "../kernel/pmm.h"

void __wrap_syscall_init(void) {
    __real_syscall_init();
    int dir = vfs_open("/sd1p1/sub", VFS_O_RDONLY);
    vfs_dirent_t e;
    CHECK(dir >= 0 && vfs_readdir(dir, &e) == 1 && e.size == 16640);
    CHECK(!vfs_readdir(dir, &e) && vfs_close(dir));
    const char *path = "/sd1p1/sub/pattern";
    CHECK(vfs_mkdir("/sd1p1/new",0755) && vfs_create("/sd1p1/new/item",0644));
    int writer = vfs_open("/sd1p1/new/item",VFS_O_RDWR);
    CHECK(writer >= 0 && vfs_seek(writer,12287,0) == 12287);
    CHECK(vfs_write(writer,"CF",2) == 2 && vfs_close(writer));
    int fd = vfs_open(path, VFS_O_RDONLY);
    CHECK(fd >= 0 && vfs_seek(fd, 12280, 0) == 12280);
    unsigned char buf[64];
    CHECK(vfs_read(fd, buf, 64) == 64);
    for (unsigned i = 0; i < 64; ++i) CHECK(buf[i] == (unsigned char)(12280+i));
    CHECK(!vfs_umount("/sd1p1") && vfs_close(fd) && vfs_umount("/sd1p1"));
    ext2_mount_all();
    vfs_stat_t st;
    CHECK(vfs_stat(path, &st) && st.size == 16640);
    CHECK(vfs_stat("/sd1p1/new/item",&st) && st.size == 12289);
    fd = vfs_open("/sd1p1/new/item",VFS_O_RDONLY);
    CHECK(fd >= 0 && vfs_seek(fd,-3,2) == 12286 && vfs_read(fd,buf,3) == 3);
    CHECK(!buf[0] && buf[1] == 'C' && buf[2] == 'F' && vfs_close(fd));
    CHECK(vfs_rename("/sd1p1/new/item","/sd1p1/moved") && vfs_rmdir("/sd1p1/new"));
    CHECK(vfs_unlink("/sd1p1/moved") && !vfs_stat("/sd1p1/moved",&st));
    CHECK(vfs_link(path,"/sd1p1/hard") && vfs_symlink("hard","/sd1p1/sym"));
    CHECK(vfs_stat("/sd1p1/sym",&st) && st.size == 16640);
    CHECK(vfs_unlink("/sd1p1/hard") && !vfs_stat("/sd1p1/sym",&st));
    uint64_t before = pmm_free_pages();
    uint32_t child = process_spawn("/sd1p1/ext2_user.elf"), status;
    CHECK(child && process_wait(child,&status) && !status);
    CHECK(before == pmm_free_pages());
    finish("PASS: ext2 directories, indirect read, sparse write, remount and Ring 3 links\n", 16);
}
