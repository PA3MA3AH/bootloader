/* make test-fat32-files: host test, no disk access. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/fat32.h"
#include "../kernel/kheap.h"

enum { SECTOR = 512, FAT = 32, STRIDE = 512, ROOT = FAT + 2 * STRIDE,
       TOTAL = ROOT + 65525 };
/* Only the metadata and the first few data clusters should be accessed. */
static uint8_t disk[ROOT + 8][SECTOR], saved[ROOT + 8][SECTOR];
static uint8_t old_data[800], new_data[1200];
static int step, fail_at, fail_after_write, writes, commits, pending_dir;
static int commit_step, dir_step, stop_writes, no_memory;

void *kmalloc(size_t n) { return no_memory ? NULL : malloc(n); }
void kfree(void *p) { free(p); }
void console_printf(CONSOLE *con, const char *fmt, ...) { (void)con; (void)fmt; }

static int read_sector(BLOCK_DEVICE *dev, uint64_t lba, uint32_t n, void *out) {
    (void)dev;
    assert(n == 1 && lba < ROOT + 8);
    if (++step == fail_at) return 0;
    memcpy(out, disk[lba], SECTOR);
    return 1;
}

static int write_sector(BLOCK_DEVICE *dev, uint64_t lba, uint32_t n, const void *buf) {
    (void)dev;
    assert(n == 1 && lba < ROOT + 8);
    /* A subsequent overwrite may reuse the old clusters after commit. */
    if (!commits) assert(lba != ROOT + 1 && lba != ROOT + 3);
    writes++;
    int failed = ++step == fail_at;
    if ((stop_writes && step > fail_at) || (failed && !fail_after_write)) return 0;
    if (lba == ROOT) {
        pending_dir = 1;
        dir_step = step;
    }
    if (!commits && (lba == FAT || lba == FAT + STRIDE)) {
        /* No deallocation of the old chain until the directory is durable. */
        assert(!memcmp((const uint8_t *)buf + 12, saved[lba] + 12, 4));
        assert(!memcmp((const uint8_t *)buf + 20, saved[lba] + 20, 4));
    }
    memcpy(disk[lba], buf, SECTOR);
    return !failed;
}

static int flush(BLOCK_DEVICE *dev) {
    (void)dev;
    if (++step == fail_at) return 0;
    if (pending_dir) {
        commit_step = step;
        pending_dir = 0;
        commits++;
    }
    return 1;
}

static BLOCK_DEVICE_OPS ops = {read_sector, write_sector, flush};
static BLOCK_DEVICE dev = {.present=1, .ops=&ops, .sector_size=SECTOR, .total_sectors=TOTAL};
static PARTITION_INFO part = {.present=1, .parent=&dev, .sector_count=TOTAL};

static void put32(uint8_t *p, uint32_t x) {
    for (unsigned i = 0; i < 4; ++i) p[i] = x >> (8 * i);
}

static void setup(void) {
    uint8_t *boot = disk[0], *entry = disk[ROOT];
    boot[12] = 2;  /* 512 bytes/sector */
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
    entry[26] = 3;
    put32(entry + 28, sizeof(old_data));
    memset(old_data, 0x42, sizeof(old_data));
    memcpy(disk[ROOT + 1], old_data, SECTOR);
    memcpy(disk[ROOT + 3], old_data + SECTOR, sizeof(old_data) - SECTOR);
    for (unsigned i = 0; i < sizeof(new_data); ++i) new_data[i] = i;
    memcpy(saved, disk, sizeof(saved));
}

static void reset(void) {
    memcpy(disk, saved, sizeof(disk));
    step = writes = commits = pending_dir = fail_at = fail_after_write = 0;
    dir_step = commit_step = stop_writes = no_memory = 0;
}

static void check_file(const void *expected, uint32_t size) {
    uint32_t length;
    uint8_t *data;
    assert(fat32_read_file(&part, "/TEST.BIN", &data, &length));
    assert(length == size && (!size || !memcmp(data, expected, size)));
    kfree(data);
}

static int replace(void) {
    return fat32_write_file(NULL, &part, "/TEST.BIN", new_data, sizeof(new_data));
}

static int unlink_test(void) {
    return fat32_delete_file(NULL, &part, "/TEST.BIN");
}

static void check_delete(void) {
    reset();
    assert(unlink_test() && commits == 1);
    int total = step, commit = commit_step, directory = dir_step;
    assert(commit > directory && total > commit);
    for (int i = 1; i <= total; ++i) {
        for (int late = 0; late <= 1; ++late) {
            reset();
            fail_at = i;
            fail_after_write = late;
            assert(unlink_test() == (i > commit) && step >= i);
            if (i <= commit) {
                assert(!memcmp(disk, saved, sizeof(disk)));
                check_file(old_data, sizeof(old_data));
                assert(unlink_test());
            }
            assert(disk[ROOT][0] == 0xe5 && !memcmp(disk[ROOT]+1, saved[ROOT]+1, SECTOR-1));
            assert(!disk[FAT][12] && !disk[FAT][20]);
            assert(!memcmp(disk[FAT], disk[FAT + STRIDE], STRIDE * SECTOR));
            assert(!unlink_test());
        }
    }
    reset();
    fail_at = directory;
    fail_after_write = stop_writes = 1;
    assert(!unlink_test() && !memcmp(saved, disk, ROOT * SECTOR));
    reset();
    fail_at = commit + 1;
    stop_writes = 1;
    assert(unlink_test() && disk[ROOT][0] == 0xe5 && !memcmp(saved, disk, ROOT * SECTOR));
    reset();
    disk[FAT + STRIDE][12] = 7;
    assert(!unlink_test() && !writes);
    reset();
    disk[ROOT][26] = 2;
    put32(disk[ROOT] + 28, 1);
    assert(!unlink_test() && !writes);
    reset();
    disk[ROOT][11] |= FAT32_ATTR_READ_ONLY;
    assert(!unlink_test() && !writes);
    reset();
    memcpy(disk[ROOT] + 32, disk[ROOT], 32);
    disk[ROOT][0] = 0x41;
    disk[ROOT][11] = FAT32_ATTR_LFN;
    assert(!unlink_test() && !writes);
    reset();
    disk[ROOT][26] = 0;
    put32(disk[ROOT] + 28, 0);
    assert(unlink_test() && writes == 1 && commits == 1);
    printf("PASS: delete, %d I/O points, rollback, cleanup, mirrors, LFN, read-only, empty\n", total);
}

int main(void) {
    setup();
    check_delete();
    reset();
    assert(replace());
    int total = step, committed = commit_step, directory = dir_step;
    assert(commits == 1 && directory && committed > directory);
    check_file(new_data, sizeof(new_data));
    assert(!memcmp(disk[FAT], disk[FAT + STRIDE], SECTOR));
    assert(!disk[FAT][12] && !disk[FAT][20]);

    for (int i = 1; i <= total; ++i) {
        for (int late = 0; late <= 1; ++late) {
            reset();
            fail_at = i;
            fail_after_write = late;
            int ok = replace();
            assert(step >= i && ok == (i > committed));
            if (ok) {
                check_file(new_data, sizeof(new_data));
            } else {
                check_file(old_data, sizeof(old_data));
                assert(!memcmp(saved, disk, (ROOT + 1) * SECTOR));
            }
        }
    }
    reset();
    fail_at = directory;
    fail_after_write = stop_writes = 1; /* Directory changed, restoration fails. */
    assert(!replace());
    check_file(new_data, sizeof(new_data));
    assert(disk[FAT][12] == 5 && disk[FAT][20] == (FAT32_CLUSTER_EOC & 255));

    reset();
    for (int i = FAT; i < ROOT; ++i) memset(disk[i], 0xff, SECTOR);
    for (int i = FAT; i < ROOT; i += STRIDE) {
        put32(disk[i] + 12, 5);
        put32(disk[i] + 16, 0); /* Only one free cluster. */
    }
    assert(!replace() && !writes);
    check_file(old_data, sizeof(old_data));
    reset();
    no_memory = 1;
    assert(!replace() && !writes);
    reset();
    put32(disk[FAT] + 20, 0); /* Corrupt chain overlaps free space. */
    assert(!replace() && !writes);
    reset();
    assert(fat32_write_file(NULL, &part, "/TEST.BIN", NULL, 0));
    check_file(NULL, 0);
    assert(replace());
    check_file(new_data, sizeof(new_data));
    printf("PASS: %d I/O points, uncertain commit, space, memory, broken chain, truncate/refill\n", total);
}
