/* Minimal polling xHCI driver. Enumeration is synchronous before STI.
 * Only a boot keyboard interrupt IN transfer remains active afterwards. */
#include "xhci.h"
#include "atomic32.h"
#include "pci.h"
#include "pmm.h"
#include "vmm.h"
#include "keyboard.h"
#include <stddef.h>

#define TRB_TYPE(t) ((uint32_t)(t) << 10)
#define IOC (1u << 5)
#define IN (1u << 16)
#define TRBS 256
#define TIMEOUT 500
#define MMIO_LIMIT 65536
#define MAX_SCRATCH 512
typedef volatile uint32_t reg32;
typedef struct { uint64_t ptr; uint32_t status, control; } trb;
typedef struct { volatile trb *items; unsigned next, cycle; } ring;
typedef struct {
    reg32 *op, *intr, *doorbell;
    ring commands, events, control, keyboard;
    uint64_t *dcbaa;
    uint32_t *input, *device;
    uint8_t *buffer;
    unsigned stride, slot, port, dci, packet;
    int failed;
} controller;

static controller hc;
static volatile int ready;
static unsigned root_ports;
static int detach;
int xhci_keyboard_active(void) { return ready; }
static uint64_t cycles_per_ms;

static uint64_t tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo),"=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

uint64_t boot_deadline_ms(unsigned ms) {
    if (!cycles_per_ms) {
        uint32_t a,b,c,d;
        __asm__ volatile ("cpuid" : "=a"(a),"=b"(b),"=c"(c),"=d"(d) : "a"(0));
        unsigned max = a;
        if (max >= 0x15) {
            __asm__ volatile ("cpuid" : "=a"(a),"=b"(b),"=c"(c),"=d"(d) : "a"(0x15),"c"(0));
            if (a && b && c) cycles_per_ms = (uint64_t)c * b / a / 1000;
        }
        if (!cycles_per_ms && max >= 0x16) {
            __asm__ volatile ("cpuid" : "=a"(a),"=b"(b),"=c"(c),"=d"(d) : "a"(0x16),"c"(0));
            cycles_per_ms = (a & 0xffff)*1000;
        }
        if (!cycles_per_ms) cycles_per_ms = 3000000;
    }
    return tsc() + cycles_per_ms * ms;
}

int boot_expired(uint64_t deadline) { return (int64_t)(tsc() - deadline) >= 0; }

static void delay(unsigned ms) {
    uint64_t end = boot_deadline_ms(ms);
    while (!boot_expired(end)) __asm__ volatile ("pause");
}

static int wait_for(reg32 *reg, uint32_t mask, uint32_t value, unsigned ms) {
    uint64_t end = boot_deadline_ms(ms);
    do {
        if ((*reg & mask) == value) return 1;
        __asm__ volatile ("pause");
    } while (!boot_expired(end));
    return 0;
}

static void write64(reg32 *reg, uint64_t value) {
    reg[0] = (uint32_t)value;
    reg[1] = value >> 32;
}

static void zero(void *data, size_t n) {
    uint8_t *p = data;
    while (n--) *p++ = 0;
}

/* A controller can keep DMA references even after a timeout. Only recycle
 * pages once the controller is confirmed halted. All rings fit in one page. */
static void *pages[MAX_SCRATCH + 16];
static unsigned allocated;
static void *dma_page(void) {
    if (allocated == sizeof(pages)/sizeof(pages[0])) return NULL;
    void *p = pmm_alloc_page_in_range(0x100000,1ULL << 32);
    if (p) {
        zero(p,4096);
        pages[allocated++] = p;
    }
    return p;
}

static int init_ring(ring *r) {
    *r = (ring){.items=dma_page(), .cycle=1};
    return r->items != NULL;
}

static void enqueue(ring *r, uint64_t ptr, uint32_t status, uint32_t flags) {
    volatile trb *item = &r->items[r->next++];
    item->ptr = ptr;
    item->status = status;
    __atomic_store_n(&item->control,flags | r->cycle,__ATOMIC_RELEASE);
    if (r->next == TRBS-1) {
        item = &r->items[r->next];
        item->ptr = (uintptr_t)r->items;
        item->status = 0;
        __atomic_store_n(&item->control,TRB_TYPE(6) | 2 | r->cycle,__ATOMIC_RELEASE);
        r->cycle ^= 1;
        r->next = 0;
    }
}

static void notify(unsigned index, unsigned target) {
    __asm__ volatile ("sfence" ::: "memory");
    hc.doorbell[index] = target;
}

static int event(trb *out) {
    ring *r = &hc.events;
    volatile trb *item = &r->items[r->next];
    uint32_t ctrl = __atomic_load_n(&item->control,__ATOMIC_ACQUIRE);
    if ((ctrl & 1) != r->cycle) return 0;
    *out = (trb){item->ptr,item->status,ctrl};
    if (++r->next == TRBS) { r->next = 0; r->cycle ^= 1; }
    write64(hc.intr+6,(uintptr_t)&r->items[r->next] | 8);
    return 1;
}

static int completion(unsigned type, trb *e) {
    uint64_t end = boot_deadline_ms(TIMEOUT);
    do {
        if (event(e) && ((e->control >> 10) & 63) == type) {
            if (type == 32 && ((e->control >> 24) != hc.slot ||
                                ((e->control >> 16) & 31) != 1)) continue;
            return (e->status >> 24) == 1;
        }
        __asm__ volatile ("pause");
    } while (!boot_expired(end));
    hc.failed = 1;
    return 0;
}

static int command(unsigned type, unsigned slot, void *input) {
    if (hc.failed) return 0;
    enqueue(&hc.commands,(uintptr_t)input,0,TRB_TYPE(type) | (slot<<24));
    notify(0,0);
    trb e;
    if (!completion(33,&e)) return 0;
    if (type == 9) hc.slot = e.control >> 24;
    return 1;
}

/* No-data OUT or a single, page-bounded IN data stage, followed by status. */
static int request(uint8_t kind, uint8_t req, uint16_t value, uint16_t index, uint16_t len) {
    if (hc.failed || len > 4096) return 0;
    uint64_t setup = kind | (req<<8) | ((uint64_t)value<<16) |
                     ((uint64_t)index<<32) | ((uint64_t)len<<48);
    enqueue(&hc.control,setup,8,TRB_TYPE(2) | (1u<<6) | (len ? 3u<<16 : 0));
    if (len) enqueue(&hc.control,(uintptr_t)hc.buffer,len,TRB_TYPE(3) | IN);
    enqueue(&hc.control,0,0,TRB_TYPE(4) | IOC | (len ? 0 : IN));
    notify(hc.slot,1);
    trb e;
    return completion(32,&e);
}

static int descriptor(unsigned type, unsigned length) {
    zero(hc.buffer,length);
    return request(0x80,6,type<<8,0,length);
}

static void endpoint(uint32_t *ctx, ring *r, unsigned type, unsigned packet, unsigned interval) {
    ctx[0] = interval << 16;
    ctx[1] = (packet<<16) | (type<<3) | (3<<1);
    ctx[2] = (uintptr_t)r->items | 1;
    ctx[3] = 0; /* DMA32 */
    ctx[4] = type == 4 ? 8 : (packet<<16) | 8;
}

static int configure(unsigned speed) {
    if (!descriptor(1,8) || hc.buffer[1] != 1) return 0;
    if (speed == 1 && hc.buffer[7] != 8) {
        unsigned mps = hc.buffer[7];
        if (mps != 16 && mps != 32 && mps != 64) return 0;
        hc.input[1] = 2;
        hc.input[2*hc.stride+1] = mps << 16;
        if (!command(13,hc.slot,hc.input)) return 0;
    }
    if (!descriptor(2,9) || hc.buffer[1] != 2) return 0;
    unsigned size = hc.buffer[2] | hc.buffer[3]<<8;
    if (size < 9 || size > 4096 || !descriptor(2,size)) return 0;
    unsigned config = hc.buffer[5], iface = 0, interval = 0;
    int boot = 0;
    for (unsigned pos = 0; pos+2 <= size;) {
        uint8_t *d = hc.buffer + pos;
        if (d[0] < 2 || d[0] > size-pos) return 0;
        if (d[1] == 4) {
            boot = d[0] >= 9 && !d[3] && d[5] == 3 && d[6] == 1 && d[7] == 1;
            if (boot) iface = d[2];
        } else if (boot && d[1] == 5 && d[0] >= 7 && (d[2]&0x80) &&
                   (d[2]&15) && (d[3]&3) == 3) {
            hc.dci = 2*(d[2]&15) + 1;
            hc.packet = d[4] | d[5]<<8;
            if (hc.packet < 8 || hc.packet > (speed == 2 ? 8u : speed == 1 ? 64u : 1024u) ||
                !d[6]) return 0;
            if (speed >= 3) {
                if (d[6] > 16) return 0;
                interval = d[6]-1;
            } else {
                interval = 3;
                for (unsigned n = d[6]; n > 1; n >>= 1) ++interval;
            }
            break;
        }
        pos += d[0];
    }
    if (!hc.dci || !config) return 0;
    zero(hc.input,4096);
    hc.input[1] = 1 | (1u<<hc.dci);
    uint32_t *slot = hc.input + hc.stride;
    slot[0] = (speed<<20) | (hc.dci<<27);
    slot[1] = hc.port << 16;
    endpoint(slot+hc.dci*hc.stride,&hc.keyboard,7,hc.packet,interval);
    if (!command(12,hc.slot,hc.input) || !request(0,9,config,0,0)) return 0;
    /* HID SET_PROTOCOL(boot), interface recipient. */
    return request(0x21,11,0,iface,0);
}

static int probe_port(unsigned port) {
    reg32 *sc = hc.op + 256 + (port-1)*4;
    if (!(*sc & 1)) return 0;
    if (!(*sc & 2)) {
        /* Reset a USB2 root port without echoing PED or W1C bits. */
        *sc = (*sc & 0x0e00c200u) | (1u<<4);
        if (!wait_for(sc,19,3,TIMEOUT)) return 0;
    }
    delay(12);
    unsigned speed = (*sc >> 10) & 15;
    if (speed < 1 || speed > 3 || !command(9,0,NULL)) return 0;
    if (!hc.slot || hc.slot > (hc.op[14]&255)) { hc.failed = 1; return 0; }
    hc.port = port;
    hc.dci = 0;
    zero(hc.input,4096);
    zero(hc.device,4096);
    zero((void *)hc.control.items,4096);
    zero((void *)hc.keyboard.items,4096);
    hc.keyboard.next = 0;
    hc.keyboard.cycle = 1;
    hc.control.next = 0;
    hc.control.cycle = 1;
    hc.dcbaa[hc.slot] = (uintptr_t)hc.device;
    hc.input[1] = 3;
    uint32_t *slot = hc.input + hc.stride;
    slot[0] = (speed << 20) | (1u<<27);
    slot[1] = port << 16;
    endpoint(slot+hc.stride,&hc.control,4,speed == 3 ? 64 : 8,0);
    if (command(11,hc.slot,hc.input)) {
        delay(3);
        if (configure(speed)) return 1;
    }
    if (!command(10,hc.slot,NULL)) hc.failed = 1;
    hc.dcbaa[hc.slot] = 0;
    return 0;
}

static void submit_report(void) {
    enqueue(&hc.keyboard,(uintptr_t)hc.buffer,hc.packet,TRB_TYPE(1) | IOC | (1u<<2));
    notify(hc.slot,hc.dci);
}

void xhci_keyboard_poll(void) {
    if (!ready) return;
    reg32 *sc = hc.op + 256 + 4*(hc.port-1);
    if (!(*sc & 1) || (*sc & (1u<<17))) {
        keyboard_usb_report((uint8_t[8]){0});
        detach = 1;
        ready = 0;
        return;
    }
    trb e;
    for (unsigned n = 0; n < 16 && event(&e); ++n) {
        unsigned type = (e.control>>10)&63;
        if (type != 32 || (e.control>>24) != hc.slot || ((e.control>>16)&31) != hc.dci) continue;
        unsigned code = e.status>>24;
        if (code != 1 && code != 13) {
            detach = 1;
            ready = 0;
            keyboard_usb_report((uint8_t[8]){0});
            break;
        }
        if ((e.status&0xffffff) <= hc.packet-8) keyboard_usb_report(hc.buffer);
        submit_report();
    }
}

static void acknowledge(reg32 *sc) {
    *sc = (*sc & 0x0e00c200u) | (1u << 17);
}

/* The IRQ poller owns the event ring only while ready. Disable Slot
 * completes before the old rings and device context are reused. */
void xhci_service(void) {
    if (!root_ports || ready || hc.failed) return;
    if (detach) {
        if (!command(10,hc.slot,NULL)) { hc.failed = 1; return; }
        hc.dcbaa[hc.slot] = 0;
        detach = 0;
    }
    trb ev;
    for (unsigned i = 0; i < 16 && event(&ev); ++i) {}
    for (unsigned port = 1; port <= root_ports; ++port) {
        reg32 *sc = hc.op + 256 + 4*(port-1);
        if (!(*sc & (1u<<17))) continue;
        acknowledge(sc);
        if (!(*sc & 1)) continue;
        delay(100);
        if (probe_port(port)) {
            submit_report();
            ready = 1;
            return;
        }
        if (hc.failed) return;
    }
}

static int take_ownership(reg32 *cap) {
    unsigned off = cap[4]>>16;
    for (unsigned i = 0; off && i < 128; ++i) {
        if (off >= MMIO_LIMIT/4-1) return 0;
        uint32_t ext = cap[off];
        if ((ext & 255) == 1) {
            cap[off] = ext | (1u<<24);
            if (!wait_for(cap+off,1u<<16,0,1000)) return 0;
            cap[off+1] = (cap[off+1] & 0x1fee) | 0xe0000000u;
            return 1;
        }
        unsigned next = (ext>>8) & 255;
        if (!next) return 1;
        off += next;
    }
    return off == 0;
}

static int start(reg32 *cap) {
    unsigned len = cap[0]&255, rt = cap[6]&~31u, db = cap[5]&~3u;
    unsigned ports = cap[1]>>24, slots = cap[1]&255;
    if (len < 32 || len%4 || !ports || !slots || !rt || rt > MMIO_LIMIT-64 ||
        !db || db > MMIO_LIMIT-1024 || !take_ownership(cap)) return 0;
    hc.op = cap + len/4;
    hc.intr = cap + rt/4 + 8;
    hc.doorbell = cap + db/4;
    hc.stride = cap[4]&4 ? 16 : 8;
    reg32 *op = hc.op;
    if (!wait_for(op+1,1u<<11,0,1000)) return 0;
    op[0] = 0;
    if (!wait_for(op+1,1,1,TIMEOUT)) return 0;
    op[0] = 2;
    delay(2);
    if (!wait_for(op,2,0,1000) || !wait_for(op+1,1u<<11,0,1000) || !(op[2]&1)) return 0;
    unsigned scratch = (cap[2]>>27) | ((cap[2]>>16)&0x3e0);
    if (scratch > MAX_SCRATCH || !(hc.dcbaa = dma_page())) return 0;
    if (scratch) {
        uint64_t *list = dma_page();
        if (!list) return 0;
        hc.dcbaa[0] = (uintptr_t)list;
        for (unsigned i = 0; i < scratch; ++i)
            if (!(list[i] = (uintptr_t)dma_page())) return 0;
    }
    uint64_t *erst = dma_page();
    if (!erst || !init_ring(&hc.commands) || !init_ring(&hc.events) ||
        !init_ring(&hc.control) || !init_ring(&hc.keyboard) ||
        !(hc.device = dma_page()) || !(hc.input = dma_page()) || !(hc.buffer = dma_page())) return 0;
    erst[0] = (uintptr_t)hc.events.items;
    erst[1] = TRBS;
    __asm__ volatile ("sfence" ::: "memory");
    op[14] = slots;
    write64(op+12,(uintptr_t)hc.dcbaa);
    write64(op+6,(uintptr_t)hc.commands.items | 1);
    hc.intr[2] = 1;
    write64(hc.intr+6,(uintptr_t)hc.events.items);
    write64(hc.intr+4,(uintptr_t)erst);
    op[0] = 1;
    if (!wait_for(op+1,1,0,TIMEOUT)) return 0;
    for (unsigned i = 0; i < ports; ++i) {
        reg32 *sc = op + 256 + 4*i;
        if (!(*sc & 512)) *sc = 512;
    }
    delay(110);
    for (unsigned i = 1; !hc.failed && i <= ports; ++i) {
        acknowledge(op + 256 + (i-1)*4);
        if (probe_port(i)) {
            submit_report();
            root_ports = ports;
            ready = 1;
            return 1;
        }
    }
    return 0;
}

int xhci_keyboard_init(CONSOLE *con) {
    for (unsigned i = 0; pci_at(i); ++i) {
        pci_device_t *dev = pci_at(i);
        const PCI_DEVICE_INFO *p = &dev->info;
        if (dev->driver || p->class_code != 12 || p->subclass != 3 || p->prog_if != 48) continue;
        uint64_t base = pci_mmio(p,0,MMIO_LIMIT);
        if (!base) continue;
        console_printf(con,"      xHCI %u:%u.%u: ",p->bus,p->device,p->function);
        pci_config_write16(p->bus,p->device,p->function,4,p->command | 6);
        vmm_map_range(base,base,MMIO_LIMIT,VMM_WRITE | VMM_PCD | VMM_PWT);
        hc = (controller){0};
        if (start((reg32 *)(uintptr_t)base)) {
            dev->driver = "xhci";
            console_printf(con,"USB keyboard on port %u, endpoint %u\n",hc.port,hc.dci/2);
            return 1;
        }
        if (hc.op) {
            hc.op[0] = 0;
            if (!wait_for(hc.op+1,1,1,TIMEOUT)) {
                console_write(con,"halt timeout\n");
                return 0;
            }
        }
        while (allocated) pmm_free_page(pages[--allocated]);
        pci_config_write16(p->bus,p->device,p->function,4,p->command);
        console_write(con,hc.failed ? "command or transfer timeout\n" :
                          !hc.op ? "ownership or register check failed\n" :
                          "no usable boot keyboard\n");
    }
    return 0;
}
