#include "check.h"
#include "../kernel/net.h"
#include "../kernel/process.h"
#include "../kernel/pmm.h"
#include "../kernel/kheap.h"

extern void __real_console_write_len(CONSOLE *, const char *, uint32_t);
void __wrap_console_write_len(CONSOLE *con,const char *s,uint32_t n) {
    for (unsigned i = 0; i < n; ++i) outb(0xe9,s[i]);
    __real_console_write_len(con,s,n);
}
static void run(const char *exe, const char *arg) {
    const char *argv[] = {exe,arg,NULL};
    uint32_t status, pid = process_spawn_argv(exe,argv,arg ? 2 : 1);
    CHECK(pid && process_wait(pid,&status) && !status);
}
void __wrap_syscall_init(void) {
    __real_syscall_init();
    CHECK(net_attach());
    sched_start();
    KHEAP_STATS a,b;
    kheap_get_stats(&a);
    uint64_t before = pmm_free_pages();
    run("/sd1p1/workers.elf",NULL);
    run("/sd1p1/nettest.elf",NULL);
    run("/sd1p1/restrict.elf","/sd1p1/nettest.elf");
    run("/sd1p1/net.elf","dhcp");
    CHECK(net_get_config()->ip[0] == 10 && net_get_config()->ip[3] == 15);
    run("/sd1p1/resolve.elf","10.0.2.2");
    run("/sd1p1/ping.elf","10.0.2.2");
    kheap_get_stats(&b);
    CHECK(before == pmm_free_pages() && a.free_bytes == b.free_bytes &&
          a.allocation_count == b.allocation_count && a.free_block_count == b.free_block_count);
    finish("PASS: Ring 3 sockets, UDP, TCP, loopback, poll, e1000 DHCP and gateway ping\n",16);
}
