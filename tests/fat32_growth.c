/* make test-fat32-growth: two FAT mirrors, a write cache, and injected I/O failures. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/fat32.h"
#include "../kernel/kheap.h"

void *kmalloc(size_t n) { return malloc(n); }
void kfree(void *ptr) { free(ptr); }

enum { SIZE = 512, FAT = 32, STRIDE = 512, ROOT = FAT + 2 * STRIDE,
       COUNT = 65525, FRESH = 4, FAR = 130, MAX_SPC = 4 };
typedef uint8_t Image[ROOT + FAR * MAX_SPC][SIZE];
static Image disk, original, durable;
static unsigned spc, tail, step, fail, second_fail, writes, committed;
static int late, second_late, warning;
static CONSOLE con;

void console_printf(CONSOLE *c, const char *fmt, ...) {
    assert(c == &con);
    if (strstr(fmt, "check filesystem")) warning = 1;
}

static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = v >> (8 * i);
}

static uint32_t get32(const uint8_t *p) {
    uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i) v |= (uint32_t)p[i] << (8 * i);
    return v;
}

static unsigned data_lba(unsigned cluster) { return ROOT + (cluster - 2) * spc; }
static unsigned fat_lba(unsigned copy, unsigned cluster) {
    return FAT + STRIDE * copy + cluster / 128;
}
static uint8_t *entry(Image img, unsigned copy, unsigned cluster) {
    return img[fat_lba(copy, cluster)] + (cluster % 128) * 4;
}
static void check_cluster(Image img) {
    uint8_t expected[SIZE] = "NEW     BIN";
    expected[11] = FAT32_ATTR_ARCHIVE;
    for (unsigned i = 0; i < spc; ++i) {
        assert(!memcmp(img[data_lba(FRESH) + i], expected, SIZE));
        memset(expected, 0, SIZE);
    }
}

static int failed(void) {
    ++step;
    return step == fail || step == second_fail;
}

static int read_sector(BLOCK_DEVICE *dev, uint64_t lba, uint32_t n, void *out) {
    (void)dev;
    assert(n == 1 && lba < sizeof(disk) / SIZE);
    if (failed()) return 0;
    memcpy(out, disk[lba], SIZE);
    return 1;
}

static int write_sector(BLOCK_DEVICE *dev, uint64_t lba, uint32_t n, const void *buf) {
    (void)dev;
    assert(n == 1 && lba < sizeof(disk) / SIZE);
    ++writes;
    const uint8_t *p = buf;
    if (lba == 1 || lba == 7) {
        assert(committed); /* FSInfo is only a post-commit cache. */
    } else if (lba == ROOT) {
        assert(disk[ROOT][32] == 0xe5 && !memcmp(p + 32, "NEW     BIN", 11));
    } else if (lba >= ROOT) {
        assert(lba >= data_lba(FRESH) && lba < data_lba(FRESH) + spc);
        assert(!committed);
    } else {
        unsigned copy = lba >= FAT + STRIDE;
        assert(lba == fat_lba(copy, FRESH) || lba == fat_lba(copy, tail));
        if (lba == fat_lba(copy, tail) &&
            (get32(p + (tail % 128) * 4) & FAT32_CLUSTER_MASK) == FRESH) {
            check_cluster(durable);
            for (unsigned i = 0; i < 2; ++i)
                assert((get32(entry(durable, i, FRESH)) & FAT32_CLUSTER_MASK) >= FAT32_CLUSTER_EOC);
        }
        if (lba == fat_lba(copy, FRESH) && !(get32(p + FRESH * 4) & FAT32_CLUSTER_MASK)) {
            for (unsigned i = 0; i < 2; ++i) {
                assert(!memcmp(entry(durable, i, tail), entry(original, i, tail), 4));
                assert(!memcmp(entry(disk, i, tail), entry(original, i, tail), 4));
            }
        }
    }
    int error = failed();
    if (!error || (step == second_fail ? second_late : late)) memcpy(disk[lba], buf, SIZE);
    return !error;
}

static int flush(BLOCK_DEVICE *dev) {
    (void)dev;
    int error = failed();
    if (!error || (step == second_fail ? second_late : late)) memcpy(durable, disk, sizeof(disk));
    if (!error && !committed &&
        (get32(entry(durable, 0, tail)) & FAT32_CLUSTER_MASK) == FRESH) {
        assert((get32(entry(durable, 1, tail)) & FAT32_CLUSTER_MASK) == FRESH);
        committed = step;
    }
    return !error;
}

static BLOCK_DEVICE_OPS ops = {read_sector, write_sector, flush};
static BLOCK_DEVICE dev = {.present=1, .sector_size=SIZE, .ops=&ops};
static PARTITION_INFO part = {.present=1, .parent=&dev};

static void fill(unsigned cluster) {
    for (unsigned s = 0; s < spc; ++s) {
        for (unsigned j = 0; j < 16; ++j) {
            uint8_t *p = original[data_lba(cluster) + s] + j * 32;
            char name[12];
            snprintf(name, sizeof(name), "%08XBIN", cluster * 256 + 16 * s + j);
            memcpy(p, name, 11);
            p[11] = FAT32_ATTR_ARCHIVE;
        }
    }
}

static void seed(unsigned last, unsigned sectors) {
    memset(original, 0, sizeof(original));
    spc = sectors;
    tail = last;
    dev.total_sectors = part.sector_count = ROOT + COUNT * spc;
    uint8_t *b = original[0];
    b[12] = 2; b[13] = spc; b[14] = FAT; b[16] = 2;
    put32(b + 32, part.sector_count);
    put32(b + 36, STRIDE);
    put32(b + 44, 2);
    b[48] = 1; b[50] = 6;
    b[510] = 0x55; b[511] = 0xaa;
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t *info = original[1 + i * 6];
        put32(info, 0x41615252);
        put32(info + 484, 0x61417272);
        put32(info + 488, COUNT - (tail == 2 ? 2 : 3));
        put32(info + 508, 0xaa550000);
        memset(original[fat_lba(i, 0)], 0xff, 16);
        put32(entry(original, i, 2), tail);
        put32(entry(original, i, tail), 0xafffffff); /* Preserve noncanonical EOC. */
        put32(entry(original, i, FRESH), 0xb0000000);
    }
    fill(2);
    if (tail != 2) fill(tail);
    original[ROOT][26] = 3;
    put32(original[ROOT] + 28, 4);
    memcpy(original[data_lba(3)], "data", 4);
    for (unsigned s = 0; s < spc; ++s) memset(original[data_lba(FRESH) + s], 0xa5, SIZE);
}

static void reset(unsigned at, int after) {
    memcpy(disk, original, sizeof(disk));
    memcpy(durable, original, sizeof(durable));
    fail = at;
    late = after;
    step = writes = committed = second_fail = warning = 0;
}

static int create(void) { return fat32_create_file(&con, &part, "/NEW.BIN"); }

static void verify(int success) {
    FAT32_FS fs;
    FAT32_DIR_ENTRY e;
    int missing;
    assert(fat32_mount(&part, &fs));
    assert(fat32_lookup_ex(&fs, "/NEW.BIN", &e, &missing) == success);
    assert(missing == !success);
    assert(!memcmp(disk[ROOT], original[ROOT], 2 * spc * SIZE));
    if (tail != 2) assert(!memcmp(disk[data_lba(tail)], original[data_lba(tail)], spc * SIZE));
    if (!success) {
        assert(!memcmp(disk, original, ROOT * SIZE));
        assert(!memcmp(durable, original, ROOT * SIZE));
        return;
    }
    assert(!e.size && !e.first_cluster && e.attr == FAT32_ATTR_ARCHIVE);
    check_cluster(durable);
    assert(!memcmp(disk[FAT], disk[FAT + STRIDE], STRIDE * SIZE));
    assert(!memcmp(durable[FAT], disk[FAT], 2 * STRIDE * SIZE));
    assert(get32(entry(disk, 0, tail)) == (0xa0000000U | FRESH));
    assert(get32(entry(disk, 0, FRESH)) == (0xb0000000U | FAT32_CLUSTER_EOC));
}

static void exercise(unsigned last, unsigned sectors) {
    seed(last, sectors);
    reset(0, 0);
    assert(create() && committed);
    unsigned total = step, commit = committed;
    verify(1);
    for (unsigned i = 1; i <= 7; i += 6)
        assert(get32(durable[i] + 488) + 1 == get32(original[i] + 488));
    unsigned prior = writes;
    assert(!create() && fat32_touch_file(&part, "new.bin") && writes == prior);

    for (unsigned i = 1; i <= total; ++i) {
        for (int after = 0; after <= 1; ++after) {
            reset(i, after);
            int ok = create();
            assert(step >= i && ok == (i > commit) && !warning);
            verify(ok);
            if (!ok) {
                assert(fat32_touch_file(&part, "new.bin"));
                verify(1);
            }
        }
    }
    /* A failed link flush may already be durable. Fail each operation of
     * the recovery sequence too. Never free a possibly referenced cluster. */
    reset(commit, 1);
    assert(!create());
    unsigned end = step;
    assert(end == commit + 6);
    for (unsigned i = commit + 1; i <= end; ++i) {
        for (second_late = 0; second_late <= 1; ++second_late) {
            reset(commit, 1);
            second_fail = i;
            assert(!create() && warning);
            if (i <= commit + 3) {
                for (unsigned j = 0; j < 2; ++j)
                    assert((get32(entry(disk, j, FRESH)) & FAT32_CLUSTER_MASK) >= FAT32_CLUSTER_EOC);
            }
        }
    }
    reset(0, 0);
    entry(disk, 1, tail)[0] = 0;
    assert(!create() && !writes);
    reset(0, 0);
    entry(disk, 1, FRESH)[0] = 5;
    assert(!create() && !writes);
    printf("PASS: FAT32 growth tail=%u spc=%u, %u I/O points, %u rollback points\n",
           tail, spc, total, end - commit);
}

int main(void) {
    exercise(2, 1);
    exercise(FAR, MAX_SPC);
    seed(2, 1);
    reset(0, 0);
    memset(disk[FAT], 0xff, 2 * STRIDE * SIZE);
    assert(!create() && !writes);
    reset(0, 0);
    put32(entry(disk, 0, 2), 2);
    assert(!create() && !writes);
    reset(0, 0);
    disk[ROOT][32] = 0xe5;
    assert(create() && !memcmp(disk[ROOT] + 32, "NEW     BIN", 11));
    assert(!memcmp(disk, original, ROOT * SIZE));
    puts("PASS: no space, broken chain, deleted slot reuse");
}
