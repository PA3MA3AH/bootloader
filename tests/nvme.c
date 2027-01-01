#include "check.h"
#include "../kernel/block.h"
#include "../kernel/interrupts.h"
#include "../kernel/nvme.h"
#include "../kernel/pmm.h"
#include "../kernel/kheap.h"
#include "../kernel/vfs.h"

static uint8_t buf[17*512], copy[sizeof buf];
void __wrap_syscall_init(void) {
    BLOCK_DEVICE *disk = block_find_by_name("nvme0n1");
    CHECK(disk && disk->sector_size == 512 && disk->total_sectors > 4096);
    uint64_t before = pmm_free_pages();
    KHEAP_STATS a,b;
    kheap_get_stats(&a);
    int fd = vfs_open("/proc/pci",VFS_O_RDONLY);
    CHECK(fd >= 0);
    int64_t n = vfs_read(fd,buf,sizeof buf);
    CHECK(n > 0 && vfs_close(fd));
    int seen = 0;
    for (int i = 0; i+5 < n; ++i)
        if (buf[i]==' ' && buf[i+1]=='n' && buf[i+2]=='v' && buf[i+3]=='m' &&
            buf[i+4]=='e' && buf[i+5]=='\n') seen = 1;
    CHECK(seen);
    CHECK(nvme_init() && !block_read(disk,disk->total_sectors,1,buf));
    timer_start(100);
    interrupts_enable();
    uint64_t start = nvme_interrupts();
    for (unsigned round = 0; round < 40; ++round) {
        for (unsigned i = 0; i < sizeof buf; ++i) buf[i] = i*13 + round;
        CHECK(block_write(disk,128,17,buf) && block_flush(disk) && block_read(disk,128,17,copy));
        for (unsigned i = 0; i < sizeof buf; ++i) CHECK(buf[i] == copy[i]);
    }
    interrupts_disable();
    CHECK(nvme_interrupts() > start + 16);
    kheap_get_stats(&b);
    CHECK(before == pmm_free_pages() && a.free_bytes == b.free_bytes &&
          a.allocation_count == b.allocation_count && a.free_block_count == b.free_block_count);
    finish("PASS: NVMe queue wrap, multi-page write, flush, read and PCI MSI-X delivery\n",16);
}
