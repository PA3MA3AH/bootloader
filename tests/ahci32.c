/* make test-ahci32: host-side AHCI DMA addressing tests.
 *
 * The fake controller lives below 4 GiB (MAP_32BIT) so its 32-bit BAR and
 * 32-bit DMA registers are realistic. Failure paths are tested in the parent;
 * each successful initialization runs in a child because a successfully
 * initialized controller is intentionally not reinitialized in place. */
#include "../kernel/ahci.h"
#include "../kernel/pci.h"
#include "../kernel/pmm.h"
#include "../kernel/vmm.h"

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define HBA_SIZE 0x2000U
#define LOW_PAGES 8
#define PAGES_POOL 16
#define DMA32_END (1ULL << 32)

static uint8_t *fake_hba;
static uint8_t *low_pool;
static uint8_t *high_pool;

static uint16_t pci_cmd;
static int pci_present;
static int pci_error;
static int pci_writes;
static int map_error;
static int map_calls;

static uint8_t *pool[PAGES_POOL];
static unsigned char live[PAGES_POOL];
static int pool_count;
static int live_count;
static int free_count;
static int range_calls;
static int normal_calls;
static int range_fail_after;
static int normal_fail_after;
static int translate_bad;
static int invalid_frees;
static int range_error;
static int range_content_error;
static int bad_high_next;
static int bad_high_live;
static int bad_high_frees;
static void *bad_high = (void *)(uintptr_t)0x100000000ULL;

static void fail(const char *expr, int line) {
    fprintf(stderr, "FAIL at %s:%d: %s\n", __FILE__, line, expr);
    fflush(stderr);
    _exit(1);
}

#define CHECK(expr) do { if (!(expr)) fail(#expr, __LINE__); } while (0)

static volatile uint32_t *reg(uint32_t off) {
    return (volatile uint32_t *)(fake_hba + off);
}

static uint64_t read_pair(uint32_t lo_off) {
    uint64_t lo = *reg(lo_off);
    uint64_t hi = *reg(lo_off + 4);
    return lo | (hi << 32);
}

static uint32_t port_base(unsigned port) {
    return 0x100U + port * 0x80U;
}

/* PCI stubs */
int pci_probe_device(uint8_t bus, uint8_t device, uint8_t function, PCI_DEVICE_INFO *info) {
    if (!pci_present || bus != 0 || device != 0 || function != 0) return 0;
    if (info) {
        memset(info, 0, sizeof(*info));
        info->bus = bus;
        info->device = device;
        info->function = function;
        info->vendor_id = 0x8086;
        info->device_id = 0x2922;
        info->class_code = 0x01;
        info->subclass = 0x06;
        info->prog_if = 0x01;
        info->irq_line = 11;
        info->irq_pin = 1;
        info->bar[5] = (uint32_t)(uintptr_t)fake_hba;
    }
    return 1;
}

uint16_t pci_config_read16(uint8_t bus, uint8_t device, uint8_t function, uint8_t offset) {
    if (bus != 0 || device != 0 || function != 0 || offset != 0x04) pci_error = 1;
    return pci_cmd;
}

uint8_t pci_config_read8(uint8_t bus, uint8_t device, uint8_t function, uint8_t offset) {
    if (bus != 0 || device != 0 || function != 0 || offset != 0x0E) pci_error = 1;
    return 0; /* single-function device */
}

void pci_config_write16(uint8_t bus, uint8_t device, uint8_t function, uint8_t offset, uint16_t value) {
    if (bus != 0 || device != 0 || function != 0 || offset != 0x04) pci_error = 1;
    if (!(value & 0x6U) || (value & 0x1U)) pci_error = 1;
    pci_cmd = value;
    pci_writes++;
}

/* VMM stubs: identity-mapped fake memory. */
void vmm_map_range(uint64_t virt, uint64_t phys, uint64_t size, uint64_t flags) {
    map_calls++;
    if (virt != phys || virt != (uint64_t)(uintptr_t)fake_hba ||
        size != HBA_SIZE || flags != (VMM_WRITE | VMM_PCD)) {
        map_error = 1;
    }
}

uint64_t vmm_translate(uint64_t virt) {
    return translate_bad ? (virt ^ 0x1000ULL) : virt;
}

/* PMM stubs with fault injection and strict free accounting. */
static void *take_page(void) {
    for (int i = 0; i < pool_count; i++) {
        if (!live[i]) {
            live[i] = 1;
            live_count++;
            return pool[i];
        }
    }
    return NULL;
}

void *pmm_alloc_page(void) {
    normal_calls++;
    if (normal_fail_after == 0) return NULL;
    if (normal_fail_after > 0) normal_fail_after--;
    return take_page();
}

void *pmm_alloc_page_in_range(uint64_t base, uint64_t end) {
    range_calls++;
    if ((base & (PMM_PAGE_SIZE - 1)) || (end & (PMM_PAGE_SIZE - 1)) ||
        base != PMM_PAGE_SIZE || end != DMA32_END) {
        range_error = 1;
    }
    if (range_fail_after == 0) return NULL;
    if (range_fail_after > 0) range_fail_after--;
    if (bad_high_next) {
        bad_high_next = 0;
        bad_high_live = 1;
        live_count++;
        return bad_high;
    }
    void *page = take_page();
    if (page && ((uint64_t)(uintptr_t)page < base || (uint64_t)(uintptr_t)page >= end))
        range_content_error = 1;
    return page;
}

void pmm_free_page(void *ptr) {
    if (!ptr) return;
    if (ptr == bad_high && bad_high_live) {
        bad_high_live = 0;
        bad_high_frees++;
        live_count--;
        free_count++;
        return;
    }
    for (int i = 0; i < pool_count; i++) {
        if (pool[i] == ptr) {
            if (!live[i]) {
                invalid_frees++;
                return;
            }
            live[i] = 0;
            live_count--;
            free_count++;
            return;
        }
    }
    invalid_frees++;
}

static void reset_hba(int s64a, uint32_t pi, int sticky_cr_port) {
    memset(fake_hba, 0, HBA_SIZE);
    *reg(0x00) = s64a ? (1U << 31) : 0; /* CAP.S64A */
    *reg(0x0C) = pi;                    /* PI */
    for (unsigned port = 0; port < 32; port++) {
        if (!(pi & (1U << port))) continue;
        uint32_t p = port_base(port);
        *reg(p + 0x24) = 0x00000101U; /* PxSIG: SATA */
        *reg(p + 0x28) = 0x00000113U; /* PxSSTS: present, active */
        *reg(p + 0x20) = 0;           /* PxTFD */
        *reg(p + 0x18) = 0x11U;       /* PxCMD: ST|FRE */
        *reg(p + 0x00) = 0x11111111U; /* CLB sentinel */
        *reg(p + 0x04) = 0xdeadbeefU; /* CLBU sentinel */
        *reg(p + 0x08) = 0x22222222U; /* FB sentinel */
        *reg(p + 0x0C) = 0xcafebabeU; /* FBU sentinel */
        if ((int)port == sticky_cr_port) *reg(p + 0x18) |= (1U << 15); /* CR never clears */
    }
}

static void reset_pmm(int use_high, int pages) {
    memset(live, 0, sizeof(live));
    for (int i = 0; i < PAGES_POOL; i++) pool[i] = NULL;
    pool_count = pages;
    for (int i = 0; i < pages; i++) {
        pool[i] = use_high ? high_pool + (size_t)i * PMM_PAGE_SIZE
                           : low_pool + (size_t)i * PMM_PAGE_SIZE;
        if ((uintptr_t)pool[i] & (PMM_PAGE_SIZE - 1)) fail("unaligned pool page", __LINE__);
        if (use_high) CHECK((uintptr_t)pool[i] >= (uintptr_t)(1ULL << 32));
        else CHECK((uintptr_t)pool[i] + PMM_PAGE_SIZE <= (uintptr_t)DMA32_END);
    }
    live_count = free_count = range_calls = normal_calls = 0;
    range_fail_after = normal_fail_after = -1;
    translate_bad = invalid_frees = range_error = range_content_error = 0;
    bad_high_next = bad_high_live = bad_high_frees = 0;
}

static void reset_scene(int s64a, uint32_t pi, int use_high, int pages, int sticky_cr_port) {
    reset_hba(s64a, pi, sticky_cr_port);
    reset_pmm(use_high, pages);
    pci_cmd = 0;
    pci_present = 1;
    pci_error = pci_writes = map_error = map_calls = 0;
}

static void check_port_untouched(unsigned port) {
    uint32_t p = port_base(port);
    CHECK(*reg(p + 0x00) == 0x11111111U);
    CHECK(*reg(p + 0x04) == 0xdeadbeefU);
    CHECK(*reg(p + 0x08) == 0x22222222U);
    CHECK(*reg(p + 0x0C) == 0xcafebabeU);
}

static void check_common_state(const AHCI_INFO *info, int bits) {
    AHCI_INFO *state = ahci_get_state();
    CHECK(state->present && state->initialized);
    CHECK(state->dma_bits == bits);
    CHECK(info->present && info->initialized && info->dma_bits == bits);
    CHECK(pci_writes == 1 && !pci_error && !map_error && map_calls == 1);
    CHECK(pci_cmd & 0x6U);
    CHECK(!range_error && !range_content_error && !invalid_frees);
    CHECK(*reg(0x04) & (1U << 31)); /* GHC.AE */
}

static void exercise_command(unsigned port_no, uint64_t clb, uint64_t ctba,
                             uint64_t expected_dma, int bits) {
    uint32_t p = port_base(port_no);
    static uint8_t src[512];
    static uint8_t dst[512];
    for (unsigned i = 0; i < sizeof(src); i++) src[i] = (uint8_t)(i * 7 + 3);
    memset(dst, 0xAA, sizeof(dst));

    /* Our fake PxIS keeps every W1C bit set, so the command fails after the
     * driver has filled the command header, command table and PRDT. That is
     * enough to verify every DMA address handed to the controller. */
    *reg(p + 0x18) = *reg(p + 0x18) & ~(1U << 15);
    *reg(p + 0x20) = 0;
    *reg(p + 0x34) = 0;
    *reg(p + 0x38) = 0;
    CHECK(!ahci_write(port_no, 0x12345678ULL, 1, src));
    CHECK((*reg(p + 0x38) & 1U) != 0);

    volatile uint32_t *hdr = (volatile uint32_t *)(uintptr_t)clb;
    uint32_t h0 = hdr[0];
    CHECK((h0 & 0x1FU) == 5);          /* CFL: 20-byte H2D FIS */
    CHECK((h0 & (1U << 6)) != 0);      /* W: write */
    CHECK(((h0 >> 16) & 0xFFFFU) == 1); /* PRDTL */
    CHECK(hdr[2] == (uint32_t)ctba);
    CHECK(hdr[3] == (uint32_t)(ctba >> 32));

    volatile uint32_t *prdt = (volatile uint32_t *)(uintptr_t)(ctba + 0x80);
    uint64_t dba = (uint64_t)prdt[0] | ((uint64_t)prdt[1] << 32);
    CHECK(dba == expected_dma);
    if (bits == 32) {
        CHECK(prdt[1] == 0);
        CHECK(dba < DMA32_END && dba >= PMM_PAGE_SIZE);
    } else {
        CHECK(prdt[1] != 0 && dba >= (1ULL << 32));
    }
    CHECK(prdt[2] == 0);
    CHECK((prdt[3] & 0x3FFFFFU) == 511);
    CHECK((prdt[3] >> 31) == 1);
    for (unsigned i = 0; i < sizeof(src); i++)
        CHECK(((uint8_t *)(uintptr_t)dba)[i] == src[i]);

    /* A read must clear the bounce buffer and drop the W flag in the header. */
    *reg(p + 0x20) = 0;
    *reg(p + 0x34) = 0;
    *reg(p + 0x38) = 0;
    CHECK(!ahci_read(port_no, 0xABCDEFULL, 1, dst));
    CHECK((hdr[0] & (1U << 6)) == 0);
    CHECK(((long long)(hdr[0] & 0x1F)) == 5);
    prdt = (volatile uint32_t *)(uintptr_t)(ctba + 0x80);
    dba = (uint64_t)prdt[0] | ((uint64_t)prdt[1] << 32);
    CHECK(dba == expected_dma);
    for (unsigned i = 0; i < sizeof(src); i++)
        CHECK(((uint8_t *)(uintptr_t)dba)[i] == 0);
    for (unsigned i = 0; i < sizeof(dst); i++) CHECK(dst[i] == 0xAA);
    *reg(p + 0x34) = 0;
    *reg(p + 0x38) = 0;
}

static void success32(void) {
    reset_scene(0, 0x1, 0, 4, -1);
    AHCI_INFO info;
    CHECK(ahci_init(&info));
    check_common_state(&info, 32);
    CHECK(info.port_count == 1 && info.ports_failed == 0);
    CHECK(normal_calls == 0 && range_calls == 4);
    CHECK(live_count == 4 && free_count == 0);

    uint32_t p = port_base(0);
    CHECK(*reg(p + 0x04) == 0xdeadbeefU); /* CLBU reserved/untouched */
    CHECK(*reg(p + 0x0C) == 0xcafebabeU); /* FBU reserved/untouched */
    uint64_t clb = *reg(p + 0x00);
    uint64_t fb = *reg(p + 0x08);
    CHECK(clb >= PMM_PAGE_SIZE && clb < DMA32_END && !(clb & 0xFFF));
    CHECK(fb >= PMM_PAGE_SIZE && fb < DMA32_END && !(fb & 0xFFF));
    CHECK(clb != fb);

    volatile uint32_t *hdr = (volatile uint32_t *)(uintptr_t)clb;
    uint64_t ctba = (uint64_t)hdr[2] | ((uint64_t)hdr[3] << 32);
    CHECK(hdr[3] == 0);
    CHECK(ctba < DMA32_END && !(ctba & 0xFFF));
    CHECK((hdr[0] & 0x1FU) == 5 && ((hdr[0] >> 16) & 0xFFFFU) == 1);
    CHECK((*reg(p + 0x18) & 0x17U) == 0x17U); /* ST|FRE|SUD|POD */

    /* Discover the fourth page from the command's PRDT. */
    static uint8_t src[512];
    *reg(p + 0x20) = 0;
    *reg(p + 0x38) = 0;
    *reg(p + 0x34) = 0;
    CHECK(!ahci_write(0, 0x1234, 1, src));
    volatile uint32_t *prdt = (volatile uint32_t *)(uintptr_t)(ctba + 0x80);
    uint64_t dma = (uint64_t)prdt[0] | ((uint64_t)prdt[1] << 32);
    CHECK(prdt[1] == 0 && dma < DMA32_END && dma >= PMM_PAGE_SIZE && !(dma & 0xFFF));
    CHECK(dma != clb && dma != fb && dma != ctba);
    *reg(p + 0x34) = 0;
    *reg(p + 0x38) = 0;
    exercise_command(0, clb, ctba, dma, 32);

    uint64_t pages_before = (uint64_t)normal_calls + (uint64_t)range_calls;
    AHCI_INFO copy;
    memset(&copy, 0, sizeof(copy));
    CHECK(ahci_init(&copy));
    CHECK(copy.initialized && copy.dma_bits == 32);
    CHECK((uint64_t)normal_calls + (uint64_t)range_calls == pages_before);
    CHECK(normal_calls == 0 && range_calls == 4);
    CHECK(*reg(p + 0x00) == (uint32_t)clb && *reg(p + 0x08) == (uint32_t)fb);
    CHECK(live_count == 4 && free_count == 0);
}

static void success64(void) {
    reset_scene(1, 0x1, 1, 4, -1);
    AHCI_INFO info;
    CHECK(ahci_init(&info));
    check_common_state(&info, 64);
    CHECK(info.port_count == 1 && info.ports_failed == 0);
    CHECK(normal_calls == 4 && range_calls == 0);
    CHECK(live_count == 4 && free_count == 0);

    uint32_t p = port_base(0);
    uint64_t clb = read_pair(p + 0x00);
    uint64_t fb = read_pair(p + 0x08);
    CHECK(clb >= (1ULL << 32) && !(clb & 0xFFF));
    CHECK(fb >= (1ULL << 32) && !(fb & 0xFFF));
    CHECK(clb != fb);
    CHECK((clb >> 32) == *reg(p + 0x04));
    CHECK((fb >> 32) == *reg(p + 0x0C));

    volatile uint32_t *hdr = (volatile uint32_t *)(uintptr_t)clb;
    uint64_t ctba = (uint64_t)hdr[2] | ((uint64_t)hdr[3] << 32);
    CHECK(ctba >= (1ULL << 32) && !(ctba & 0xFFF));
    CHECK((hdr[0] & 0x1FU) == 5 && ((hdr[0] >> 16) & 0xFFFFU) == 1);
    CHECK((*reg(p + 0x18) & 0x17U) == 0x17U);

    static uint8_t src[512];
    *reg(p + 0x20) = 0;
    *reg(p + 0x38) = 0;
    *reg(p + 0x34) = 0;
    CHECK(!ahci_write(0, 0x1234, 1, src));
    volatile uint32_t *prdt = (volatile uint32_t *)(uintptr_t)(ctba + 0x80);
    uint64_t dma = (uint64_t)prdt[0] | ((uint64_t)prdt[1] << 32);
    CHECK(dma >= (1ULL << 32) && !(dma & 0xFFF));
    CHECK(dma != clb && dma != fb && dma != ctba);
    *reg(p + 0x34) = 0;
    *reg(p + 0x38) = 0;
    exercise_command(0, clb, ctba, dma, 64);

    AHCI_INFO copy;
    memset(&copy, 0, sizeof(copy));
    CHECK(ahci_init(&copy));
    CHECK(copy.initialized && copy.dma_bits == 64);
    CHECK(normal_calls == 4 && range_calls == 0);
    CHECK(read_pair(p + 0x00) == clb && read_pair(p + 0x08) == fb);
    CHECK(live_count == 4 && free_count == 0);
}

static void multiport_partial_failure(void) {
    reset_scene(0, 0x3, 0, 8, -1);
    range_fail_after = 5; /* port 0 gets 4 pages; port 1's 2nd allocation fails */
    AHCI_INFO info;
    CHECK(ahci_init(&info));
    check_common_state(&info, 32);
    CHECK(info.port_count == 1 && info.ports_failed == (1U << 1));
    CHECK(range_calls == 6 && normal_calls == 0);
    CHECK(live_count == 4 && free_count == 1 && !invalid_frees);
    CHECK(bad_high_live == 0 && bad_high_frees == 0);

    uint32_t p0 = port_base(0);
    uint64_t clb0 = *reg(p0 + 0x00);
    uint64_t fb0 = *reg(p0 + 0x08);
    CHECK(clb0 >= PMM_PAGE_SIZE && clb0 < DMA32_END);
    CHECK(fb0 >= PMM_PAGE_SIZE && fb0 < DMA32_END);
    CHECK(*reg(p0 + 0x04) == 0xdeadbeefU);
    CHECK(*reg(p0 + 0x0C) == 0xcafebabeU);
    CHECK((*reg(p0 + 0x18) & 0x17U) == 0x17U);
    check_port_untouched(1);
    CHECK(*reg(port_base(1) + 0x18) == 0x11U); /* failed before stop/start */
}

static void expect_failure(int s64a, int use_high, int fail_after,
                           int sticky_cr, int bad_translate, int bad_high_alloc,
                           int expected_frees, const char *what) {
    (void)what;
    reset_scene(s64a, 0x1, use_high, 4, sticky_cr);
    if (use_high) normal_fail_after = fail_after;
    else range_fail_after = fail_after;
    translate_bad = bad_translate;
    bad_high_next = bad_high_alloc;

    AHCI_INFO info;
    memset(&info, 0x5A, sizeof(info));
    CHECK(!ahci_init(&info));
    AHCI_INFO *state = ahci_get_state();
    CHECK(!state->initialized && state->present);
    CHECK(state->dma_bits == (s64a ? 64 : 32));
    CHECK(state->port_count == 0 && state->ports_failed == (1U << 0));
    CHECK(!info.initialized && info.ports_failed == (1U << 0));
    CHECK(live_count == 0);
    CHECK(free_count == expected_frees);
    CHECK(invalid_frees == 0);
    CHECK(!range_error && !range_content_error && !map_error && !pci_error);
    if (s64a) CHECK(range_calls == 0);
    else CHECK(normal_calls == 0);
    if (bad_high_alloc) CHECK(bad_high_frees == 1 && !bad_high_live);
    else CHECK(bad_high_frees == 0 && !bad_high_live);
    check_port_untouched(0);
    /* A failed stop clears ST before timing out on CR; all other failures
     * happen before PxCMD is touched. */
    CHECK((*reg(port_base(0) + 0x18) & 0x11U) ==
          (sticky_cr >= 0 ? 0x10U : 0x11U));
}

static void run_child(const char *name, void (*fn)(void)) {
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        fn();
        _exit(0);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "FAIL: %s child status 0x%x\n", name, (unsigned)status);
        fflush(stderr);
        _exit(1);
    }
}

static void *map_checked(size_t size, int flags, uint64_t min, uint64_t max) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | flags, -1, 0);
    if (p == MAP_FAILED) return NULL;
    uint64_t addr = (uint64_t)(uintptr_t)p;
    if (addr < min || addr + size > max) {
        munmap(p, size);
        return NULL;
    }
    return p;
}

int main(void) {
    fake_hba = map_checked(HBA_SIZE, MAP_32BIT, PMM_PAGE_SIZE, DMA32_END);
    low_pool = map_checked((size_t)LOW_PAGES * PMM_PAGE_SIZE, MAP_32BIT, PMM_PAGE_SIZE, DMA32_END);
    high_pool = map_checked((size_t)LOW_PAGES * PMM_PAGE_SIZE, 0, (1ULL << 32), UINT64_MAX);
    CHECK(fake_hba && low_pool && high_pool);
    CHECK(((uintptr_t)fake_hba & 0xFFF) == 0);
    CHECK(((uintptr_t)low_pool & 0xFFF) == 0);
    CHECK(((uintptr_t)high_pool & 0xFFF) == 0);

    /* Missing controller. */
    reset_scene(0, 0x1, 0, 4, -1);
    pci_present = 0;
    AHCI_INFO absent;
    memset(&absent, 0x5A, sizeof(absent));
    CHECK(!ahci_init(&absent));
    CHECK(!absent.present && !absent.initialized);
    CHECK(live_count == 0 && free_count == 0 && range_calls == 0 && normal_calls == 0);
    CHECK(!ahci_get_state()->present && !ahci_get_state()->initialized);

    /* No allocation on each of the four pages: all earlier pages are freed. */
    for (int k = 0; k < 4; k++) {
        expect_failure(0, 0, k, -1, 0, 0, k, "32-bit range allocation failure");
        expect_failure(1, 1, k, -1, 0, 0, k, "64-bit allocation failure");
    }

    /* Stopping the port fails after all four pages were allocated. */
    expect_failure(0, 0, -1, 0, 0, 0, 4, "port stop failure");
    expect_failure(1, 1, -1, 0, 0, 0, 4, "64-bit port stop failure");

    /* Translation mismatch rejects and frees the page before touching memory. */
    expect_failure(0, 0, -1, -1, 1, 0, 1, "VMM translation mismatch");
    expect_failure(1, 1, -1, -1, 1, 0, 1, "64-bit VMM translation mismatch");

    /* A 32-bit controller must reject a page above 4 GiB from the allocator. */
    expect_failure(0, 0, -1, -1, 0, 1, 1, "high address on 32-bit controller");

    /* After failures, a clean retry succeeds on both addressing widths. */
    run_child("32-bit success", success32);
    run_child("64-bit success", success64);
    run_child("multiport partial failure", multiport_partial_failure);

    printf("PASS: AHCI 32/64-bit DMA addressing, low-memory exhaustion, "
           "allocation cleanup, translation/range checks and PRDT fields\n");
    return 0;
}
