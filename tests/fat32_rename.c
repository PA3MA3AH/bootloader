/* Host test for FAT32 rename fault handling. Built by `make test-fat32-rename`. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/fat32.h"
#include "../kernel/kheap.h"

enum { SECTOR = 512, FAT = 32, STRIDE = 512, ROOT = FAT + 2 * STRIDE,
       TOTAL = ROOT + 65525 };

static uint8_t disk[ROOT + 8][SECTOR], saved[ROOT + 8][SECTOR];
static uint8_t old_data[800];
static int step, fail_at, fail_after_write, stop_writes, writes, flushes;
static BLOCK_DEVICE dev = {.present = 1, .sector_size = SECTOR, .total_sectors = TOTAL};
static PARTITION_INFO part = {.present = 1, .parent = &dev, .sector_count = TOTAL};

void *kmalloc(size_t n) { return malloc(n); }
void kfree(void *p) { free(p); }
void console_printf(CONSOLE *con, const char *fmt, ...) { (void)con; (void)fmt; }

int partition_read(PARTITION_INFO *p, uint64_t lba, uint32_t n, void *out) {
    assert(p == &part && n == 1 && lba < ROOT + 8);
    if (++step == fail_at) return 0;
    memcpy(out, disk[lba], SECTOR);
    return 1;
}

int partition_write(PARTITION_INFO *p, uint64_t lba, uint32_t n, const void *buf) {
    assert(p == &part && n == 1 && lba < ROOT + 8);
    writes++;
    int failed = ++step == fail_at;
    if ((stop_writes && step > fail_at) || (failed && !fail_after_write)) return 0;
    memcpy(disk[lba], buf, SECTOR);
    return !failed;
}

int block_flush(BLOCK_DEVICE *devp) {
    assert(devp == &dev);
    flushes++;
    if (++step == fail_at) return 0;
    return 1;
}

static void put32(uint8_t *p, uint32_t x) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(x >> (8 * i));
}

static void seed(void) {
    memset(disk, 0, sizeof(disk));
    uint8_t *boot = disk[0], *entry = disk[ROOT];
    boot[12] = 2;
    boot[13] = 1;
    boot[14] = FAT;
    boot[16] = 2;
    put32(boot + 32, TOTAL);
    put32(boot + 36, STRIDE);
    put32(boot + 44, 2);
    boot[510] = 0x55;
    boot[511] = 0xaa;
    for (int i = FAT; i <= FAT + STRIDE; i += STRIDE) {
        memset(disk[i], 0xff, 12);
        put32(disk[i] + 12, 5);
        put32(disk[i] + 20, FAT32_CLUSTER_EOC);
    }
    memcpy(entry, "TEST    BIN", 11);
    entry[11] = FAT32_ATTR_ARCHIVE;
    for (int i = 12; i < 20; ++i) entry[i] = (uint8_t)(0x10 + i);
    for (int i = 22; i < 26; ++i) entry[i] = (uint8_t)(0x10 + i);
    entry[26] = 3;
    put32(entry + 28, sizeof(old_data));
    for (unsigned i = 0; i < sizeof(old_data); ++i) old_data[i] = (uint8_t)(i * 7 + 3);
    memcpy(disk[ROOT + 1], old_data, SECTOR);
    memcpy(disk[ROOT + 3], old_data + SECTOR, sizeof(old_data) - SECTOR);
    memcpy(saved, disk, sizeof(saved));
}

static void reset(void) {
    memcpy(disk, saved, sizeof(disk));
    step = writes = flushes = 0;
    fail_at = fail_after_write = stop_writes = 0;
}

static void check_data(const char *path) {
    uint8_t *buf = NULL;
    uint32_t size = 0;
    assert(fat32_read_file(&part, path, &buf, &size));
    assert(size == sizeof(old_data) && !memcmp(buf, old_data, size));
    kfree(buf);
}

static void check_entry(const char *path, const char *name,
                        uint32_t cluster, uint32_t size, uint8_t attr) {
    FAT32_FS fs;
    FAT32_DIR_ENTRY e;
    assert(fat32_mount(&part, &fs));
    assert(fat32_lookup(&fs, path, &e));
    assert(!strcmp(e.name, name) && e.first_cluster == cluster &&
           e.size == size && e.attr == attr && !e.is_dir);
}

int main(void) {
    static uint8_t expected[ROOT + 8][SECTOR];
    seed();
    reset();
    assert(fat32_rename(NULL, &part, "/TEST.BIN", "/NEW.BIN"));
    assert(writes == 1 && flushes == 1);
    int total = step;
    assert(total == 6);
    check_entry("/NEW.BIN", "NEW.BIN", 3, sizeof(old_data), FAT32_ATTR_ARCHIVE);
    check_data("/NEW.BIN");
    assert(!memcmp(disk[ROOT] + 11, saved[ROOT] + 11, 21));
    assert(!memcmp(disk[FAT], saved[FAT], (ROOT - FAT) * SECTOR));
    assert(!memcmp(disk[ROOT + 1], saved[ROOT + 1], SECTOR));
    assert(!memcmp(disk[ROOT + 3], saved[ROOT + 3], SECTOR));
    {
        FAT32_FS fs;
        FAT32_DIR_ENTRY e;
        int missing = -1;
        assert(fat32_mount(&part, &fs));
        assert(!fat32_lookup_ex(&fs, "/TEST.BIN", &e, &missing) && missing == 1);
    }

    /* Rename back, then repeat; all unrelated bytes stay untouched. */
    assert(fat32_rename(NULL, &part, "/NEW.BIN", "/TEST.BIN"));
    assert(!memcmp(disk, saved, sizeof(disk)));
    assert(fat32_rename(NULL, &part, "/TEST.BIN", "/NEW.BIN"));
    assert(fat32_rename(NULL, &part, "/NEW.BIN", "/TEST.BIN"));
    assert(!memcmp(disk, saved, sizeof(disk)));

    /* Same normalized name is a no-op, not a collision with itself. */
    reset();
    assert(fat32_rename(NULL, &part, "/TEST.BIN", "/test.bin"));
    assert(writes == 0 && flushes == 0);
    assert(!memcmp(disk, saved, sizeof(disk)));

    /* Missing source and existing destination must never write. */
    reset();
    assert(!fat32_rename(NULL, &part, "/MISSING.BIN", "/NEW.BIN"));
    assert(writes == 0 && !memcmp(disk, saved, sizeof(disk)));

    for (int i = 0; i <= 10; ++i) {
        reset();
        memcpy(disk[ROOT] + 32, "EXISTS  BIN", 11);
        disk[ROOT][32 + 11] = FAT32_ATTR_ARCHIVE;
        memcpy(expected, disk, sizeof(expected));
        fail_at = i;
        assert(!fat32_rename(NULL, &part, "/TEST.BIN", "/EXISTS.BIN"));
        assert(writes == 0);
        assert(!memcmp(disk, expected, sizeof(expected)));
    }

    /* Every read failure is an error, never "destination absent". */
    for (int i = 1; i <= total; ++i) {
        for (int late = 0; late <= 1; ++late) {
            reset();
            fail_at = i;
            fail_after_write = late;
            assert(!fat32_rename(NULL, &part, "/TEST.BIN", "/NEW.BIN"));
            assert(!memcmp(disk, saved, sizeof(disk)));
        }
    }

    /* Failed restoration leaves one valid name (never a duplicate). */
    reset();
    fail_at = total - 1;
    fail_after_write = stop_writes = 1;
    assert(!fat32_rename(NULL, &part, "/TEST.BIN", "/NEW.BIN"));
    check_entry("/NEW.BIN", "NEW.BIN", 3, sizeof(old_data), FAT32_ATTR_ARCHIVE);
    check_data("/NEW.BIN");
    {
        FAT32_FS fs;
        FAT32_DIR_ENTRY e;
        int missing = -1;
        assert(fat32_mount(&part, &fs));
        assert(!fat32_lookup_ex(&fs, "/TEST.BIN", &e, &missing) && missing == 1);
    }

    reset();
    fail_at = total;
    stop_writes = 1;
    assert(!fat32_rename(NULL, &part, "/TEST.BIN", "/NEW.BIN"));
    check_entry("/NEW.BIN", "NEW.BIN", 3, sizeof(old_data), FAT32_ATTR_ARCHIVE);
    check_data("/NEW.BIN");

    /* Read-only files and directories are rejected without writes. */
    reset();
    disk[ROOT][11] |= FAT32_ATTR_READ_ONLY;
    memcpy(expected, disk, sizeof(expected));
    assert(!fat32_rename(NULL, &part, "/TEST.BIN", "/NEW.BIN"));
    assert(writes == 0 && !memcmp(disk, expected, sizeof(expected)));

    reset();
    disk[ROOT][11] = FAT32_ATTR_DIRECTORY;
    memcpy(expected, disk, sizeof(expected));
    assert(!fat32_rename(NULL, &part, "/TEST.BIN", "/NEW.BIN"));
    assert(writes == 0 && !memcmp(disk, expected, sizeof(expected)));

    /* A short entry with a preceding LFN chain is not patched blindly. */
    reset();
    memset(disk[ROOT], 0, SECTOR);
    memcpy(disk[ROOT] + 32, saved[ROOT], 32);
    disk[ROOT][0] = 0x41;
    disk[ROOT][11] = FAT32_ATTR_LFN;
    disk[ROOT][13] = 0;
    memcpy(expected, disk, sizeof(expected));
    assert(!fat32_rename(NULL, &part, "/TEST.BIN", "/NEW.BIN"));
    assert(writes == 0 && !memcmp(disk, expected, sizeof(expected)));
    check_data("/TEST.BIN");

    printf("PASS: rename I/O faults, collisions, no-op, attributes, read-only, dir, LFN\n");
    return 0;
}
