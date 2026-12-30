/* Host test for FAT32 long file names (UTF-8, aliases, chains, rename/delete). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/fat32.h"
#include "../kernel/kheap.h"

enum { SECTOR = 512, FAT = 32, STRIDE = 512, ROOT = FAT + 2 * STRIDE,
       TOTAL = ROOT + 65525, DATA = 96 };
static uint8_t disk[ROOT + DATA][SECTOR];
static unsigned io_step, fail_step;
static int fail_late;
static BLOCK_DEVICE dev = {.present = 1, .sector_size = SECTOR, .total_sectors = TOTAL};
static PARTITION_INFO part = {.present = 1, .name = "sd0p1", .parent = &dev,
                              .sector_count = TOTAL};

void *kmalloc(size_t n) { return malloc(n); }
void kfree(void *p) { free(p); }
void console_printf(CONSOLE *con, const char *fmt, ...) { (void)con; (void)fmt; }

int partition_read(PARTITION_INFO *p, uint64_t lba, uint32_t n, void *out) {
    assert(p == &part && n == 1 && lba < ROOT + DATA);
    if (++io_step == fail_step) return 0;
    memcpy(out, disk[lba], SECTOR);
    return 1;
}
int partition_write(PARTITION_INFO *p, uint64_t lba, uint32_t n, const void *buf) {
    assert(p == &part && n == 1 && lba < ROOT + DATA);
    int failed = ++io_step == fail_step;
    if (failed && !fail_late) return 0;
    memcpy(disk[lba], buf, SECTOR);
    return !failed;
}
int block_flush(BLOCK_DEVICE *d) { assert(d == &dev); return ++io_step != fail_step; }

static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static void fat_set(uint32_t cluster, uint32_t value) {
    for (unsigned copy = 0; copy < 2; ++copy) {
        uint8_t *s = disk[FAT + copy * STRIDE + cluster / 128];
        put32(s + (cluster % 128) * 4, value);
    }
}

static void setup(void) {
    memset(disk, 0, sizeof(disk));
    uint8_t *b = disk[0];
    b[12] = 2; b[13] = 1; b[14] = FAT; b[16] = 2;
    put32(b + 32, TOTAL);
    put32(b + 36, STRIDE);
    put32(b + 44, 2);
    b[510] = 0x55; b[511] = 0xaa;
    for (unsigned copy = 0; copy < 2; ++copy)
        memset(disk[FAT + copy * STRIDE], 0xff, 12);
    fat_set(2, FAT32_CLUSTER_EOC);
}

static void check_file(const char *path, const char *data, uint32_t size) {
    uint8_t *buf = NULL;
    uint32_t got = 0;
    assert(fat32_read_file(&part, path, &buf, &got));
    assert(got == size && (!size || !memcmp(buf, data, size)));
    kfree(buf);
}

static void check_missing(const char *path) {
    FAT32_FS fs;
    FAT32_DIR_ENTRY e;
    assert(fat32_mount(&part, &fs));
    if (fat32_lookup(&fs, path, &e)) {
        fprintf(stderr, "check_missing: found '%s' as '%s'\n", path, e.name);
        assert(0);
    }
}

static void list_has(const char *path, const char *name, int expect) {
    FAT32_FS fs;
    FAT32_DIR_ENTRY dir;
    assert(fat32_mount(&part, &fs));
    assert(fat32_lookup(&fs, path, &dir) && dir.is_dir);
    int found = 0;
    for (uint32_t i = 0;; ++i) {
        FAT32_DIR_ENTRY e;
        int st = fat32_readdir(&fs, dir.first_cluster, i, &e);
        assert(st >= 0);
        if (!st) break;
        if (!strcmp(e.name, name)) { found = 1; break; }
    }
    assert(found == expect);
}

static void test_fragmented_rename(void) {
    /* Directory 2 -> 6 has 18 slots after the last file. The 21-slot name
     * must grow the chain without touching file data in clusters 3..5. */
    setup();
    assert(fat32_create_file(NULL, &part, "/old.txt"));
    char payload[3 * SECTOR];
    memset(payload, 'z', sizeof(payload));
    assert(fat32_write_file(NULL, &part, "/old.txt", payload, sizeof(payload)));
    for (unsigned i = 1; i < 14; ++i) {
        char path[16];
        snprintf(path, sizeof(path), "/f%u", i);
        assert(fat32_create_file(NULL, &part, path));
    }
    fat_set(2, 6);
    fat_set(6, FAT32_CLUSTER_EOC);
    memset(disk[ROOT + 4], 0x55, SECTOR);
    char name[257] = "/";
    memset(name + 1, 'B', 255);
    name[256] = 0;
    static uint8_t original[sizeof(disk)];
    memcpy(original, disk, sizeof(disk));
    io_step = 0;
    assert(fat32_rename(NULL, &part, "/old.txt", name));
    unsigned steps = io_step;
    check_file(name, payload, sizeof(payload));
    check_missing("/old.txt");
    assert(disk[FAT][6 * 4] == 7 && disk[FAT][8 * 4] == 0);
    assert(!memcmp(disk[FAT], disk[FAT + STRIDE], SECTOR));
    for (int late = 0; late <= 1; ++late) {
        fail_late = late;
        for (unsigned step = 1; step <= steps; ++step) {
            memcpy(disk, original, sizeof(disk));
            io_step = 0;
            fail_step = step;
            assert(!fat32_rename(NULL, &part, "/old.txt", name));
            fail_step = 0;
            assert(!memcmp(disk, original, sizeof(disk)));
            check_file("/old.txt", payload, sizeof(payload));
            check_missing(name);
        }
    }
    disk[FAT + STRIDE][7 * 4] = 0xff;
    assert(!fat32_rename(NULL, &part, "/old.txt", name));
    disk[FAT + STRIDE][7 * 4] = 0;
    assert(!memcmp(disk, original, sizeof(disk)));
    printf("PASS: fragmented LFN rename, %u I/O points, rollback and FAT mirrors\n", steps);
}

int main(void) {
    test_fragmented_rename();
    /* Simulate a foreign writer preserving mixed case in a single LFN slot. */
    setup();
    assert(fat32_create_file(NULL, &part, "/Mix Case.txt"));
    disk[ROOT][7] = 'T';
    list_has("/", "MixTCase.txt", 1);
    assert(!fat32_create_file(NULL, &part, "/mixtcase.txt"));
    assert(!fat32_mkdir(NULL, &part, "/MIXTCASE.TXT"));
    assert(fat32_touch_file(&part, "/mixtcase.txt"));
    assert(fat32_rename(NULL, &part, "/MixTCase.txt", "/MIX_CA~1.TXT"));
    check_missing("/MixTCase.txt");
    list_has("/", "MIX_CA~1.TXT", 1);
    setup();
    FAT32_FS fs;
    assert(fat32_mount(&part, &fs));

    const char *cyr = "/\xD0\x94\xD0\xBB\xD0\xB8\xD0\xBD\xD0\xBD\xD0\xBE\xD0\xB5 "
                      "\xD0\xB8\xD0\xBC\xD1\x8F \xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB\xD0\xB0.txt";
    assert(fat32_create_file(NULL, &part, cyr));
    assert(fat32_write_file(NULL, &part, cyr, "cyrillic", 8));
    check_file(cyr, "cyrillic", 8);
    {
        FAT32_DIR_ENTRY ci;
        assert(fat32_lookup(&fs, "/\xD0\x94\xD0\xBB\xD0\xB8\xD0\xBD\xD0\xBD\xD0\xBE\xD0\xB5 \xD0\x98\xD0\x9C\xD0\xAF "
                              "\xD0\xA4\xD0\x90\xD0\x99\xD0\x9B\xD0\x90.TXT", &ci));
    }
    FAT32_DIR_ENTRY e;
    assert(fat32_lookup(&fs, cyr, &e) && !strcmp(e.name, cyr + 1) && !e.is_dir);

    /* Alias collision between long names sharing the same first characters. */
    assert(fat32_create_file(NULL, &part, "/Long File Name One.txt"));
    assert(fat32_create_file(NULL, &part, "/Long File Name Two.txt"));
    assert(fat32_write_file(NULL, &part, "/Long File Name One.txt", "one", 3));
    assert(fat32_write_file(NULL, &part, "/Long File Name Two.txt", "two", 3));
    check_file("/Long File Name One.txt", "one", 3);
    check_file("/Long File Name Two.txt", "two", 3);
    check_file("/LONG_F~1.TXT", "one", 3);
    check_file("/LONG_F~2.TXT", "two", 3);
    assert(!fat32_create_file(NULL, &part, "/long file name two.TXT"));
    assert(fat32_touch_file(&part, "/LONG FILE NAME TWO.TXT"));
    assert(fat32_touch_file(&part, "/Long File Name One.txt"));
    assert(fat32_create_file(NULL, &part, "/SHORT.TXT"));
    check_file("/SHORT.TXT", "", 0);
    list_has("/", cyr + 1, 1);
    list_has("/", "Long File Name Two.txt", 1);
    list_has("/", "SHORT.TXT", 1);

    /* Invalid characters and overlong components are rejected. */
    assert(!fat32_create_file(NULL, &part, "/bad?name.txt"));
    assert(!fat32_create_file(NULL, &part, "/bad:name.txt"));
    assert(!fat32_create_file(NULL, &part, "/bad."));
    assert(!fat32_create_file(NULL, &part, "/bad "));
    assert(!fat32_create_file(NULL, &part, "/bad\xc0\xaf"));
    assert(!fat32_create_file(NULL, &part, "/bad\xed\xa0\x80"));
    assert(!fat32_create_file(NULL, &part, "/bad\xf0\x9f"));
    assert(fat32_create_file(NULL, &part, "/123456789012🚀.txt"));
    list_has("/", "123456789012🚀.txt", 1);
    assert(fat32_delete_file(NULL, &part, "/123456789012🚀.txt"));
    char bad[300];
    bad[0] = '/';
    memset(bad + 1, 'X', 256);
    bad[257] = '\0';
    assert(!fat32_create_file(NULL, &part, bad));

    /* Rename long -> short removes LFN chain; short -> long grows one. */
    assert(fat32_create_file(NULL, &part, "/A Long Name.txt"));
    assert(fat32_write_file(NULL, &part, "/A Long Name.txt", "r", 1));
    assert(fat32_rename(NULL, &part, "/A Long Name.txt", "/FINAL.TXT"));
    check_missing("/A Long Name.txt");
    check_file("/FINAL.TXT", "r", 1);
    list_has("/", "FINAL.TXT", 1);
    list_has("/", "A Long Name.txt", 0);
    assert(fat32_rename(NULL, &part, "/FINAL.TXT", "/Very Long Renamed Name.txt"));
    check_missing("/FINAL.TXT");
    check_file("/Very Long Renamed Name.txt", "r", 1);

    /* Rename long -> longer and long -> shorter long, same and new chain sizes. */
    assert(fat32_rename(NULL, &part, "/Very Long Renamed Name.txt",
                        "/This Is A Much Much Longer Renamed Name For Testing.txt"));
    check_file("/This Is A Much Much Longer Renamed Name For Testing.txt", "r", 1);
    assert(fat32_rename(NULL, &part, "/This Is A Much Much Longer Renamed Name For Testing.txt",
                        "/Short Long.txt"));
    check_file("/Short Long.txt", "r", 1);
    assert(fat32_rename(NULL, &part, "/Short Long.txt", "/Short Long.txt"));
    assert(!fat32_rename(NULL, &part, "/Short Long.txt", "/SHORT.TXT"));
    assert(fat32_rename(NULL, &part, "/Little file.txt", "/Little file.txt") == 0);

    /* Long directory name and a long file inside it. */
    const char *dir = "/\xD0\x9A\xD0\xB0\xD1\x82\xD0\xB0\xD0\xBB\xD0\xBE\xD0\xB3 "
                      "\xD1\x81 \xD0\xB4\xD0\xBB\xD0\xB8\xD0\xBD\xD0\xBD\xD1\x8B\xD0\xBC "
                      "\xD0\xB8\xD0\xBC\xD0\xB5\xD0\xBD\xD0\xB5\xD0\xBC";
    assert(fat32_mkdir(NULL, &part, dir));
    assert(fat32_lookup(&fs, dir, &e) && e.is_dir);
    char inner[512];
    snprintf(inner, sizeof(inner), "%s/%s", dir,
             "\xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB \xD1\x81 \xD0\xBF\xD1\x80\xD0\xBE\xD0\xB1\xD0\xB5\xD0\xBB\xD0\xB0\xD0\xBC\xD0\xB8.txt");
    assert(fat32_create_file(NULL, &part, inner));
    assert(fat32_write_file(NULL, &part, inner, "inside", 6));
    check_file(inner, "inside", 6);
    list_has(dir, strrchr(inner, '/') + 1, 1);
    assert(!fat32_rmdir(NULL, &part, dir));
    assert(fat32_delete_file(NULL, &part, inner));
    check_missing(inner);
    assert(fat32_rmdir(NULL, &part, dir));
    check_missing(dir);

    /* Maximum-length 255-character name needs 20 LFN slots and directory
     * growth when the directory cluster only has 16 entries. */
    assert(fat32_mkdir(NULL, &part, "/Max Name Directory"));
    char maxpath[300], maxname[256];
    memset(maxname, 'A', 255);
    maxname[255] = '\0';
    snprintf(maxpath, sizeof(maxpath), "/Max Name Directory/%s", maxname);
    assert(fat32_create_file(NULL, &part, maxpath));
    assert(fat32_write_file(NULL, &part, maxpath, "max", 3));
    check_file(maxpath, "max", 3);
    FAT32_DIR_ENTRY max_dir, max_file;
    assert(fat32_lookup(&fs, "/Max Name Directory", &max_dir) && max_dir.is_dir);
    assert(fat32_lookup(&fs, maxpath, &max_file));
    assert(strlen(max_file.name) == 255 && !strcmp(max_file.name, maxname));
    list_has("/Max Name Directory", maxname, 1);
    assert(fat32_rename(NULL, &part, maxpath,
                        "/Max Name Directory/\xD0\x9C\xD0\xB0\xD0\xBA\xD1\x81\xD0\xB8"
                        "\xD0\xBC\xD0\xB0\xD0\xBB\xD1\x8C\xD0\xBD\xD0\xBE\xD0\xB5"
                        "\xD0\xB5 \xD0\xB8\xD0\xBC\xD1\x8F.txt"));
    check_file("/Max Name Directory/\xD0\x9C\xD0\xB0\xD0\xBA\xD1\x81\xD0\xB8"
               "\xD0\xBC\xD0\xB0\xD0\xBB\xD1\x8C\xD0\xBD\xD0\xBE\xD0\xB5"
               "\xD0\xB5 \xD0\xB8\xD0\xBC\xD1\x8F.txt", "max", 3);
    assert(fat32_delete_file(NULL, &part,
               "/Max Name Directory/\xD0\x9C\xD0\xB0\xD0\xBA\xD1\x81\xD0\xB8"
               "\xD0\xBC\xD0\xB0\xD0\xBB\xD1\x8C\xD0\xBD\xD0\xBE\xD0\xB5"
               "\xD0\xB5 \xD0\xB8\xD0\xBC\xD1\x8F.txt"));
    assert(fat32_rmdir(NULL, &part, "/Max Name Directory"));

    /* Delete long files and verify the aliases disappear too. */
    assert(fat32_delete_file(NULL, &part, "/Long File Name One.txt"));
    check_missing("/Long File Name One.txt");
    check_missing("/LONG_F~1.TXT");
    list_has("/", "Long File Name One.txt", 0);
    assert(fat32_delete_file(NULL, &part, "/Long File Name Two.txt"));
    assert(fat32_delete_file(NULL, &part, cyr));

    puts("PASS: FAT32 LFN UTF-8, aliases, readdir, mkdir, rename, delete, growth");
    return 0;
}
