#include "sysfs.h"
#include "vfs.h"
#include "kheap.h"
#include "syscall.h"
#include "pmm.h"
#include "process.h"
#include "rtc.h"
#include "pci.h"
#include "klog.h"
#include "../common/version.h"

typedef struct {
    vfs_node_t node;
    char *text;
} sys_node_t;

static CONSOLE *console;
static vfs_node_ops_t ops;
enum { DEV = 1, CONSOLE_DEVICE, NULL_DEVICE, ZERO_DEVICE, TTY_DEVICE, PROC = 16, VERSION, UPTIME,
       MEMINFO, CPUINFO, RTC, PCI, FAULTS, ABI };
static const char *const devices[] = {"console", "null", "zero", "tty"};
static const char *const procfiles[] = {"version", "uptime", "meminfo", "cpuinfo", "rtc", "pci", "faults", "abi"};
#define PID_DIR (1ULL << 32)
#define PID_STATUS (2ULL << 32)

static char *text(char *p, const char *s) {
    while (*s) *p++ = *s++;
    *p = 0;
    return p;
}

static char *number(char *p, uint64_t n) {
    char tmp[20];
    unsigned len = 0;
    do { tmp[len++] = '0' + n % 10; n /= 10; } while (n);
    while (len) *p++ = tmp[--len];
    *p = 0;
    return p;
}

static char *hex(char *p, unsigned value, unsigned digits) {
    while (digits) *p++ = "0123456789abcdef"[(value >> (4*--digits)) & 15];
    return p;
}

/* Each open gets an immutable snapshot, so partial reads agree. */
static int snapshot(sys_node_t *item) {
    unsigned count = 0;
    if (item->node.inode == PCI) while (pci_at(count)) ++count;
    char *start = kmalloc(512 + count*48);
    if (!start) return 0;
    char *p = start;
    switch (item->node.inode) {
    case VERSION: p = text(p, CFOS_RELEASE "\n"); break;
    case ABI:
        p = number(text(p,"CFOS x86_64 ABI "),CFOS_ABI_VERSION);
        p = number(text(p,"\nProcessLimit: "),PROCESS_LIMIT);
        p = number(text(p,"\nWorkerLimit: "),PROCESS_WORKERS);
        p = number(text(p,"\nDescriptorLimit: "),PROCESS_FDS);
        p = text(number(text(p,"\nPageSize: "),USER_PAGE),"\n");
        break;
    case FAULTS: {
        uint64_t total, pages;
        unsigned last;
        klog_fault_stats(&total,&pages,&last);
        p = number(text(p,"FatalUserExceptions: "),total);
        p = number(text(p,"\nFatalUserPageFaults: "),pages);
        p = text(number(text(p,"\nLastVector: "),last),"\n");
        break;
    }
    case PCI:
        p = text(p,"BDF vendor:device class driver\n");
        for (unsigned i = 0; i < count; ++i) {
            const pci_device_t *dev = pci_at(i);
            const PCI_DEVICE_INFO *d = &dev->info;
            p = hex(p,d->bus,2); *p++ = ':';
            p = hex(p,d->device,2); *p++ = '.';
            p = hex(p,d->function,1); *p++ = ' ';
            p = hex(p,d->vendor_id,4); *p++ = ':';
            p = hex(p,d->device_id,4); *p++ = ' ';
            p = hex(p,d->class_code,2);
            p = hex(p,d->subclass,2);
            p = hex(p,d->prog_if,2); *p++ = ' ';
            const char *driver = dev->driver ? dev->driver : "-";
            for (unsigned n = 0; n < 20 && driver[n]; ++n) *p++ = driver[n];
            p = text(p,"\n");
        }
        break;
    case UPTIME: p = text(number(p, sys_gettime()), " ms\n"); break;
    case RTC: {
        rtc_time_t t;
        if (!rtc_read(&t)) { kfree(start); return 0; }
        unsigned fields[] = {t.month, t.day, t.hour, t.minute, t.second};
        p = number(p, t.year);
        for (unsigned i = 0; i < 5; ++i) {
            *p++ = "-- ::"[i];
            *p++ = '0' + fields[i] / 10;
            *p++ = '0' + fields[i] % 10;
        }
        p = text(p, "\n");
        break;
    }
    case MEMINFO: {
        KHEAP_STATS stats;
        kheap_get_stats(&stats);
        p = number(text(p, "MemTotal: "), pmm_total_pages() * (PMM_PAGE_SIZE / 1024));
        p = number(text(p, " KiB\nMemFree: "), pmm_free_pages() * (PMM_PAGE_SIZE / 1024));
        p = number(text(p, " KiB\nHeapFree: "), stats.free_bytes / 1024);
        p = text(p, " KiB\n");
        break;
    }
    case CPUINFO: {
        uint32_t max, vendor[3];
        __asm__ volatile ("cpuid" : "=a"(max), "=b"(vendor[0]), "=d"(vendor[1]),
                          "=c"(vendor[2]) : "a"(0));
        (void)max;
        p = text(p, "processor: 0\narch: x86_64\nvendor_id: ");
        for (unsigned i = 0; i < 12; ++i) *p++ = ((char *)vendor)[i];
        p = text(p, "\n");
        break;
    }
    default: {
        process_info_t info;
        if (item->node.inode < PID_STATUS ||
            !process_info((uint32_t)item->node.inode, 0, &info)) {
            kfree(start);
            return 0;
        }
        p = number(text(p, "Pid: "), info.pid);
        p = number(text(p, "\nPPid: "), info.parent);
        p = number(text(p, "\nThreads: "), info.threads);
        p = number(text(p, "\nOpenFDs: "), info.descriptors);
        p = number(text(p, "\nRestrictions: "), info.restrictions);
        p = number(text(p, "\nDenied: "), info.denied);
        p = number(text(p, "\nUid: "), info.uid);
        p = number(text(p, "\nGid: "), info.gid);
        p = number(text(p, "\nEuid: "), info.euid);
        p = number(text(p, "\nEgid: "), info.egid);
        p = text(p, "\nState: ");
        *p++ = info.state;
        p = number(text(p, "\nHeap: "), info.heap);
        p = text(text(text(p, "\nName: "), info.name), "\n");
        break;
    }
    }
    item->text = start;
    item->node.size = p - start;
    return 1;
}

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static vfs_node_t *make_node(vfs_filesystem_t *fs, const char *name, uint64_t id, int dir) {
    sys_node_t *item = kcalloc(1, sizeof(*item));
    if (!item) return NULL;
    vfs_node_t *n = &item->node;
    for (size_t i = 0; (n->name[i] = name[i]); ++i) {}
    n->fs = fs;
    n->ops = &ops;
    n->inode = id;
    n->refcount = 1;
    if (id == TTY_DEVICE || id == CONSOLE_DEVICE) n->flags = VFS_NODE_TTY;
    n->type = dir ? VFS_TYPE_DIR : VFS_TYPE_FILE;
    if (!dir && id > PROC && !snapshot(item)) { kfree(item); return NULL; }
    return n;
}

static void release(vfs_node_t *node) {
    kfree(((sys_node_t *)node)->text);
    kfree(node);
}

static int list(vfs_node_t *dir, uint32_t i, vfs_dirent_t *out) {
    if (dir->inode >= PID_DIR) {
        if (i) return 0;
        *out = (vfs_dirent_t){.type=VFS_TYPE_FILE, .mode=0444,
                              .inode=PID_STATUS | (uint32_t)dir->inode};
        text(out->name, "status");
        return 1;
    }
    unsigned files = sizeof(procfiles)/sizeof(*procfiles);
    if (dir->inode == PROC && i >= files) {
        process_info_t info;
        if (!process_info(0, i - files, &info)) return 0;
        *out = (vfs_dirent_t){.type=VFS_TYPE_DIR, .mode=0555, .inode=PID_DIR | info.pid};
        number(out->name, info.pid);
        return 1;
    }
    int dev = dir->inode == DEV;
    if (i >= (dev ? sizeof(devices)/sizeof(*devices) : sizeof(procfiles)/sizeof(*procfiles)))
        return 0;
    *out = (vfs_dirent_t){.type = VFS_TYPE_FILE, .mode = dev ? (i ? 0666 : 0222) : 0444,
                          .inode = (dev ? CONSOLE_DEVICE : VERSION) + i};
    text(out->name, dev ? devices[i] : procfiles[i]);
    return 1;
}

static vfs_node_t *lookup(vfs_node_t *dir, const char *name) {
    vfs_dirent_t entry;
    for (uint32_t i = 0; list(dir, i, &entry) == 1; ++i)
        if (equal(name, entry.name))
            return make_node(dir->fs, name, entry.inode, entry.type == VFS_TYPE_DIR);
    return NULL;
}

static int open_node(vfs_node_t *n, uint32_t flags) {
    if (n->type == VFS_TYPE_DIR || n->inode > PROC) return flags == VFS_O_RDONLY;
    if (n->inode == NULL_DEVICE || n->inode == ZERO_DEVICE || n->inode == TTY_DEVICE) return 1;
    return (flags & VFS_O_WRONLY) != 0;
}

static int stat_node(vfs_node_t *n, vfs_stat_t *out) {
    *out = (vfs_stat_t){.type = n->type, .size = n->size, .inode = n->inode,
                       .mode = n->type == VFS_TYPE_DIR ? 0555 : n->inode > PROC ? 0444 :
                               n->inode == CONSOLE_DEVICE ? 0222 : 0666};
    return 1;
}

static int64_t write_node(vfs_node_t *n, const void *buf, uint64_t off, uint64_t len) {
    (void)off;
    if (n->inode == NULL_DEVICE || n->inode == ZERO_DEVICE) return len;
    if (!(n->flags & VFS_NODE_TTY) || !console || len > UINT32_MAX) return -1;
    console_write_len(console, buf, (uint32_t)len);
    return len;
}

static int64_t read_node(vfs_node_t *n, void *buf, uint64_t off, uint64_t len) {
    if (n->inode == ZERO_DEVICE) {
        for (size_t i = 0; i < len; ++i) ((char *)buf)[i] = 0;
        return len;
    }
    if (off >= n->size) return 0;
    if (len > n->size - off) len = n->size - off;
    for (uint64_t i = 0; i < len; ++i) ((char *)buf)[i] = ((sys_node_t *)n)->text[off+i];
    return len;
}

static vfs_node_ops_t ops = {
    .finddir = lookup, .readdir = list, .release = release, .open = open_node,
    .stat = stat_node, .write = write_node, .read = read_node
};

static int mount_tree(vfs_filesystem_t *fs, void *device) {
    fs->private_data = device;
    return 1;
}

static vfs_node_t *root(vfs_filesystem_t *fs) {
    return make_node(fs, "/", (uintptr_t)fs->private_data, 1);
}

static int unmount(vfs_filesystem_t *fs) {
    if (fs->root) release(fs->root);
    return 1;
}

static vfs_fs_ops_t tree = {.mount = mount_tree, .get_root = root, .umount = unmount};

int devfs_init(CONSOLE *con) {
    console = con;
    return vfs_register_filesystem("devfs", &tree) && vfs_mount("devfs", "/dev", (void *)DEV);
}

int procfs_init(void) {
    return vfs_register_filesystem("procfs", &tree) && vfs_mount("procfs", "/proc", (void *)PROC);
}
