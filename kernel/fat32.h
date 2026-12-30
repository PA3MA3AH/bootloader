#ifndef FAT32_H
#define FAT32_H

#include <stdint.h>
#include "console.h"
#include "partition.h"

#define FAT32_NAME_MAX            256
#define FAT32_ATTR_READ_ONLY      0x01
#define FAT32_ATTR_HIDDEN         0x02
#define FAT32_ATTR_SYSTEM         0x04
#define FAT32_ATTR_VOLUME_ID      0x08
#define FAT32_ATTR_DIRECTORY      0x10
#define FAT32_ATTR_ARCHIVE        0x20
#define FAT32_ATTR_LFN            0x0F

#define FAT32_CLUSTER_FREE        0x00000000U
#define FAT32_CLUSTER_BAD         0x0FFFFFF7U
#define FAT32_CLUSTER_EOC         0x0FFFFFF8U
#define FAT32_CLUSTER_MASK        0x0FFFFFFFU

typedef struct {
    PARTITION_INFO *partition;

    uint16_t bytes_per_sector;
    uint8_t sectors_per_cluster;
    uint16_t reserved_sector_count;
    uint8_t num_fats;
    uint16_t fs_info;
    uint16_t backup_boot_sector;
    uint32_t fat_size_sectors;
    uint32_t total_sectors;
    uint32_t root_cluster;

    uint32_t first_fat_sector;
    uint32_t first_data_sector;
    uint32_t data_sectors;
    uint32_t cluster_count;

    char oem_name[9];
    char volume_label[12];
    char fs_type[9];
} FAT32_FS;

typedef struct {
    char name[FAT32_NAME_MAX];
    uint8_t attr;
    uint32_t first_cluster;
    uint32_t size;
    int is_dir;
} FAT32_DIR_ENTRY;

/* Each operation is serialized. Hold storage_lock() across lookup + read_at
 * when using a directory entry, since overwrites can replace its clusters. */
int fat32_mount(PARTITION_INFO *part, FAT32_FS *out_fs);
int fat32_lookup(const FAT32_FS *fs, const char *path, FAT32_DIR_ENTRY *out);
/* Same success convention. On failure, missing is set only for a confirmed
 * absent final component in an existing, readable directory. */
int fat32_lookup_ex(const FAT32_FS *fs, const char *path, FAT32_DIR_ENTRY *out, int *missing);
/* Directory lookup: 1 = entry, 0 = end, -1 = error. */
int fat32_readdir(const FAT32_FS *fs, uint32_t cluster, uint32_t index, FAT32_DIR_ENTRY *out);
int64_t fat32_read_at(const FAT32_FS *fs, const FAT32_DIR_ENTRY *file,
                      void *buf, uint64_t offset, uint64_t size);
void fat32_print_info(CONSOLE *con, const FAT32_FS *fs);

int fat32_list_directory(CONSOLE *con, PARTITION_INFO *part, const char *path);
int fat32_cat_file(CONSOLE *con, PARTITION_INFO *part, const char *path);
/* Read file into kmalloc'd buffer. Caller must kfree. Returns 1 on success. */
int fat32_read_file(PARTITION_INFO *part, const char *path, uint8_t **out_buf, uint32_t *out_size);
int fat32_stat_path(CONSOLE *con, PARTITION_INFO *part, const char *path);
int fat32_view_file(CONSOLE *con, PARTITION_INFO *part, const char *path, uint32_t page_lines);
int fat32_dump_file(CONSOLE *con, PARTITION_INFO *part, const char *path, uint32_t max_bytes);
/* Replace an existing file using separate free clusters. Success means the
 * new directory entry was flushed, even if reclaiming the old chain failed. */
int fat32_write_file(CONSOLE *con, PARTITION_INFO *part,
                     const char *path, const void *buf, uint32_t size);
/* Copy-on-write partial write preserving untouched bytes. */
int fat32_write_patch(CONSOLE *con, PARTITION_INFO *part,
                      const char *path, const void *patch,
                      uint32_t offset, uint32_t size);
/* Rename an entry within one directory (8.3 and valid LFN entries).
 * Success requires the updated directory entries to be flushed;
 * read-only, directory and malformed LFN entries fail. */
int fat32_rename(CONSOLE *con, PARTITION_INFO *part,
                 const char *old_path, const char *new_path);
int fat32_create_file(CONSOLE *con, PARTITION_INFO *part, const char *path);
/* Create an empty file if absent. Existing files keep their data and timestamps. */
int fat32_touch_file(PARTITION_INFO *part, const char *path);
/* Create an empty directory and remove an empty directory (8.3 or LFN). */
int fat32_mkdir(CONSOLE *con, PARTITION_INFO *part, const char *path);
int fat32_rmdir(CONSOLE *con, PARTITION_INFO *part, const char *path);
/* 8.3 and valid LFN files. Success means the deletion is durable, even if
 * subsequent space reclamation fails. Never retry a committed deletion by name. */
int fat32_delete_file(CONSOLE *con, PARTITION_INFO *part, const char *path);

#endif
