/* One controller, namespace 1, 512-byte LBAs. Synchronous submissions
 * share a single bounce page under the recursive storage lock. */
#include "nvme.h"
#include "block.h"
#include "pci.h"
#include "pmm.h"
#include "storage.h"
#include "interrupts.h"
#include "vmm.h"
#include "xhci.h"
#include <stddef.h>

enum { DEPTH = 16 };
typedef struct {
    volatile uint32_t *sq, *cq;
    unsigned head, tail, phase;
    uint16_t cid;
} queue_t;
static queue_t queues[2];
static volatile uint32_t *regs;
static uint8_t *buffer;
static unsigned stride, timeout;
static int failed;
static int msix;
static volatile uint64_t interrupts;

uint64_t nvme_interrupts(void) { return interrupts; }
static void completion_irq(void) { ++interrupts; }

static int ready(unsigned want) {
    uint64_t end = boot_deadline_ms(timeout);
    do {
        uint32_t status = regs[0x1c/4];
        if ((status & 1) == want) return 1;
        if (want && (status & 2)) return 0;
        __asm__ volatile ("pause");
    } while (!boot_expired(end));
    return 0;
}

static int submit(unsigned id, unsigned op, uint32_t ns, uintptr_t prp,
                  uint32_t dw10, uint32_t dw11, uint32_t dw12) {
    if (failed) return 0;
    queue_t *q = &queues[id];
    volatile uint32_t *sq = q->sq + 16*q->tail, *cq = q->cq + 4*q->head;
    volatile uint32_t *db = regs + 1024 + id*2*stride;
    for (unsigned i = 0; i < 16; ++i) sq[i] = 0;
    sq[0] = op | ((uint32_t)++q->cid << 16);
    sq[1] = ns;
    sq[6] = prp;
    sq[7] = prp >> 32;
    sq[10] = dw10;
    sq[11] = dw11;
    sq[12] = dw12;
    __asm__ volatile ("sfence" ::: "memory");
    q->tail = (q->tail+1) % DEPTH;
    db[0] = q->tail;
    uint64_t end = boot_deadline_ms(5000);
    int sleep = msix && id && timer_hz();
    for (;;) {
        uint32_t result = cq[3];
        if (((result >> 16) & 1) == q->phase) {
            __asm__ volatile ("lfence" ::: "memory");
            if ((uint16_t)result != q->cid || (cq[2] >> 16) != id) break;
            if (++q->head == DEPTH) { q->head = 0; q->phase ^= 1; }
            db[stride] = q->head;
            return !(result >> 17);
        }
        if ((regs[7] & 2) || boot_expired(end)) break;
        if (sleep) {
            uint64_t flags = irq_save();
            if (!(flags & 512)) sleep = 0;
            else if (((cq[3] >> 16) & 1) != q->phase && timer_hz())
                __asm__ volatile ("sti; hlt" ::: "memory");
            else irq_restore(flags);
        } else __asm__ volatile ("pause");
    }
    failed = 1; /* Do not reuse pages while the controller may still DMA. */
    return 0;
}

static int transfer(uint64_t lba, unsigned count, uint8_t *out, const uint8_t *in) {
    STORAGE_GUARD(0);
    while (count) {
        unsigned n = count > 8 ? 8 : count;
        if (failed) return 0;
        if (in) for (unsigned i = 0; i < n*512; ++i) buffer[i] = *in++;
        if (!submit(1,in ? 1 : 2,1,(uintptr_t)buffer,lba,lba>>32,n-1)) return 0;
        if (out) for (unsigned i = 0; i < n*512; ++i) *out++ = buffer[i];
        lba += n;
        count -= n;
    }
    return 1;
}
static int read_disk(BLOCK_DEVICE *dev, uint64_t lba, uint32_t n, void *out) {
    (void)dev;
    return transfer(lba,n,out,NULL);
}
static int write_disk(BLOCK_DEVICE *dev, uint64_t lba, uint32_t n, const void *in) {
    (void)dev;
    return transfer(lba,n,NULL,in);
}
static int flush_disk(BLOCK_DEVICE *dev) {
    (void)dev;
    STORAGE_GUARD(0);
    return submit(1,0,1,0,0,0,0);
}

static int setup(const PCI_DEVICE_INFO *p, BLOCK_DEVICE *disk) {
    for (unsigned i = 0; i < 2; ++i) {
        queue_t *q = &queues[i];
        q->phase = 1;
        q->sq = pmm_alloc_page();
        q->cq = pmm_alloc_page();
        if (!q->sq || !q->cq) return 0;
        for (unsigned j = 0; j < 1024; ++j) q->sq[j] = q->cq[j] = 0;
    }
    buffer = pmm_alloc_page();
    if (!buffer) return 0;
    regs[0x24/4] = ((DEPTH-1)<<16) | (DEPTH-1);
    regs[0x28/4] = (uintptr_t)queues[0].sq;
    regs[0x2c/4] = (uintptr_t)queues[0].sq >> 32;
    regs[0x30/4] = (uintptr_t)queues[0].cq;
    regs[0x34/4] = (uintptr_t)queues[0].cq >> 32;
    regs[0x14/4] = (4u<<20) | (6u<<16) | 1;
    if (!ready(1) || !submit(0,6,0,(uintptr_t)buffer,1,0,0)) return 0;
    unsigned len = 40;
    while (len && buffer[23+len] == ' ') --len;
    for (unsigned i = 0; i < len; ++i) disk->model[i] = buffer[24+i];
    if (!submit(0,6,1,(uintptr_t)buffer,0,0,0)) return 0;
    unsigned format = buffer[26] & 15;
    uint8_t *lbaf = buffer + 128 + format*4;
    if (format > buffer[25] || (buffer[26] & 0x70) || lbaf[0] || lbaf[1] ||
        lbaf[2] != 9 || (buffer[29] & 7)) return 0;
    disk->total_sectors = *(uint64_t *)buffer;
    if (!disk->total_sectors || disk->total_sectors > UINT64_MAX/512) return 0;
    disk->total_bytes = disk->total_sectors*512;
    if (!submit(0,9,0,0,7,0,0)) return 0; /* one I/O queue pair */
    unsigned size = ((DEPTH-1)<<16) | 1;
    /* Boot I/O must work before STI too. Use vector 0 when available. */
    msix = pci_msix(p,completion_irq);
    unsigned flags = msix ? 3 : 1;
    if (!submit(0,5,0,(uintptr_t)queues[1].cq,size,flags,0) ||
        !submit(0,1,0,(uintptr_t)queues[1].sq,size,(1u<<16)|1,0)) return 0;
    return block_register_device(disk);
}

int nvme_init(void) {
    static const BLOCK_DEVICE_OPS ops = {read_disk,write_disk,flush_disk};
    if (regs) return block_find_by_name("nvme0n1") != NULL;
    for (unsigned i = 0; pci_at(i); ++i) {
        pci_device_t *dev = pci_at(i);
        const PCI_DEVICE_INFO *p = &dev->info;
        if (dev->driver || p->class_code != 1 || p->subclass != 8 || p->prog_if != 2) continue;
        uintptr_t base = pci_mmio(p,0,8192);
        if (!base || (base & 4095)) continue;
        pci_config_write16(p->bus,p->device,p->function,4,p->command | 6 | 1024);
        vmm_map_range(base,base,8192,VMM_WRITE | VMM_PCD | VMM_PWT);
        regs = (void *)base;
        stride = 1u << (regs[1] & 15);
        timeout = ((regs[0] >> 24)+1)*500;
        if ((regs[0] & 65535) >= DEPTH-1 && stride <= 256 &&
            (regs[1] & (15u<<16)) == 0 && (regs[1] & 32)) {
            regs[5] = 0;
            BLOCK_DEVICE disk = {.present=1, .type=BLOCK_TYPE_DISK, .flags=BLOCK_FLAG_PRESENT,
                .name="nvme0n1", .sector_size=512, .driver_name="nvme", .ops=&ops};
            if (ready(0) && setup(p,&disk)) {
                dev->driver = "nvme";
                return 1;
            }
            regs[5] = 0;
            if (!ready(0)) return 0;
            for (unsigned j = 0; j < 2; ++j) {
                if (queues[j].sq) pmm_free_page((void *)queues[j].sq);
                if (queues[j].cq) pmm_free_page((void *)queues[j].cq);
            }
            if (buffer) pmm_free_page(buffer);
        }
        pci_config_write16(p->bus,p->device,p->function,4,p->command);
        return 0;
    }
    return 0;
}
