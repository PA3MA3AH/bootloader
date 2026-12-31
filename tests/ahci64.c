/* make test-ahci64: exercise Q35's real AHCI registers and DMA engine.
 * The second drive is a disposable snapshot over QEMU's null backend. */
#include "../kernel/ahci.h"
#include "../kernel/block.h"
#include "../kernel/io.h"
#include "../kernel/pmm.h"

#define HIGH (1ULL << 32)
static uint8_t data[4096], result[4096];

static _Noreturn void finish(const char *msg, uint8_t status) {
    while (*msg) outb(0xe9, *msg++);
    outb(0xf4, status);
    for (;;) __asm__ volatile ("cli; hlt");
}
#define CHECK(expr) do { if (!(expr)) finish("FAIL: " #expr "\n", 17); } while (0)

/* Restrict only this test kernel's normal page allocations during AHCI
 * setup. Even the controller's command list must work beyond 4 GiB. */
extern void *__real_pmm_alloc_page(void);
void *__wrap_pmm_alloc_page(void) {
    AHCI_INFO *hba = ahci_get_state();
    if (hba->present && !hba->initialized)
        return pmm_alloc_page_in_range(HIGH, pmm_managed_pages() * PMM_PAGE_SIZE);
    return __real_pmm_alloc_page();
}

static uintptr_t dma_address(volatile uint32_t *pair) {
    uintptr_t addr = pair[0] | ((uint64_t)pair[1] << 32);
    CHECK(addr >= HIGH && !(addr % PMM_PAGE_SIZE));
    CHECK(addr < pmm_managed_pages() * PMM_PAGE_SIZE);
    return addr;
}

void __wrap_syscall_init(void) {
    AHCI_INFO *hba = ahci_get_state();
    CHECK(hba->initialized && hba->dma_bits == 64 && !hba->ports_failed);
    CHECK(hba->port_count == 2 && block_get_count() == 2);
    volatile uint32_t *abar = hba->abar_virt;
    CHECK(abar[0] & (1U << 31));
    AHCI_PORT_INFO port;
    CHECK(ahci_identify(1, &port) && port.active);
    const char name[] = "CFOS-DMA-TEST";
    for (unsigned i = 0; i < sizeof(name); ++i) CHECK(port.serial[i] == name[i]);
    BLOCK_DEVICE *disk = block_get_device(1);
    CHECK(disk && (uintptr_t)disk->driver_data == 1);
    volatile uint32_t *regs = abar + (0x100 + 0x80) / 4;
    uintptr_t clb = dma_address(regs);
    uintptr_t fb = dma_address(regs + 2);
    volatile uint32_t *header = (volatile uint32_t *)clb;
    uintptr_t ctba = dma_address(header + 2);
    volatile uint32_t *prdt = (volatile uint32_t *)(ctba + 0x80);
    uintptr_t dma = dma_address(prdt);
    CHECK(clb != fb && clb != ctba && clb != dma && fb != ctba && fb != dma && ctba != dma);

    uint64_t before = pmm_free_pages();
    AHCI_INFO copy;
    CHECK(ahci_init(&copy) && copy.dma_bits == 64 && pmm_free_pages() == before);
    CHECK(dma_address(regs) == clb && dma_address(regs + 2) == fb);
    CHECK(!block_write(disk, 32, 9, data));
    for (unsigned n = 1; n <= 8; ++n) {
        for (unsigned i = 0; i < sizeof(data); ++i) {
            data[i] = (uint8_t)(i * 13 + n);
            result[i] = 0;
        }
        CHECK(block_write(disk, 32, n, data));
        CHECK(dma_address(prdt) == dma && (prdt[3] & 0x3fffff) == n * 512 - 1);
        CHECK(block_flush(disk) && (header[0] >> 16) == 0);
        uint64_t hits = ahci_cache_hits();
        CHECK(block_read(disk, 32, n, result));
        CHECK(ahci_cache_hits() == hits);
        result[0] = 0;
        CHECK(block_read(disk, 32, n, result) && ahci_cache_hits() == hits + 1);
        CHECK(dma_address(prdt) == dma);
        for (unsigned i = 0; i < sizeof(data); ++i)
            CHECK(result[i] == (i < n * 512 ? data[i] : 0));
    }
    data[0] ^= 0xff;
    CHECK(ahci_write(1, 32, 1, data));
    CHECK(block_read(disk, 32, 1, result) && result[0] == data[0]);
    CHECK(pmm_free_pages() == before);
    finish("PASS: Q35 AHCI 64-bit CLB, FB, CTBA and PRDT data above 4 GiB; IDENTIFY, write/flush/read 1..8 sectors\n", 16);
}
