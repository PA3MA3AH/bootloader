/* make test-sync: real kernel tasks, IRQ0, VFS and FAT32 on a RAM disk. */
#include "../kernel/fat32.h"
#include "../kernel/interrupts.h"
#include "../kernel/io.h"
#include "../kernel/kheap.h"
#include "../kernel/pmm.h"
#include "../kernel/storage.h"
#include "../kernel/sync.h"
#include "../kernel/vfs.h"

static _Noreturn void finish(const char *msg, uint8_t status) {
    while (*msg) outb(0xe9, *msg++);
    outb(0xf4, status);
    for (;;) __asm__ volatile ("cli; hlt");
}
#define CHECK(expr) do { if (!(expr)) finish("FAIL: " #expr "\n", 17); } while (0)

static mutex_t gate, second;
static void reverse_order(void) {
    CHECK(mutex_lock(&second) && mutex_lock(&gate));
    CHECK(mutex_unlock(&gate) && mutex_unlock(&second));
}
static semaphore_t signal, done;
static volatile unsigned pos;
static char order[3];

static task_t *launch(char name, void (*entry)(void)) {
    char label[] = {name, 0};
    task_t *task = task_create(label, (uintptr_t)entry, 1, 0);
    CHECK(task);
    task->time_slice = 1;
    sched_add_task(task);
    return task;
}

static void contender(void) {
    task_t *self = task_get_current();
    CHECK(!mutex_unlock(&gate));
    CHECK(mutex_lock(&gate) && gate.owner == self && gate.depth == 1);
    CHECK(pos < sizeof(order));
    order[pos++] = self->name[0];
    task_yield();
    CHECK(gate.owner == self);
    if (self->name[0] == 'A') return; /* Exit must hand off to B. */
    CHECK(mutex_unlock(&gate));
}

static void test_handoff(void) {
    CHECK(mutex_lock(&gate));
    task_t *other = launch('R', reverse_order);
    task_yield();
    CHECK(second.owner == other && gate.waiters.head == other);
    CHECK(!mutex_lock(&second) && !second.waiters.head);
    CHECK(mutex_unlock(&gate));
    task_yield();
    CHECK(!gate.owner && !second.owner);
    CHECK(mutex_lock(&gate) && mutex_lock(&gate));
    task_t *a = launch('A', contender);
    task_t *cancel = launch('X', contender);
    task_t *b = launch('B', contender);
    task_yield();
    CHECK(!pos && gate.waiters.head == a && gate.waiters.tail == b);
    task_destroy(cancel);
    CHECK(mutex_unlock(&gate) && gate.owner == task_get_current());
    CHECK(mutex_unlock(&gate) && gate.owner == a);
    task_destroy(a); /* A is now the owner, so destruction must fail. */
    CHECK(gate.owner == a && task_get_by_tid(a->tid) == a);
    CHECK(mutex_lock(&gate) && pos == 2 && order[0] == 'A' && order[1] == 'B');
    CHECK(mutex_unlock(&gate) && !gate.owner && !gate.waiters.head);
    CHECK(semaphore_post(&signal) && semaphore_wait(&signal));
    signal.count = UINT32_MAX;
    CHECK(!semaphore_post(&signal));
    signal.count = 0;
}

static volatile unsigned irq_count;
static void irq0(void) {
    CHECK(!mutex_lock(&gate) && !storage_lock() && !semaphore_wait(&signal));
    if (!irq_count++) CHECK(semaphore_post(&signal));
}

enum { FAT = 32, STRIDE = 512, ROOT = FAT + 2 * STRIDE, TOTAL = ROOT + 65525,
       ROUNDS = 32 };
static uint8_t disk[ROOT + 8][512];
static int active, stress;
static unsigned io_count;

/* Deliberately lose the CPU in the middle of every operation. A second
 * unprotected caller would enter before the previous transfer completes. */
static void transfer(void) {
    if (!stress) return;
    uint64_t flags = irq_save();
    irq_restore(flags);
    CHECK((flags & (1ULL << 9)) && !active && task_get_current()->owned_mutexes);
    active = 1;
    if (!io_count++) CHECK(sched_sleep_ms(20));
    task_yield();
    active = 0;
}

static int read_sector(BLOCK_DEVICE *dev, uint64_t lba, uint32_t count, void *buf) {
    (void)dev;
    CHECK(count == 1 && lba < ROOT + 8);
    transfer();
    for (unsigned i = 0; i < 512; ++i) ((uint8_t *)buf)[i] = disk[lba][i];
    return 1;
}

static int write_sector(BLOCK_DEVICE *dev, uint64_t lba, uint32_t count, const void *buf) {
    (void)dev;
    CHECK(count == 1 && lba < ROOT + 8);
    transfer();
    for (unsigned i = 0; i < 512; ++i) disk[lba][i] = ((const uint8_t *)buf)[i];
    return 1;
}

static int flush(BLOCK_DEVICE *dev) {
    (void)dev;
    transfer();
    return 1;
}

static const BLOCK_DEVICE_OPS ops = {read_sector, write_sector, flush};
static BLOCK_DEVICE dev = {.present=1, .sector_size=512, .total_sectors=TOTAL, .ops=&ops};
static PARTITION_INFO part = {.present=1, .parent=&dev, .sector_count=TOTAL};

extern PARTITION_INFO *__real_partition_find_by_name(const char *name);
PARTITION_INFO *__wrap_partition_find_by_name(const char *name) {
    if (name && name[0] == '@' && !name[1]) return &part;
    return __real_partition_find_by_name(name);
}

static void setup_volume(void) {
    uint8_t *b = disk[0];
    b[12] = 2; b[13] = 1; b[14] = FAT; b[16] = 2;
    for (unsigned i = 0; i < 4; ++i) b[32+i] = (uint8_t)(TOTAL >> (8*i));
    b[37] = 2; b[44] = 2; b[510] = 0x55; b[511] = 0xaa;
    for (unsigned i = 0; i < 12; ++i) disk[FAT][i] = disk[FAT+STRIDE][i] = 0xff;
    CHECK(vfs_mount("fat32", "/ram", "@"));
    CHECK(vfs_create("/ram/log", 0) && fat32_create_file(NULL, &part, "other"));
}

static void writer(void) {
    char name = task_get_current()->name[0];
    if (name == 'C') {
        for (unsigned i = 0; i < ROUNDS; ++i)
            CHECK(fat32_write_file(NULL, &part, "other", &i, sizeof(i)));
    } else {
        int fd = vfs_open("/ram/log", VFS_O_WRONLY | VFS_O_APPEND);
        CHECK(fd >= 0);
        for (unsigned i = 0; i < ROUNDS; ++i) {
            uint8_t record[] = {name, i};
            CHECK(vfs_write(fd, record, sizeof(record)) == sizeof(record));
        }
        CHECK(vfs_close(fd));
    }
    CHECK(!task_get_current()->owned_mutexes && semaphore_post(&done));
}

static void test_storage(void) {
    setup_volume();
    uint32_t ids[3];
    stress = 1;
    for (unsigned i = 0; i < 3; ++i) ids[i] = launch('A' + i, writer)->tid;
    for (unsigned i = 0; i < 3; ++i) CHECK(semaphore_wait(&done));
    for (unsigned i = 0; i < 3; ++i) while (task_get_by_tid(ids[i])) task_yield();
    stress = 0;
    CHECK(io_count > ROUNDS * 3 && !active && !part.live_file_nodes);
    uint8_t *buf;
    uint32_t size;
    CHECK(fat32_read_file(&part, "log", &buf, &size) && size == ROUNDS * 4);
    unsigned seen[2] = {0, 0};
    for (unsigned i = 0; i < size; i += 2) {
        unsigned id = buf[i] - 'A';
        CHECK(id < 2 && buf[i+1] == seen[id]++);
    }
    CHECK(seen[0] == ROUNDS && seen[1] == ROUNDS);
    kfree(buf);
    CHECK(fat32_read_file(&part, "other", &buf, &size) && size == 4 && buf[0] == ROUNDS - 1);
    kfree(buf);
    CHECK(vfs_unlink("/ram/log") && fat32_delete_file(NULL, &part, "other"));
    CHECK(vfs_umount("/ram"));
    for (unsigned i = 12; i < 512; ++i) CHECK(!disk[FAT][i] && !disk[FAT+STRIDE][i]);
}

extern void __real_syscall_init(void);
void __wrap_syscall_init(void) {
    __real_syscall_init();
    uint64_t pages = pmm_free_pages();
    KHEAP_STATS before, after;
    kheap_get_stats(&before);
    test_handoff();
    irq_register_handler(0, irq0);
    timer_start(100);
    sched_start();
    CHECK(semaphore_wait(&signal) && irq_count);
    test_storage();
    CHECK(irq_count >= 3 && pmm_free_pages() == pages);
    kheap_get_stats(&after);
    CHECK(before.used_bytes == after.used_bytes && before.free_bytes == after.free_bytes);
    finish("PASS: mutex FIFO/exit/cancel, semaphore IRQ, 64 VFS appends + 32 FAT writes, heap/pages\n", 16);
}
