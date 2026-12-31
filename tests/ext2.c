#include "check.h"
#include "../kernel/vfs.h"
#include "../kernel/sysfs.h"

void __wrap_syscall_init(void) {
    __real_syscall_init();
    int dir = vfs_open("/sd1p1/sub", VFS_O_RDONLY);
    vfs_dirent_t e;
    CHECK(dir >= 0 && vfs_readdir(dir, &e) == 1 && e.size == 16640);
    CHECK(!vfs_readdir(dir, &e) && vfs_close(dir));
    const char *path = "/sd1p1/sub/pattern";
    CHECK(vfs_open(path, VFS_O_RDWR) < 0 && !vfs_unlink(path));
    int fd = vfs_open(path, VFS_O_RDONLY);
    CHECK(fd >= 0 && vfs_seek(fd, 12280, 0) == 12280);
    unsigned char buf[64];
    CHECK(vfs_read(fd, buf, 64) == 64);
    for (unsigned i = 0; i < 64; ++i) CHECK(buf[i] == (unsigned char)(12280+i));
    CHECK(!vfs_umount("/sd1p1") && vfs_close(fd) && vfs_umount("/sd1p1"));
    ext2_mount_all();
    vfs_stat_t st;
    CHECK(vfs_stat(path, &st) && st.size == 16640);
    finish("PASS: ext2 directories, direct/indirect read and write refusal\n", 16);
}
