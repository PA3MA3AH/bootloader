#include "check.h"
#include "../kernel/process.h"
#include "../kernel/pmm.h"
#include "../kernel/kheap.h"

void __wrap_syscall_init(void) {
    __real_syscall_init();
    const uint64_t pages = pmm_free_pages();
    KHEAP_STATS before, after;
    kheap_get_stats(&before);
    /* Alternate clean exits and user faults. No disk or external input. */
    static const unsigned char code[] = {0x31,0xc0,0xbf,42,0,0,0,0xcd,0x80,0x0f,0x0b};
    for (unsigned round = 0; round < STRESS_ROUNDS; ++round) {
        address_space_t *s = space_create();
        CHECK(s && space_map(s, USER_BASE, USER_RX) && space_stack(s));
        unsigned char *p = space_alias(s, USER_BASE, NULL);
        for (size_t i = 0; i < sizeof(code); ++i) p[i] = code[i];
        int fault = round % 128 == 127;
        uint32_t pid = process_start("stress", s, USER_BASE + (fault ? 9 : 0));
        uint32_t status;
        CHECK(pid && process_wait(pid, &status) && status == (fault ? 134u : 42u));
        CHECK(pmm_free_pages() == pages);
        kheap_get_stats(&after);
        CHECK(before.free_bytes == after.free_bytes &&
              before.allocation_count == after.allocation_count &&
              before.free_block_count == after.free_block_count);
    }
#define STR_(x) #x
#define STR(x) STR_(x)
    finish("PASS: " STR(STRESS_ROUNDS) " Ring 3 exits, faults, heap and PMM balance\n", 16);
}
