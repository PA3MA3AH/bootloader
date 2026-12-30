/* make test-cfe: exercise the editor and real FAT32 code on an in-memory disk. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/cfe.c"

enum { FAT = 32, STRIDE = 512, ROOT = FAT + 2 * STRIDE, TOTAL = ROOT + 65525 };
static uint8_t disk[ROOT + 300][512];
static BLOCK_DEVICE dev = {.present = 1, .sector_size = 512};
static PARTITION_INFO part = {.present = 1, .parent = &dev, .sector_count = TOTAL};
static CONSOLE con = {.rows = 25, .cols = 80};
static int live, fail_alloc, reads, fail_read, writes, fail_write;

void *krealloc(void *ptr, size_t n) {
    if (fail_alloc && !--fail_alloc) return NULL;
    if (!ptr) ++live;
    void *result = realloc(ptr, n);
    assert(result);
    return result;
}
void *kmalloc(size_t n) { return krealloc(NULL, n); }
void kfree(void *p) { if (p) --live; free(p); }
void console_printf(CONSOLE *c, const char *fmt, ...) { (void)c; (void)fmt; }
int partition_read(PARTITION_INFO *p, uint64_t lba, uint32_t n, void *out) {
    assert(p == &part && n == 1 && lba < ROOT + 300);
    if (++reads == fail_read) return 0;
    memcpy(out, disk[lba], 512);
    return 1;
}
int partition_write(PARTITION_INFO *p, uint64_t lba, uint32_t n, const void *buf) {
    assert(p == &part && n == 1 && lba < ROOT + 300);
    if (++writes == fail_write) return 0;
    memcpy(disk[lba], buf, 512);
    return 1;
}
int block_flush(BLOCK_DEVICE *d) { return d == &dev; }

static void put32(uint8_t *p, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) p[i] = n >> (8 * i);
}

static void seed(const char *text, uint32_t size) {
    cfe_free_all();
    assert(!live);
    memset(disk, 0, sizeof(disk));
    uint8_t *b = disk[0];
    b[12] = 2;
    b[13] = 1;
    b[14] = FAT;
    b[16] = 2;
    put32(b + 32, TOTAL);
    put32(b + 36, STRIDE);
    put32(b + 44, 2);
    b[510] = 0x55;
    b[511] = 0xaa;
    for (int i = FAT; i < ROOT; i += STRIDE) memset(disk[i], 255, 12);
    fail_alloc = fail_read = fail_write = 0;
    g_con = &con;
    g_part = &part;
    strcpy(g_filename, "TEST.TXT");
    if (text) {
        assert(fat32_create_file(NULL, &part, g_filename));
        assert(fat32_write_file(NULL, &part, g_filename, text, size));
    }
    reads = writes = 0;
    g_running = 1;
    g_mode = CFE_MODE_WRITE;
    g_cfg = (CFE_CONFIG){0};
    g_cursor_line = g_cursor_col = g_scroll_top = g_top_col = 0;
}

static void expect(const char *text, uint32_t size) {
    uint8_t *buf;
    uint32_t n;
    assert(fat32_read_file(&part, g_filename, &buf, &n));
    assert(n == size && !memcmp(buf, text, n));
    kfree(buf);
}

static void reject(void) {
    assert(!cfe_load_file() && !g_line_count && !live && g_status_msg[0]);
    assert(!cfe_save_file() && !writes);
}

static void keys(const char *s) {
    while (*s) cfe_handle_key(*s++);
}

int main(void) {
    static char data[CFE_MAX_LINE_LEN + 2];
    memset(data, 'B', sizeof(data));
    seed(data, 800);
    assert(cfe_load_file() && g_lines[0].len == 800);
    int total_reads = reads;
    assert(cfe_save_file() && !writes);
    expect(data, 800);
    keys("x\x13");
    data[0] = 'x';
    expect(data, 801);
    for (int i = 1; i <= total_reads; ++i) {
        seed(data, 800);
        fail_read = i;
        reject();
        expect(data, 800);
    }
    for (int i = 1; i <= 4; ++i) {
        seed("a\nb\nc", 5);
        fail_alloc = i;
        reject();
        expect("a\nb\nc", 5);
    }
    const char *cases[] = {"", "x", "\n", "\n\n", "a\tb\r\nZ\n\nlast", "a\r\nb\r\n"};
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        seed(cases[i], strlen(cases[i]));
        assert(cfe_load_file());
        keys("x\b\x13"); /* force serialization even though content is unchanged */
        assert(!g_dirty);
        expect(cases[i], strlen(cases[i]));
    }
    seed(data, CFE_MAX_LINE_LEN + 1);
    reject();
    data[CFE_MAX_LINE_LEN] = '\n';
    seed(data, sizeof(data));
    assert(cfe_load_file());
    keys("x");
    assert(!g_dirty && g_status_msg[0]);
    cfe_move_cursor(1, 0);
    keys("\b");
    assert(!g_dirty && g_line_count == 2 && g_lines[1].len == 1);
    expect(data, sizeof(data));
    memset(data, '\n', CFE_MAX_LINES);
    seed(data, CFE_MAX_LINES);
    reject();
    seed(data, CFE_MAX_LINES - 1);
    assert(cfe_load_file());
    keys("\n");
    assert(g_line_count == CFE_MAX_LINES && !g_dirty);
    cfe_move_cursor(9999, 0);
    assert(g_cursor_line == CFE_MAX_LINES - 1);

    seed("1234567890123456789012345678901\nZ", 33);
    assert(cfe_load_file());
    fail_alloc = 1;
    keys("x");
    assert(!g_dirty && g_lines[0].len == 31);
    fail_alloc = 1;
    keys("\n");
    assert(!g_dirty && g_line_count == 2);
    cfe_move_cursor(1, 0);
    fail_alloc = 1;
    keys("\b");
    assert(!g_dirty && g_line_count == 2 && g_lines[1].data[0] == 'Z');
    keys("\b\n\b\x13");
    expect("1234567890123456789012345678901Z", 32);

    seed("abc", 3);
    assert(cfe_load_file());
    assert(cfe_splice(&g_lines[0], 0, 1, "long", 4));
    fail_alloc = 1;
    keys("\x13");
    assert(g_dirty && !writes);
    g_cfg.vim_preset = 1;
    fail_write = 1;
    keys("\x13");
    assert(g_dirty && g_running);
    expect("abc", 3);
    fail_write = writes + 1;
    keys(":wq\n");
    assert(g_dirty && g_running && g_mode == CFE_MODE_NORMAL);
    keys(":q\n");
    assert(g_running);
    g_cfg.keybind_count = 1;
    g_cfg.keybinds[0] = (CFE_KEYBIND){"sq", CFE_CMD_SAVE_QUIT};
    g_mode = CFE_MODE_CMD;
    g_cmd_pos = 0;
    fail_write = writes + 1;
    keys("sq\n");
    assert(g_dirty && g_running && g_mode == CFE_MODE_WRITE);
    expect("abc", 3);
    cfe_handle_key((char)KEY_ESCAPE);
    keys(":wq\n");
    assert(!g_running && !g_dirty);
    expect("longbc", 6);

    seed(NULL, 0);
    strcpy(g_filename, "BAD/FILE.TXT");
    reject();
    strcpy(g_filename, "NEW.TXT");
    assert(cfe_load_file() && g_new_file && !writes);
    keys("x\x18");
    assert(g_running && g_confirm_quit);
    keys("\x11");
    assert(!g_running && !writes);
    seed(NULL, 0);
    assert(cfe_load_file() && g_new_file);
    assert(fat32_create_file(NULL, &part, g_filename));
    assert(fat32_write_file(NULL, &part, g_filename, "other", 5));
    keys("x\x13");
    assert(g_dirty && g_new_file);
    expect("other", 5);
    seed(NULL, 0);
    assert(cfe_load_file() && cfe_save_file() && !g_new_file);
    int create_writes = writes;
    expect("", 0);
    keys("new\x13\x18");
    assert(!g_running);
    expect("new", 3);

    seed(NULL, 0);
    assert(cfe_load_file() && g_new_file);
    fail_write = create_writes + 1;
    keys("retry\x13");
    assert(g_running && g_dirty && !g_new_file);
    expect("", 0);
    keys("\x13");
    assert(!g_dirty);
    expect("retry", 5);

    /* A full directory needs a successful end-of-chain read to prove absence. */
    seed(NULL, 0);
    for (int i = 0; i < 512; i += 32) disk[ROOT][i] = 0xe5;
    fail_read = 3;
    reject();
    assert(cfe_load_file() && g_new_file && !writes);
    cfe_free_all();
    assert(!live);
    printf("PASS: CFE long lines, exact EOL/tabs, %d read failures, OOM, editing, save/quit and new files\n",
           total_reads);
}
