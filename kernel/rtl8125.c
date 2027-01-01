/* Experimental RTL8125B rev 05. One descriptor queue, no offloads.
 * Requires a PHY already brought up by firmware. No PHY patch upload. */
#include "rtl8125.h"
#include "pci.h"
#include "vmm.h"
#include "xhci.h"
#include <stddef.h>

#define REG8(n) (*(volatile uint8_t *)(mmio+(n)))
#define REG16(n) (*(volatile uint16_t *)(mmio+(n)))
#define REG32(n) (*(volatile uint32_t *)(mmio+(n)))
#define OWN (1u<<31)
#define LAST (1u<<30)
#define SINGLE (3u<<28)
enum { RING = 32, SIZE = 2048 };
typedef struct { volatile uint32_t status, extra; uint64_t dma; } descriptor;
static _Alignas(256) descriptor rx[RING], tx[RING];
static _Alignas(4096) uint8_t frames[2][RING][SIZE];
static uintptr_t mmio;
static unsigned head, tail;

static void publish(descriptor *ring, unsigned slot, uint32_t flags) {
    ring[slot].extra = 0;
    __asm__ volatile ("sfence" ::: "memory");
    ring[slot].status = OWN | flags | (slot == RING-1 ? LAST : 0);
}

int rtl8125_init(uint8_t mac[6]) {
    for (unsigned i = 0; pci_at(i); ++i) {
        pci_device_t *d = pci_at(i);
        PCI_DEVICE_INFO *p = &d->info;
        if (d->driver || p->vendor_id != 0x10ec || p->device_id != 0x8125 ||
            p->revision_id != 5 || p->class_code != 2) continue;
        mmio = pci_mmio(p,2,0x5000);
        if (!mmio || (mmio & 4095)) continue;
        vmm_map_range(mmio,mmio,0x5000,VMM_WRITE | VMM_PCD | VMM_PWT);
        pci_config_write16(p->bus,p->device,p->function,4,p->command | 0x406);
        REG32(0x38) = 0;
        REG8(0x37) = 0x10;
        uint64_t deadline = boot_deadline_ms(200);
        while (REG8(0x37) & 0x10) if (boot_expired(deadline)) goto failed;
        unsigned any = 0;
        for (unsigned j = 0; j < 6; ++j) any |= mac[j] = REG8(j);
        if (!any || (mac[0]&1)) goto failed;
        for (unsigned j = 0; j < RING; ++j) {
            rx[j].dma = (uintptr_t)frames[0][j];
            tx[j].dma = (uintptr_t)frames[1][j];
            publish(rx,j,SIZE);
        }
        REG8(0x50) = 0xc0;
        REG32(0x38) = 0;
        REG32(0x3c) = ~0u;
        REG32(0x4500) = 0;
        REG32(0x24) = (uintptr_t)tx >> 32;
        REG32(0x20) = (uintptr_t)tx;
        REG32(0xe8) = (uintptr_t)rx >> 32;
        REG32(0xe4) = (uintptr_t)rx;
        REG16(0xda) = 1522;
        REG32(0x40) = (3u<<24) | (7u<<8);
        REG32(0x44) = (8u<<27) | (1u<<11) | (7u<<8) | 10;
        REG8(0x37) = 12;
        REG8(0x50) = 0;
        if ((REG8(0x37)&12) != 12) goto failed;
        d->driver = "rtl8125";
        return 1;
failed:
        REG8(0x37) = 0;
        pci_config_write16(p->bus,p->device,p->function,4,p->command);
        mmio = 0;
        return 0;
    }
    return 0;
}

int rtl8125_send(const void *data, uint16_t len) {
    if (!mmio || len < 14 || len > 1518 || (tx[tail].status & OWN)) return 0;
    for (unsigned i = 0; i < len; ++i) frames[1][tail][i] = ((const uint8_t *)data)[i];
    while (len < 60) frames[1][tail][len++] = 0;
    publish(tx,tail,SINGLE | len);
    tail = (tail+1)%RING;
    REG16(0x90) = 1;
    return 1;
}

int rtl8125_receive(void *data, uint32_t cap, uint32_t *len) {
    uint32_t status = rx[head].status;
    if (!mmio || (status & OWN)) return 0;
    __asm__ volatile ("lfence" ::: "memory");
    unsigned n = status & 0x3fff;
    int ok = (status & (SINGLE | (1u<<21))) == SINGLE && n >= 18 && n <= SIZE && n-4 <= cap;
    if (ok) {
        *len = n-4;
        for (unsigned i = 0; i < *len; ++i) ((uint8_t *)data)[i] = frames[0][head][i];
    }
    publish(rx,head,SIZE);
    head = (head+1)%RING;
    return ok;
}
