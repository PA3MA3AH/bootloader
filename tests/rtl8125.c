/* Host-side descriptor and register model; no physical NIC access. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../kernel/rtl8125.c"

static _Alignas(4096) unsigned char window[0x5000];
static pci_device_t nic = {.info={.vendor_id=0x10ec,.device_id=0x8125,.class_code=2}};
static int stalled;
pci_device_t *pci_at(unsigned i) { return i ? NULL : &nic; }
uint64_t pci_mmio(const PCI_DEVICE_INFO *p,unsigned bar,uint64_t size) {
    assert(p == &nic.info && bar == 2 && size == sizeof window);
    return (uintptr_t)window;
}
void pci_config_write16(uint8_t b,uint8_t d,uint8_t f,uint8_t off,uint16_t val) {
    assert(!b && !d && !f && off == 4 && (val == 0x406 || val == 0));
}
void vmm_map_range(uint64_t a,uint64_t b,uint64_t size,uint64_t flags) {
    assert(a == (uintptr_t)window && a == b && size == sizeof window && (flags & VMM_PCD));
}
uint64_t boot_deadline_ms(unsigned ms) {
    assert(ms && window[0x37] == 0x10);
    if (!stalled) window[0x37] = 0;
    return ms;
}
int boot_expired(uint64_t n) { assert(n); return stalled; }
int main(void) {
    uint8_t mac[6], buf[1518], copy[1518];
    window[0] = 2;
    assert(!rtl8125_init(mac));
    nic.info.revision_id = 5;
    stalled = 1;
    assert(!rtl8125_init(mac) && !nic.driver);
    stalled = 0;
    assert(rtl8125_init(mac) && mac[0] == 2 && REG8(0x37)==12);
    assert((((uint64_t)REG32(0xe8)<<32)|REG32(0xe4))==(uintptr_t)rx);
    assert((((uint64_t)REG32(0x24)<<32)|REG32(0x20))==(uintptr_t)tx);
    for (unsigned i = 0; i < 3*RING; ++i) {
        unsigned j = i%RING;
        memset(buf,i,sizeof buf);
        assert(rtl8125_send(buf,sizeof buf) && REG16(0x90)==1);
        assert(tx[j].status == (OWN|SINGLE|sizeof buf|(j==RING-1 ? LAST : 0)));
        assert(!memcmp((void *)(uintptr_t)tx[j].dma,buf,sizeof buf));
        if (i == RING-1) assert(!rtl8125_send(buf,sizeof buf));
        if (j == RING-1) for (unsigned k = 0; k < RING; ++k) tx[k].status &= ~OWN;
        memcpy((void *)(uintptr_t)rx[j].dma,buf,sizeof buf);
        rx[j].status = SINGLE | (sizeof buf+4);
        uint32_t n;
        assert(rtl8125_receive(copy,sizeof copy,&n) && n == sizeof buf && !memcmp(buf,copy,n));
        assert(rx[j].status == (OWN | SIZE | (j==RING-1 ? LAST : 0)));
    }
    puts("PASS: RTL8125B model, reset timeout, DMA rings, wrap, busy TX and CRC stripping");
}
