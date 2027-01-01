#ifndef VFS_H
#define VFS_H

#include <stdint.h>
#include <stddef.h>
#include "atomic32.h"

#define VFS_NAME_MAX           256
#define VFS_PATH_MAX           1024
#define VFS_MAX_FILESYSTEMS    16
#define VFS_MAX_MOUNTS         40 /* root, 32 partitions and system mounts */
#define VFS_MAX_OPEN_FILES     256

#define VFS_TYPE_FILE          1
#define VFS_TYPE_DIR           2
#define VFS_TYPE_SYMLINK       3
#define VFS_TYPE_MOUNTPOINT    4
#define VFS_NODE_TTY           1U

#define VFS_O_RDONLY           0x0001
#define VFS_O_WRONLY           0x0002
#define VFS_O_RDWR             0x0004
#define VFS_O_CREAT            0x0008
#define VFS_O_APPEND           0x0010
#define VFS_O_TRUNC            0x0020
#define VFS_O_EXCL             0x0040
#define VFS_O_EXEC             0x0080 /* kernel ELF loader only */

#define VFS_SEEK_SET           0
#define VFS_SEEK_CUR           1
#define VFS_SEEK_END           2

typedef struct vfs_node vfs_node_t;
typedef struct vfs_filesystem vfs_filesystem_t;
typedef struct vfs_file vfs_file_t;

typedef struct {
    char name[VFS_NAME_MAX];
    uint32_t type;
    uint64_t size;
    uint32_t mode;
    uint64_t inode;
} vfs_dirent_t;

typedef struct {
    uint32_t type;
    uint64_t size;
    uint32_t mode;
    uint64_t inode;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint32_t uid, gid;
} vfs_stat_t;

/* Status callbacks return 1 for success, 0 for failure. Byte counts use
 * -1 for errors. readdir returns 1 for an entry, 0 for EOF, -1 on error.
 * The filesystem owns its root until umount; finddir returns an owned node. */
typedef struct {
    int (*mount)(vfs_filesystem_t *fs, void *device);
    int (*umount)(vfs_filesystem_t *fs);
    vfs_node_t* (*get_root)(vfs_filesystem_t *fs);
    int (*rename)(vfs_filesystem_t *fs, const char *from, const char *to);
    int permissions;
    int (*sync)(vfs_filesystem_t *);
} vfs_fs_ops_t;

/* Node operations */
typedef struct {
    int (*open)(vfs_node_t *node, uint32_t flags);
    int (*close)(vfs_node_t *node);
    int64_t (*read)(vfs_node_t *node, void *buf, uint64_t offset, uint64_t size);
    int64_t (*write)(vfs_node_t *node, const void *buf, uint64_t offset, uint64_t size);
    vfs_node_t* (*finddir)(vfs_node_t *node, const char *name);
    int (*readdir)(vfs_node_t *node, uint32_t index, vfs_dirent_t *out);
    int (*stat)(vfs_node_t *node, vfs_stat_t *out);
    int (*create)(vfs_node_t *parent, const char *name, uint32_t mode);
    int (*unlink)(vfs_node_t *parent, const char *name);
    int (*mkdir)(vfs_node_t *parent, const char *name, uint32_t mode);
    int (*rmdir)(vfs_node_t *parent, const char *name);
    void (*release)(vfs_node_t *node);
    /* Called before a node escapes the storage lock as an fd or owned
     * reference. Drivers can pin backing storage until release(). */
    void (*pin)(vfs_node_t *node);
    int (*chmod)(vfs_node_t *node, uint32_t mode);
    int (*chown)(vfs_node_t *node, uint32_t uid, uint32_t gid);
    int (*replace)(vfs_node_t *node, const void *buf, uint32_t len);
    int (*move)(vfs_node_t *from, const char *name, vfs_node_t *to, const char *dest);
    int (*link)(vfs_node_t *dir, const char *name, vfs_node_t *file, const char *target);
    int (*readlink)(vfs_node_t *node, char *out);
} vfs_node_ops_t;

void vfs_set_credentials(uint32_t (*get_id)(int));
void vfs_set_group_check(int (*member)(uint32_t));
int vfs_searchable(const char *path);
uint32_t vfs_id(int group);
int vfs_chmod(const char *path, uint32_t mode);
int vfs_chown(const char *path, uint32_t uid, uint32_t gid);
int vfs_replace(int fd, const void *buf, uint32_t len);

struct vfs_node {
    char name[VFS_NAME_MAX];
    uint32_t type;
    uint32_t flags;
    uint64_t size;
    uint64_t inode;
    
    vfs_filesystem_t *fs;
    vfs_node_ops_t *ops;
    void *private_data;
    
    uint32_t refcount;
};

struct vfs_filesystem {
    char name[VFS_NAME_MAX];
    char mount_point[VFS_PATH_MAX];
    
    vfs_fs_ops_t *ops;
    vfs_node_t *root;
    void *private_data;
    const void *volume_id; /* shared by mounts of the same backing volume */
    
    int mounted;
    uint32_t refs;
};

struct vfs_file {
    vfs_node_t *node;
    uint32_t flags;
    uint64_t offset;
    uint32_t refs;
    int in_use;
};

/* VFS core functions */
void vfs_init(void);
int vfs_is_initialized(void);

/* Filesystem registration */
int vfs_register_filesystem(const char *name, vfs_fs_ops_t *ops);
int vfs_mount(const char *fs_name, const char *mount_point, void *device);
int vfs_umount(const char *mount_point);
int vfs_umount_type(const char *fs_name);
int vfs_mount_point(uint32_t index, char *out, size_t capacity);
/* Called by filesystem operations with the storage lock and one parent ref. */
int vfs_volume_busy(const vfs_filesystem_t *fs);
int vfs_inode_busy(const vfs_filesystem_t *fs, uint64_t ino);

/* File operations */
int vfs_open(const char *path, uint32_t flags);
int vfs_open_mode(const char *path, uint32_t flags, uint32_t mode);
/* Share one open file description (and its offset) with another process. */
int vfs_dup(int fd);
int vfs_close(int fd);
int vfs_fsync(int fd);
int64_t vfs_pread(int fd, void *buf, uint64_t size, uint64_t offset);
int64_t vfs_read(int fd, void *buf, uint64_t size);
int64_t vfs_write(int fd, const void *buf, uint64_t size);
int64_t vfs_seek(int fd, int64_t offset, int whence);
int64_t vfs_tell(int fd);

/* Directory operations */
int vfs_readdir(int fd, vfs_dirent_t *out);
int vfs_mkdir(const char *path, uint32_t mode);
int vfs_rmdir(const char *path);

/* Path operations */
int vfs_stat(const char *path, vfs_stat_t *out);
int vfs_fstat(int fd, vfs_stat_t *out);
uint32_t vfs_flags(int fd);
int vfs_is_tty(int fd);
int vfs_rename(const char *from, const char *to);
int vfs_link(const char *from, const char *to);
int vfs_symlink(const char *target, const char *to);
int vfs_readlink(const char *path, char *out);
int vfs_unlink(const char *path);
int vfs_create(const char *path, uint32_t mode);

/* Release every successful resolution with vfs_node_put(). */
vfs_node_t* vfs_resolve_path(const char *path);
void vfs_node_put(vfs_node_t *node);

#endif
