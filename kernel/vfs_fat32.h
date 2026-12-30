#ifndef VFS_FAT32_H
#define VFS_FAT32_H

/* Register FAT32 filesystem with VFS */
int vfs_fat32_register(void);
/* Mount / first (prefer init.elf), then /<partition name> for each FAT32
 * volume. Return the number of newly mounted partition paths. */
unsigned vfs_fat32_mount_all(void);

#endif
