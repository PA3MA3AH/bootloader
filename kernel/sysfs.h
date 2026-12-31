#ifndef CFOS_SYSFS_H
#define CFOS_SYSFS_H
#include "console.h"
int devfs_init(CONSOLE *con);
int procfs_init(void);
int tmpfs_init(void);
void ext2_init(void);
void ext2_mount_all(void);
#endif
