#include "shell.h"
#include "memory_map.h"
#include "acpi.h"
#include "xhci.h"
#include "../common/rotation.h"
#include "power.h"
#include "sysfs.h"
#include "io.h"
#include "keyboard.h"
#include "panic.h"
#include "interrupts.h"
#include "sched.h"
#include "process.h"
#include "storage.h"
#include "crashlog.h"
#include "kheap.h"
#include "pci.h"
#include "e1000.h"
#include "../common/clear.h"
#include "net.h"
#include "ahci.h"
#include "block.h"
#include "partition.h"
#include "fat32.h"
#include "vfs.h"
#include "vmm.h"
#include "vfs_fat32.h"

#define SHELL_PIT_HZ 100
#define SHELL_HISTORY_MAX 16
#define SHELL_CWD_MAX 128

static char g_cwd[SHELL_CWD_MAX] = "/";       /* working dir within current partition */
static PARTITION_INFO *g_cwd_part = NULL;      /* current partition */

static char g_history[SHELL_HISTORY_MAX][SHELL_INPUT_MAX];
static uint32_t g_history_count = 0;

static int g_history_browsing = 0;
static int g_history_index = -1;
static char g_history_saved_input[SHELL_INPUT_MAX];
static uint32_t g_history_saved_length = 0;

static int str_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int str_starts_with(const char *s, const char *prefix) {
    while (*prefix) {
        if (*s != *prefix) {
            return 0;
        }
        s++;
        prefix++;
    }
    return 1;
}

static int str_to_u32(const char *s, uint32_t *out_value) {
    uint32_t value = 0;
    int has_digits = 0;

    if (!s || !*s || !out_value) {
        return 0;
    }

    while (*s) {
        if (*s < '0' || *s > '9') {
            return 0;
        }

        has_digits = 1;
        if (value > (UINT32_MAX - (uint32_t)(*s - '0')) / 10U) return 0;
        value = value * 10U + (uint32_t)(*s - '0');
        s++;
    }

    if (!has_digits) {
        return 0;
    }

    *out_value = value;
    return 1;
}

static int parse_three_u32_args(const char *args,
                                uint32_t *a,
                                uint32_t *b,
                                uint32_t *c) {
    char part0[16];
    char part1[16];
    char part2[16];
    uint32_t i = 0;
    uint32_t j = 0;
    uint32_t k = 0;

    if (!args || !a || !b || !c) {
        return 0;
    }

    while (*args == ' ') {
        args++;
    }

    while (*args && *args != ' ' && i + 1 < sizeof(part0)) {
        part0[i++] = *args++;
    }
    part0[i] = '\0';

    while (*args == ' ') {
        args++;
    }

    while (*args && *args != ' ' && j + 1 < sizeof(part1)) {
        part1[j++] = *args++;
    }
    part1[j] = '\0';

    while (*args == ' ') {
        args++;
    }

    while (*args && *args != ' ' && k + 1 < sizeof(part2)) {
        part2[k++] = *args++;
    }
    part2[k] = '\0';

    while (*args == ' ') {
        args++;
    }

    if (*args != '\0') {
        return 0;
    }

    if (!str_to_u32(part0, a)) {
        return 0;
    }
    if (!str_to_u32(part1, b)) {
        return 0;
    }
    if (!str_to_u32(part2, c)) {
        return 0;
    }

    return 1;
}

static int parse_four_u32_args(const char *args,
                               uint32_t *a,
                               uint32_t *b,
                               uint32_t *c,
                               uint32_t *d) {
    char part0[16];
    char part1[16];
    char part2[16];
    char part3[16];
    uint32_t i = 0;
    uint32_t j = 0;
    uint32_t k = 0;
    uint32_t l = 0;

    if (!args || !a || !b || !c || !d) {
        return 0;
    }

    while (*args == ' ') {
        args++;
    }

    while (*args && *args != ' ' && i + 1 < sizeof(part0)) {
        part0[i++] = *args++;
    }
    part0[i] = '\0';

    while (*args == ' ') {
        args++;
    }

    while (*args && *args != ' ' && j + 1 < sizeof(part1)) {
        part1[j++] = *args++;
    }
    part1[j] = '\0';

    while (*args == ' ') {
        args++;
    }

    while (*args && *args != ' ' && k + 1 < sizeof(part2)) {
        part2[k++] = *args++;
    }
    part2[k] = '\0';

    while (*args == ' ') {
        args++;
    }

    while (*args && *args != ' ' && l + 1 < sizeof(part3)) {
        part3[l++] = *args++;
    }
    part3[l] = '\0';

    while (*args == ' ') {
        args++;
    }

    if (*args != '\0') {
        return 0;
    }

    if (!str_to_u32(part0, a)) {
        return 0;
    }
    if (!str_to_u32(part1, b)) {
        return 0;
    }
    if (!str_to_u32(part2, c)) {
        return 0;
    }
    if (!str_to_u32(part3, d)) {
        return 0;
    }

    return 1;
}

static void str_copy(char *dst, const char *src, uint32_t max_len) {
    uint32_t i = 0;

    if (max_len == 0) {
        return;
    }

    while (i + 1 < max_len && src[i]) {
        dst[i] = src[i];
        i++;
    }

    dst[i] = '\0';
}

static void shell_reset_input(SHELL *sh) {
    sh->length = 0;
    sh->input[0] = '\0';
}

static void shell_history_reset_navigation(void) {
    g_history_browsing = 0;
    g_history_index = -1;
    g_history_saved_input[0] = '\0';
    g_history_saved_length = 0;
}

static void shell_history_add(const char *line) {
    if (!line || !line[0]) {
        return;
    }

    if (g_history_count > 0 && str_eq(g_history[g_history_count - 1], line)) {
        return;
    }

    if (g_history_count < SHELL_HISTORY_MAX) {
        str_copy(g_history[g_history_count], line, SHELL_INPUT_MAX);
        g_history_count++;
        return;
    }

    for (uint32_t i = 1; i < SHELL_HISTORY_MAX; i++) {
        str_copy(g_history[i - 1], g_history[i], SHELL_INPUT_MAX);
    }

    str_copy(g_history[SHELL_HISTORY_MAX - 1], line, SHELL_INPUT_MAX);
}

static void shell_replace_input_line(SHELL *sh, const char *text) {
    while (sh->length > 0) {
        sh->length--;
        sh->input[sh->length] = '\0';
        console_backspace(sh->con);
    }

    if (!text) {
        return;
    }

    while (*text && sh->length + 1 < SHELL_INPUT_MAX) {
        sh->input[sh->length++] = *text;
        sh->input[sh->length] = '\0';
        console_putchar(sh->con, *text);
        text++;
    }
}

static void shell_history_up(SHELL *sh) {
    if (g_history_count == 0) {
        return;
    }

    if (!g_history_browsing) {
        str_copy(g_history_saved_input, sh->input, SHELL_INPUT_MAX);
        g_history_saved_length = sh->length;
        g_history_browsing = 1;
        g_history_index = (int)g_history_count;
    }

    if (g_history_index > 0) {
        g_history_index--;
    }

    shell_replace_input_line(sh, g_history[g_history_index]);
}

static void shell_history_down(SHELL *sh) {
    if (!g_history_browsing) {
        return;
    }

    if (g_history_index < (int)g_history_count - 1) {
        g_history_index++;
        shell_replace_input_line(sh, g_history[g_history_index]);
        return;
    }

    shell_replace_input_line(sh, g_history_saved_input);
    sh->length = g_history_saved_length;
    shell_history_reset_navigation();
}

static void shell_print_help(SHELL *sh) {
    console_printf(sh->con, "General:\n");
    console_printf(sh->con, "  help              - show this help\n");
    console_write(sh->con, "  " CLEAR_USAGE "\n  " CLEAR_HELP "\n");
    console_write(sh->con, "  " ROTATE_USAGE " - toggle 180 or set clockwise angle\n");
    console_write(sh->con, "  memmap / regions  - full UEFI memory map / PMM region dump\n");
    console_write(sh->con, "  acpi              - list firmware tables\n");
    console_printf(sh->con, "  echo ...          - print text\n");
    console_printf(sh->con, "  panic             - trigger kernel panic\n");
    console_printf(sh->con, "  halt              - stop CPU\n");
    console_printf(sh->con, "  reboot            - reboot machine\n");
    console_printf(sh->con, "  shutdown          - flush disks and power off (QEMU)\n");
    console_printf(sh->con, "Memory:\n");
    console_printf(sh->con, "  mem               - show boot memory info\n");
    console_printf(sh->con, "  pmm               - show PMM info\n");
    console_printf(sh->con, "  vmmtest           - test a free page at or above 4 GiB\n");
    console_printf(sh->con, "  alloc             - allocate and test one physical page\n");
    console_printf(sh->con, "  pf                - trigger a page fault for testing\n");
    console_printf(sh->con, "  kmem              - show kernel heap stats\n");
    console_printf(sh->con, "  ktest             - basic kmalloc/kfree test\n");
    console_printf(sh->con, "PCI & SATA:\n");
    console_printf(sh->con, "  pci               - scan PCI bus and print devices\n");
    console_printf(sh->con, "  pcidump b d f     - dump one PCI device config summary\n");
    console_printf(sh->con, "  ahci              - probe/init AHCI SATA controller\n");
    console_printf(sh->con, "  ahciports         - list AHCI ports and attached devices\n");
    console_printf(sh->con, "  ahciid <port>     - IDENTIFY DEVICE on one SATA port\n");
    console_printf(sh->con, "  readlba p lba n   - read 1..8 sectors from SATA disk\n");
    console_printf(sh->con, "Block devices:\n");
    console_printf(sh->con, "  blk               - list generic block devices\n");
    console_printf(sh->con, "  blkid <dev>       - show block device info by index or name\n");
    console_printf(sh->con, "  blkread d lba n   - read 1..8 sectors via block layer\n");
    console_printf(sh->con, "Partitions:\n");
    console_printf(sh->con, "  part              - list detected partitions\n");
    console_printf(sh->con, "  partscan          - rescan partitions on all disks\n");
    console_printf(sh->con, "  partinfo <part>   - show partition info by index or name\n");
    console_printf(sh->con, "VFS (absolute paths, e.g. /sd0p1/test.txt):\n");
    console_printf(sh->con, "  vls [path]        - list mounts or directory entries\n");
    console_printf(sh->con, "  vcat <path>       - preview up to 8 KiB\n");
    console_printf(sh->con, "  run <path>        - run a static CFOS ELF64 in Ring 3 and wait\n");
    console_printf(sh->con, "  vappend <path> <text> - append text, create if missing\n");
    console_printf(sh->con, "FAT32 filesystem:\n");
    console_printf(sh->con, "  cd <part> [path]  - change directory / set current partition\n");
    console_printf(sh->con, "  ls [path]         - list directory on current partition\n");
    console_printf(sh->con, "  cat <file>        - print file contents\n");
    console_printf(sh->con, "  cp <src> <dst>    - copy file on current partition\n");
    console_printf(sh->con, "  mv <old> <new>    - rename file on current partition\n");
    console_printf(sh->con, "  rm <file>         - delete file on current partition\n");
    console_printf(sh->con, "  touch <file>      - create empty file if absent\n");
    console_printf(sh->con, "  pwd               - show current partition and directory\n");
    console_printf(sh->con, "  fatinfo <part>    - show FAT32 info for a partition\n");
    console_printf(sh->con, "  fatls <part> [p]  - list FAT32 directory (8.3 names)\n");
    console_printf(sh->con, "  fatcat <part> <p> - quick text preview for small files\n");
    console_printf(sh->con, "  fatwrite <part> <p> <text> - overwrite existing file\n");
    console_printf(sh->con, "  fatrename <part> <old> <new> - rename within same dir\n");
    console_printf(sh->con, "  fattouch <part> <p>  - create empty file\n");
    console_printf(sh->con, "  fatrm <part> <p>     - delete file\n");
    console_printf(sh->con, "  fatview [-N] <part> <p> - paged file viewer\n");
    console_printf(sh->con, "  fatdump <part> <p> - hex dump first bytes of a file\n");
    console_printf(sh->con, "  fatstat <part> <p> - show FAT32 entry info\n");
    console_printf(sh->con, "Network (Intel e1000):\n");
    console_printf(sh->con, "  e1000             - probe and init Intel e1000/e1000e\n");
    console_printf(sh->con, "  e1000dump         - print extended e1000 debug registers\n");
    console_printf(sh->con, "  e1000rings        - initialize e1000 RX/TX rings\n");
    console_printf(sh->con, "  e1000tx           - send test broadcast Ethernet frame\n");
    console_printf(sh->con, "  arpwho a b c d    - send ARP request to target IPv4\n");
    console_printf(sh->con, "  net               - bring up IP stack on e1000\n");
    console_printf(sh->con, "  ipcfg             - print current IP configuration\n");
    console_printf(sh->con, "  ipset ip mask gw  - set local IPv4 / netmask / gateway\n");
    console_printf(sh->con, "  dnsset ip         - set DNS server IPv4 address\n");
    console_printf(sh->con, "  arp               - show ARP cache\n");
    console_printf(sh->con, "  arpclear          - empty the ARP cache\n");
    console_printf(sh->con, "  ping host         - ICMP echo to IPv4 or hostname\n");
    console_printf(sh->con, "  resolve name      - DNS A-record lookup\n");
    console_printf(sh->con, "Timer:\n");
    console_printf(sh->con, "  ticks             - show PIT status and tick counter\n");
    console_printf(sh->con, "  schedtest         - run two tasks on alternating PIT ticks\n");
    console_printf(sh->con, "  sleep <ms>        - wait for PIT ticks (0 yields)\n");
    console_printf(sh->con, "  uptime            - show uptime based on PIT ticks\n");
    console_printf(sh->con, "  piton             - enable PIT IRQ0 timer\n");
    console_printf(sh->con, "  pitoff            - pause PIT and timer preemption\n");
    console_printf(sh->con, "Editor:\n");
    console_printf(sh->con, "  cfe <part> <file> [-kbp-vim] - CFOS text editor\n");
    console_printf(sh->con, "TCC Compiler:\n");
    console_printf(sh->con, "  cc <part> <file.c> - compile & run C source from FAT32\n");
    console_printf(sh->con, "History:  Arrow Up / Arrow Down for command history\n");
}

static void shell_print_mem(SHELL *sh) {
    BOOT_INFO *b = sh->boot_info;

    console_printf(sh->con, "Boot memory info:\n");
    console_write(sh->con, "  usable memory bytes: ");
    console_write_udec(sh->con, b->usable_memory_bytes);
    console_putchar(sh->con, '\n');
    console_printf(sh->con, "  kernel phys base:    %p\n", (void*)(uintptr_t)b->kernel_phys_base);
    console_printf(sh->con, "  kernel reserved:     %u\n", (unsigned int)b->kernel_reserved_size);
    console_printf(sh->con, "  bootinfo phys:       %p\n", (void*)(uintptr_t)b->bootinfo_phys);
    console_printf(sh->con, "  scratch phys:        %p\n", (void*)(uintptr_t)b->scratch_phys);
    console_printf(sh->con, "  stack bottom:        %p\n", (void*)(uintptr_t)b->kernel_stack_bottom);
    console_printf(sh->con, "  stack top:           %p\n", (void*)(uintptr_t)b->kernel_stack_top);
    console_printf(sh->con, "  heap base:           %p\n", (void*)(uintptr_t)b->heap_base);
    console_printf(sh->con, "  heap size:           %u\n", (unsigned int)b->heap_size);
    console_printf(sh->con, "  crash info phys:     %p\n", (void*)(uintptr_t)b->crash_info_phys);
    console_printf(sh->con, "  crash info size:     %u\n", (unsigned int)b->crash_info_size);
    console_printf(sh->con, "  memory map:          %p\n", (void*)(uintptr_t)b->memory_map);
    console_printf(sh->con, "  memory map size:     %u\n", (unsigned int)b->memory_map_size);
    console_printf(sh->con, "  descriptor size:     %u\n", (unsigned int)b->memory_descriptor_size);
}

static void shell_print_pmm(SHELL *sh) {

    console_printf(sh->con, "PMM state:\n");
    console_printf(sh->con, "  region count: %u\n", (unsigned int)pmm_region_count());
    console_printf(sh->con, "  managed pages:%u\n", (unsigned int)pmm_managed_pages());
    console_printf(sh->con, "  PMM end (exclusive): %p\n",
                   (void *)(uintptr_t)(pmm_managed_pages() * PMM_PAGE_SIZE));
    console_printf(sh->con, "  bitmap bytes: %u\n", (unsigned int)pmm_bitmap_bytes());
    console_printf(sh->con, "  total pages:  %u\n", (unsigned int)pmm_total_pages());
    console_printf(sh->con, "  free pages:   %u\n", (unsigned int)pmm_free_pages());
    console_printf(sh->con, "  used pages:   %u\n", (unsigned int)pmm_used_pages());
}

static void shell_vmmtest(SHELL *sh) {
    const uint64_t high = 1ULL << 32;
    uint64_t end = pmm_managed_pages() * PMM_PAGE_SIZE;
    /* Prefer the top page to exercise memory displaced by the PCI hole. */
    void *page = end > high ? pmm_alloc_page_in_range(end - PMM_PAGE_SIZE, end) : NULL;
    if (!page) page = pmm_alloc_page_in_range(high, end);
    if (!page) {
        console_write(sh->con, "vmmtest: no free page at or above 4 GiB\n");
        return;
    }
    uintptr_t base = (uintptr_t)page;
    int ok = vmm_translate(base) == base &&
             vmm_translate(base + PMM_PAGE_SIZE - 1) == base + PMM_PAGE_SIZE - 1;
    if (ok) {
        volatile uint64_t *words = page;
        for (unsigned i = 0; i < PMM_PAGE_SIZE / sizeof(*words); ++i) words[i] = base ^ i;
        for (unsigned i = 0; i < PMM_PAGE_SIZE / sizeof(*words); ++i)
            if (words[i] != (base ^ i)) ok = 0;
    }
    pmm_free_page(page);
    console_printf(sh->con, "vmmtest: %s at %p (4 KiB, page released)\n",
                   ok ? "PASS" : "FAIL", page);
}

static void shell_print_kmem(SHELL *sh) {
    KHEAP_STATS stats;

    kheap_get_stats(&stats);

    console_printf(sh->con, "Kernel heap stats:\n");
    console_printf(sh->con, "  heap base:         %p\n", (void*)(uintptr_t)stats.heap_base);
    console_printf(sh->con, "  heap size:         %u\n", (unsigned int)stats.heap_size);
    console_printf(sh->con, "  used bytes:        %u\n", (unsigned int)stats.used_bytes);
    console_printf(sh->con, "  free bytes:        %u\n", (unsigned int)stats.free_bytes);
    console_printf(sh->con, "  allocations:       %u\n", (unsigned int)stats.allocation_count);
    console_printf(sh->con, "  free blocks:       %u\n", (unsigned int)stats.free_block_count);
}

static void shell_run_ktest(SHELL *sh) {
    void *a;
    void *b;
    void *c;

    console_printf(sh->con, "Running kheap test...\n");

    a = kmalloc(64);
    b = kmalloc(128);
    c = kcalloc(16, 8);

    console_printf(sh->con, "  kmalloc(64)   -> %p\n", a);
    console_printf(sh->con, "  kmalloc(128)  -> %p\n", b);
    console_printf(sh->con, "  kcalloc(...)  -> %p\n", c);

    if (!a || !b || !c) {
        console_printf(sh->con, "  allocation failed\n");
        return;
    }

    b = krealloc(b, 256);
    console_printf(sh->con, "  krealloc(...) -> %p\n", b);

    kfree(a);
    kfree(b);
    kfree(c);

    console_printf(sh->con, "  freed all test allocations\n");
}

static void shell_run_pci_scan(SHELL *sh) {
    pci_scan_and_print(sh->con);
}

static void shell_run_pcidump(SHELL *sh, const char *args) {
    uint32_t bus;
    uint32_t device;
    uint32_t function;

    if (!parse_three_u32_args(args, &bus, &device, &function)) {
        console_printf(sh->con, "Usage: pcidump <bus> <device> <function>\n");
        return;
    }

    if (bus > 255 || device > 31 || function > 7) {
        console_printf(sh->con, "pcidump: values out of range (bus 0..255, device 0..31, function 0..7)\n");
        return;
    }

    pci_dump_device(sh->con, (uint8_t)bus, (uint8_t)device, (uint8_t)function);
}

static void shell_run_e1000(SHELL *sh) {
    E1000_INFO info;

    if (!e1000_probe(&info)) {
        console_printf(sh->con, "e1000: supported Intel device not found\n");
        return;
    }

    console_printf(sh->con, "e1000: device found at %u:%u.%u, initializing...\n",
                   (unsigned int)info.bus,
                   (unsigned int)info.device,
                   (unsigned int)info.function);

    if (!e1000_init(&info)) {
        console_printf(sh->con, "e1000: init failed\n");
        return;
    }

    e1000_print_info(sh->con, &info);
}

static void shell_run_e1000dump(SHELL *sh) {
    E1000_INFO info;

    if (!e1000_probe(&info)) {
        console_printf(sh->con, "e1000dump: supported Intel device not found\n");
        return;
    }

    e1000_refresh(&info);
    e1000_print_info(sh->con, &info);
    e1000_dump_registers(sh->con, &info);
}

static void shell_run_e1000rings(SHELL *sh) {
    E1000_INFO info;

    if (!e1000_probe(&info)) {
        console_printf(sh->con, "e1000rings: supported Intel device not found\n");
        return;
    }

    console_printf(sh->con, "e1000rings: initializing RX/TX descriptor rings...\n");

    if (!e1000_init_rings(&info)) {
        console_printf(sh->con, "e1000rings: ring init failed\n");
        return;
    }

    e1000_print_info(sh->con, &info);
    e1000_dump_registers(sh->con, &info);
}

static void shell_run_e1000tx(SHELL *sh) {
    E1000_INFO info;

    if (!e1000_probe(&info)) {
        console_printf(sh->con, "e1000tx: supported Intel device not found\n");
        return;
    }

    if (!e1000_init_rings(&info)) {
        console_printf(sh->con, "e1000tx: ring init failed\n");
        return;
    }

    console_printf(sh->con, "e1000tx: sending test broadcast frame...\n");

    if (!e1000_send_test_packet(&info)) {
        console_printf(sh->con, "e1000tx: send failed or timed out\n");
        e1000_dump_registers(sh->con, &info);
        return;
    }

    console_printf(sh->con, "e1000tx: packet queued/sent successfully\n");
    e1000_dump_registers(sh->con, &info);
}

static void shell_run_arpwho(SHELL *sh, const char *args) {
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
    uint8_t target_ip[4];
    E1000_INFO info;

    if (!parse_four_u32_args(args, &a, &b, &c, &d)) {
        console_printf(sh->con, "Usage: arpwho <a> <b> <c> <d>\n");
        return;
    }

    if (a > 255 || b > 255 || c > 255 || d > 255) {
        console_printf(sh->con, "arpwho: each octet must be in range 0..255\n");
        return;
    }

    target_ip[0] = (uint8_t)a;
    target_ip[1] = (uint8_t)b;
    target_ip[2] = (uint8_t)c;
    target_ip[3] = (uint8_t)d;

    if (!e1000_probe(&info)) {
        console_printf(sh->con, "arpwho: supported Intel device not found\n");
        return;
    }

    if (!e1000_init_rings(&info)) {
        console_printf(sh->con, "arpwho: e1000 ring init failed\n");
        return;
    }

    console_printf(sh->con,
                   "arpwho: sending ARP request from 10.0.2.15 to %u.%u.%u.%u...\n",
                   (unsigned int)target_ip[0],
                   (unsigned int)target_ip[1],
                   (unsigned int)target_ip[2],
                   (unsigned int)target_ip[3]);

    if (!e1000_send_arp_request(&info, target_ip)) {
        console_printf(sh->con, "arpwho: send failed or timed out\n");
        e1000_dump_registers(sh->con, &info);
        return;
    }

    console_printf(sh->con, "arpwho: ARP request queued/sent successfully\n");
    e1000_dump_registers(sh->con, &info);
}

/* ============================================================
 *  Network stack commands
 * ============================================================ */

static int shell_ensure_pit_running(SHELL *sh) {
    if (timer_hz() != 0) {
        return 1;
    }
    crashlog_set_stage("shell runtime");
    crashlog_set_action("net auto-piton", "before timer_start");
    interrupts_disable();
    timer_start(SHELL_PIT_HZ);
    interrupts_enable();
    crashlog_mark_stable();
    if (sh) {
        console_printf(sh->con, "(auto) PIT timer enabled at %u Hz for network stack\n",
                       (unsigned int)SHELL_PIT_HZ);
    }
    return 1;
}

static int shell_ensure_net(SHELL *sh, const char *cmd) {
    E1000_INFO *nic = e1000_get_state();

    if (!nic->present) {
        if (!e1000_probe(nic)) {
            console_printf(sh->con, "%s: e1000 device not found\n", cmd);
            return 0;
        }
    }
    if (!nic->rings_ready) {
        if (!e1000_init_rings(nic)) {
            console_printf(sh->con, "%s: e1000 init failed\n", cmd);
            return 0;
        }
    }

    shell_ensure_pit_running(sh);

    if (!net_init(nic)) {
        console_printf(sh->con, "%s: net_init failed\n", cmd);
        return 0;
    }
    return 1;
}

static void shell_run_net(SHELL *sh) {
    if (!shell_ensure_net(sh, "net")) {
        return;
    }
    console_printf(sh->con, "net: stack ready\n");
    net_print_config(sh->con);
}

static void shell_run_ipcfg(SHELL *sh) {
    net_print_config(sh->con);
}

static void shell_run_ipset(SHELL *sh, const char *args) {
    /* Usage: ipset <a.b.c.d> <netmask a.b.c.d> <gateway a.b.c.d> */
    char ip_s[24];
    char mask_s[24];
    char gw_s[24];
    uint32_t i = 0;
    uint32_t j = 0;

    if (!args) {
        console_printf(sh->con, "Usage: ipset <ip> <netmask> <gateway>\n");
        return;
    }

    while (args[i] == ' ') i++;
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(ip_s)) ip_s[j++] = args[i++];
    ip_s[j] = '\0';
    while (args[i] == ' ') i++;
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(mask_s)) mask_s[j++] = args[i++];
    mask_s[j] = '\0';
    while (args[i] == ' ') i++;
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(gw_s)) gw_s[j++] = args[i++];
    gw_s[j] = '\0';

    uint8_t ip[4], mask[4], gw[4];
    if (!net_parse_ipv4(ip_s, ip) ||
        !net_parse_ipv4(mask_s, mask) ||
        !net_parse_ipv4(gw_s, gw)) {
        console_printf(sh->con, "Usage: ipset <ip> <netmask> <gateway>\n");
        return;
    }

    if (!shell_ensure_net(sh, "ipset")) return;
    net_set_ip(ip, mask, gw);
    net_arp_clear();
    net_print_config(sh->con);
}

static void shell_run_dnsset(SHELL *sh, const char *args) {
    char buf[24];
    uint32_t i = 0;
    uint32_t j = 0;

    if (!args) {
        console_printf(sh->con, "Usage: dnsset <ip>\n");
        return;
    }
    while (args[i] == ' ') i++;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(buf)) buf[j++] = args[i++];
    buf[j] = '\0';

    uint8_t ip[4];
    if (!net_parse_ipv4(buf, ip)) {
        console_printf(sh->con, "Usage: dnsset <ip>\n");
        return;
    }
    if (!shell_ensure_net(sh, "dnsset")) return;
    net_set_dns(ip);
    net_print_config(sh->con);
}

static void shell_run_arp(SHELL *sh) {
    net_arp_print(sh->con);
}

static void shell_run_arpclear(SHELL *sh) {
    net_arp_clear();
    console_printf(sh->con, "ARP cache cleared\n");
}

static void shell_run_ping(SHELL *sh, const char *args) {
    char host[64];
    uint32_t i = 0;
    uint32_t j = 0;
    uint8_t ip[4];

    if (!args) {
        console_printf(sh->con, "Usage: ping <host-or-ip>\n");
        return;
    }
    while (args[i] == ' ') i++;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(host)) host[j++] = args[i++];
    host[j] = '\0';

    if (host[0] == '\0') {
        console_printf(sh->con, "Usage: ping <host-or-ip>\n");
        return;
    }

    if (!shell_ensure_net(sh, "ping")) return;

    if (!net_parse_ipv4(host, ip)) {
        console_printf(sh->con, "ping: resolving %s ...\n", host);
        if (!net_dns_resolve(sh->con, host, ip, 2000)) {
            console_printf(sh->con, "ping: cannot resolve '%s'\n", host);
            return;
        }
        console_printf(sh->con, "ping: %s -> %u.%u.%u.%u\n",
                       host,
                       (unsigned int)ip[0], (unsigned int)ip[1],
                       (unsigned int)ip[2], (unsigned int)ip[3]);
    }

    net_ping(sh->con, ip, 4, 1000, 0);
}

static void shell_run_resolve(SHELL *sh, const char *args) {
    char host[64];
    uint32_t i = 0;
    uint32_t j = 0;
    uint8_t ip[4];

    if (!args) {
        console_printf(sh->con, "Usage: resolve <hostname>\n");
        return;
    }
    while (args[i] == ' ') i++;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(host)) host[j++] = args[i++];
    host[j] = '\0';

    if (host[0] == '\0') {
        console_printf(sh->con, "Usage: resolve <hostname>\n");
        return;
    }

    if (!shell_ensure_net(sh, "resolve")) return;

    if (net_dns_resolve(sh->con, host, ip, 2000)) {
        console_printf(sh->con, "%s -> %u.%u.%u.%u\n",
                       host,
                       (unsigned int)ip[0], (unsigned int)ip[1],
                       (unsigned int)ip[2], (unsigned int)ip[3]);
    } else {
        console_printf(sh->con, "resolve: lookup failed for '%s'\n", host);
    }
}

static char sched_trace[9];
static unsigned trace_pos;

static void sched_worker(void) {
    char name = task_get_current()->name[0];
    for (unsigned i = 0; i < 4; ++i) {
        /* No yield: only the PIT can give the other worker its turn. */
        interrupts_disable();
        sched_trace[trace_pos++] = name;
        uint64_t before = timer_ticks();
        while (timer_ticks() == before) __asm__ volatile ("sti; hlt; cli" ::: "memory");
        interrupts_enable();
    }
}

static void shell_test_scheduler(SHELL *sh) {
    if (!timer_hz()) {
        console_printf(sh->con, "schedtest: enable the timer with piton first\n");
        return;
    }
    task_t *a = task_create("A", (uintptr_t)sched_worker, 1, 0);
    task_t *b = task_create("B", (uintptr_t)sched_worker, 1, 0);
    if (a && b) {
        uint32_t a_id = a->tid, b_id = b->tid;
        trace_pos = 0;
        a->time_slice = b->time_slice = 1;
        /* Record the first turn before allowing the first timer interrupt. */
        a->context.rflags &= ~(1ULL << 9);
        b->context.rflags &= ~(1ULL << 9);
        uint64_t flags = irq_save();
        sched_add_task(a);
        sched_add_task(b);
        irq_restore(flags);
        while (task_get_by_tid(a_id) || task_get_by_tid(b_id)) task_yield();
        sched_trace[trace_pos] = '\0';
        console_printf(sh->con, "schedtest: %s (1 tick per task)\n", sched_trace);
    } else {
        task_destroy(a);
        task_destroy(b);
        console_printf(sh->con, "schedtest: cannot allocate task stacks\n");
    }
}

static void shell_print_ticks(SHELL *sh) {
    console_printf(sh->con, "PIT status: %s\n", timer_hz() ? "enabled" : "disabled");
    console_printf(sh->con, "PIT hz:     %u\n", (unsigned int)timer_hz());
    console_printf(sh->con, "PIT ticks:  %u\n", (unsigned int)timer_ticks());
}

static void shell_print_uptime(SHELL *sh) {
    uint32_t hz = timer_hz();
    uint64_t ticks = timer_ticks();

    if (hz == 0) {
        console_printf(sh->con, "Uptime unavailable: PIT timer is disabled.\n");
        return;
    }

    uint64_t total_seconds = ticks / hz;
    uint64_t milliseconds = (ticks % hz) * 1000ULL / hz;
    uint64_t hours = total_seconds / 3600ULL;
    uint64_t minutes = (total_seconds % 3600ULL) / 60ULL;
    uint64_t seconds = total_seconds % 60ULL;

    console_printf(sh->con, "Uptime: %u:%u:%u.%u\n",
                   (unsigned int)hours,
                   (unsigned int)minutes,
                   (unsigned int)seconds,
                   (unsigned int)milliseconds);
    console_printf(sh->con, "Source: %u ticks at %u Hz\n",
                   (unsigned int)ticks,
                   (unsigned int)hz);
}

static void shell_enable_pit(SHELL *sh) {
    if (timer_hz()) {
        console_printf(sh->con, "PIT IRQ0 timer is already enabled at %u Hz.\n",
                       (unsigned int)timer_hz());
        return;
    }

    crashlog_set_stage("shell runtime");
    crashlog_set_action("piton", "before timer_start");

    interrupts_disable();
    timer_start(SHELL_PIT_HZ);

    crashlog_set_action("piton", "before sti");
    interrupts_enable();

    crashlog_set_action("piton", "after sti");
    crashlog_mark_stable();

    console_printf(sh->con, "PIT IRQ0 timer enabled at %u Hz.\n",
                   (unsigned int)SHELL_PIT_HZ);
}

static void shell_disable_pit(SHELL *sh) {
    if (xhci_keyboard_active()) {
        console_write(sh->con, "PIT required for USB keyboard polling.\n");
        return;
    }
    if (!timer_hz()) {
        console_printf(sh->con, "PIT IRQ0 timer is already disabled.\n");
        return;
    }

    timer_stop();
    crashlog_mark_stable();

    console_printf(sh->con, "PIT IRQ0 timer disabled; scheduling is cooperative.\n");
}

static void shell_hex_dump(SHELL *sh, const uint8_t *buf, uint32_t bytes) {
    uint32_t i, j;

    for (i = 0; i < bytes; i += 16) {
        console_printf(sh->con, "%x: ", (unsigned int)i);

        for (j = 0; j < 16; j++) {
            if (i + j < bytes) {
                uint8_t b = buf[i + j];
                console_printf(sh->con, "%c%c ",
                    "0123456789ABCDEF"[b >> 4],
                    "0123456789ABCDEF"[b & 0x0F]);
            } else {
                console_printf(sh->con, "   ");
            }
        }

        console_printf(sh->con, " |");

        for (j = 0; j < 16 && (i + j) < bytes; j++) {
            uint8_t c = buf[i + j];
            if (c >= 32 && c <= 126) {
                console_printf(sh->con, "%c", c);
            } else {
                console_printf(sh->con, ".");
            }
        }

        console_printf(sh->con, "|\n");
    }
}

static void shell_run_ahci(SHELL *sh) {
    AHCI_INFO *info = ahci_get_state();
    if (!info->initialized) ahci_init(info);
    ahci_print_info(sh->con, info);
}

static void shell_run_ahciports(SHELL *sh) {
    AHCI_INFO *info = ahci_get_state();

    if (!info->initialized) {
        if (!ahci_init(info)) {
            console_printf(sh->con, "ahciports: init failed or controller not found\n");
            return;
        }
    }

    ahci_print_info(sh->con, info);
    ahci_print_ports(sh->con);
}

static void shell_run_ahciid(SHELL *sh, const char *args) {
    uint32_t port_no;
    AHCI_PORT_INFO pi;

    if (!args || !str_to_u32(args, &port_no)) {
        console_printf(sh->con, "Usage: ahciid <port>\n");
        return;
    }

    if (!ahci_get_state()->initialized) {
        if (!ahci_init(ahci_get_state())) {
            console_printf(sh->con, "ahciid: init failed or controller not found\n");
            return;
        }
    }

    if (!ahci_identify(port_no, &pi)) {
        console_printf(sh->con, "ahciid: identify failed on port %u\n",
                       (unsigned int)port_no);
        return;
    }

    console_printf(sh->con, "port %u:\n", (unsigned int)port_no);
    console_printf(sh->con, "  implemented:    %u\n", (unsigned int)pi.implemented);
    console_printf(sh->con, "  present:        %u\n", (unsigned int)pi.device_present);
    console_printf(sh->con, "  SATA:           %u\n", (unsigned int)pi.sata);
    console_printf(sh->con, "  ATAPI:          %u\n", (unsigned int)pi.atapi);
    console_printf(sh->con, "  signature:      %x\n", (unsigned int)pi.sig);
    console_printf(sh->con, "  ssts:           %x\n", (unsigned int)pi.ssts);
    console_printf(sh->con, "  tfd:            %x\n", (unsigned int)pi.tfd);

    if (pi.model[0]) {
        console_printf(sh->con, "  model:          %s\n", pi.model);
    }
    if (pi.serial[0]) {
        console_printf(sh->con, "  serial:         %s\n", pi.serial);
    }
    if (pi.firmware[0]) {
        console_printf(sh->con, "  firmware:       %s\n", pi.firmware);
    }

    console_printf(sh->con, "  lba28 sectors:  %u\n", (unsigned int)pi.sectors_28);
    console_printf(sh->con, "  lba48 sectors:  %u\n", (unsigned int)(pi.sectors_48 & 0xFFFFFFFFULL));
}

static void shell_run_readlba(SHELL *sh, const char *args) {
    uint32_t port_no;
    uint32_t lba;
    uint32_t count;
    uint8_t buf[AHCI_MAX_READ_SECTORS * 512];

    if (!parse_three_u32_args(args, &port_no, &lba, &count)) {
        console_printf(sh->con, "Usage: readlba <port> <lba> <count>\n");
        console_printf(sh->con, "count must be 1..8\n");
        return;
    }

    if (count == 0 || count > AHCI_MAX_READ_SECTORS) {
        console_printf(sh->con, "readlba: count must be 1..8\n");
        return;
    }

    if (!ahci_get_state()->initialized) {
        if (!ahci_init(ahci_get_state())) {
            console_printf(sh->con, "readlba: init failed or controller not found\n");
            return;
        }
    }

    if (!ahci_read(port_no, (uint64_t)lba, count, buf)) {
        console_printf(sh->con, "readlba: read failed (port=%u lba=%u count=%u)\n",
                       (unsigned int)port_no,
                       (unsigned int)lba,
                       (unsigned int)count);
        return;
    }

    console_printf(sh->con, "readlba: ok (port=%u lba=%u count=%u)\n",
                   (unsigned int)port_no,
                   (unsigned int)lba,
                   (unsigned int)count);

    shell_hex_dump(sh, buf, count * 512U);
}


static int parse_u32_or_name_arg(const char *args, uint32_t *index, char *name_out, uint32_t name_out_size) {
    uint32_t i = 0;
    uint32_t j = 0;

    if (!args) {
        return 0;
    }

    while (args[i] == ' ') {
        i++;
    }

    if (args[i] == '\0') {
        return 0;
    }

    while (args[i] && args[i] != ' ' && j + 1 < name_out_size) {
        name_out[j++] = args[i++];
    }
    name_out[j] = '\0';

    while (args[i] == ' ') {
        i++;
    }

    if (args[i] != '\0') {
        return 0;
    }

    if (str_to_u32(name_out, index)) {
        return 1;
    }

    return 2;
}

static BLOCK_DEVICE *shell_find_block_device(SHELL *sh, const char *arg) {
    uint32_t index = 0;
    char name[BLOCK_NAME_MAX];
    int mode;

    mode = parse_u32_or_name_arg(arg, &index, name, sizeof(name));
    if (mode == 0) {
        console_printf(sh->con, "Usage: blkid <dev>  or  blkread <dev> <lba> <count>\n");
        return 0;
    }

    if (mode == 1) {
        BLOCK_DEVICE *dev = block_get_device(index);
        if (!dev) {
            console_printf(sh->con, "block: device index %u not found\n", (unsigned int)index);
        }
        return dev;
    }

    {
        BLOCK_DEVICE *dev = block_find_by_name(name);
        if (!dev) {
            console_printf(sh->con, "block: device '%s' not found\n", name);
        }
        return dev;
    }
}

static void shell_run_blk(SHELL *sh) {
    block_print_devices(sh->con);
}

static void shell_run_blkid(SHELL *sh, const char *args) {
    BLOCK_DEVICE *dev = shell_find_block_device(sh, args);
    if (!dev) {
        return;
    }

    block_print_device_info(sh->con, dev);
}

static void shell_run_blkread(SHELL *sh, const char *args) {
    char dev_part[32];
    char lba_part[32];
    char count_part[32];
    uint32_t i = 0;
    uint32_t j = 0;
    uint32_t lba32 = 0;
    uint32_t count = 0;
    BLOCK_DEVICE *dev;
    uint8_t buf[AHCI_MAX_READ_SECTORS * AHCI_SECTOR_SIZE];

    if (!args) {
        console_printf(sh->con, "Usage: blkread <dev> <lba> <count>\n");
        return;
    }

    while (args[i] == ' ') i++;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(dev_part)) dev_part[j++] = args[i++];
    dev_part[j] = '\0';

    while (args[i] == ' ') i++;
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(lba_part)) lba_part[j++] = args[i++];
    lba_part[j] = '\0';

    while (args[i] == ' ') i++;
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(count_part)) count_part[j++] = args[i++];
    count_part[j] = '\0';

    while (args[i] == ' ') i++;
    if (args[i] != '\0') {
        console_printf(sh->con, "Usage: blkread <dev> <lba> <count>\n");
        return;
    }

    dev = shell_find_block_device(sh, dev_part);
    if (!dev) {
        return;
    }

    if (!str_to_u32(lba_part, &lba32) || !str_to_u32(count_part, &count)) {
        console_printf(sh->con, "Usage: blkread <dev> <lba> <count>\n");
        return;
    }

    if (count == 0 || count > AHCI_MAX_READ_SECTORS) {
        console_printf(sh->con, "blkread: count must be 1..8\n");
        return;
    }

    if (dev->sector_size != AHCI_SECTOR_SIZE) {
        console_printf(sh->con, "blkread: only 512-byte sectors are supported right now\n");
        return;
    }

    if (!block_read(dev, (uint64_t)lba32, count, buf)) {
        console_printf(sh->con, "blkread: read failed (dev=%s lba=%u count=%u)\n",
                       dev->name,
                       (unsigned int)lba32,
                       (unsigned int)count);
        return;
    }

    console_printf(sh->con, "blkread: ok (dev=%s lba=%u count=%u)\n",
                   dev->name,
                   (unsigned int)lba32,
                   (unsigned int)count);

    shell_hex_dump(sh, buf, count * AHCI_SECTOR_SIZE);
}

static PARTITION_INFO *shell_find_partition(SHELL *sh, const char *arg) {
    uint32_t index = 0;
    char name[PARTITION_NAME_MAX];
    int mode;

    mode = parse_u32_or_name_arg(arg, &index, name, sizeof(name));
    if (mode == 0) {
        console_printf(sh->con, "Usage: partinfo <part>\n");
        return 0;
    }

    if (mode == 1) {
        PARTITION_INFO *part = partition_get(index);
        if (!part) {
            console_printf(sh->con, "partition: index %u not found\n", (unsigned int)index);
        }
        return part;
    }

    {
        PARTITION_INFO *part = partition_find_by_name(name);
        if (!part) {
            console_printf(sh->con, "partition: '%s' not found\n", name);
        }
        return part;
    }
}

static void shell_run_part(SHELL *sh) {
    partition_print_all(sh->con);
}

static void shell_run_partscan(SHELL *sh) {
    STORAGE_GUARD();
    /* A scan reuses the partition table slots referenced by live mounts. */
    if (!vfs_umount_type("ext2")) {
        console_printf(sh->con, "partscan: ext2 volumes are busy\n");
        return;
    }
    if (!vfs_umount_type("fat32")) {
        ext2_mount_all();
        console_printf(sh->con, "partscan: FAT32 volumes are busy\n");
        return;
    }
    g_cwd_part = NULL;
    str_copy(g_cwd, "/", sizeof(g_cwd));
    uint32_t count = partition_scan_all();
    console_printf(sh->con, "partscan: found %u partition(s)\n", (unsigned int)count);
    partition_print_all(sh->con);
    console_printf(sh->con, "VFS: mounted %u FAT32 volume(s); working directory reset\n",
                   vfs_fat32_mount_all());
    ext2_mount_all();
}

static void shell_vls(SHELL *sh, const char *path) {
    if (!*path) {
        char mount[VFS_PATH_MAX];
        uint32_t i = 0;
        while (vfs_mount_point(i, mount, sizeof(mount))) {
            console_printf(sh->con, "  %s\n", mount);
            ++i;
        }
        if (!i) console_printf(sh->con, "vls: no mounted volumes\n");
        return;
    }
    int fd = vfs_open(path, VFS_O_RDONLY);
    if (fd < 0) {
        console_printf(sh->con, "vls: cannot open '%s'\n", path);
        return;
    }
    vfs_dirent_t item;
    int status;
    while ((status = vfs_readdir(fd, &item)) == 1) {
        console_printf(sh->con, "  %s  %s  size=%u\n", item.name,
                       item.type == VFS_TYPE_DIR ? "<DIR>" : "<FILE>", (unsigned)item.size);
    }
    if (!vfs_close(fd) || status < 0) console_printf(sh->con, "vls: directory read failed\n");
}

static void shell_vcat(SHELL *sh, const char *path) {
    int fd = vfs_open(path, VFS_O_RDONLY);
    if (fd < 0) {
        console_printf(sh->con, "vcat: cannot open '%s'\n", path);
        return;
    }
    char buf[512], last = '\n';
    unsigned shown = 0;
    int64_t n;
    do {
        unsigned left = 8192 - shown;
        n = vfs_read(fd, buf, left < sizeof(buf) ? left : sizeof(buf));
        if (n <= 0) break;
        for (int64_t i = 0; i < n; ++i) {
            last = buf[i];
            console_putchar(sh->con, last == '\n' || (last >= 32 && last <= 126) ? last : '.');
        }
        shown += (unsigned)n;
    } while (shown < 8192);
    if (last != '\n') console_putchar(sh->con, '\n');
    if (shown == 8192 && (n = vfs_read(fd, buf, 1)) > 0)
        console_printf(sh->con, "[vcat] truncated at 8192 bytes\n");
    if (!vfs_close(fd) || n < 0) console_printf(sh->con, "vcat: file read failed\n");
}

static void shell_vappend(SHELL *sh, const char *args) {
    char path[SHELL_INPUT_MAX];
    unsigned i = 0;
    while (*args && *args != ' ' && i + 1 < sizeof(path)) path[i++] = *args++;
    path[i] = 0;
    while (*args == ' ') ++args;
    if (!i || !*args) {
        console_printf(sh->con, "Usage: vappend <path> <text>\n");
        return;
    }
    unsigned len = 0;
    while (args[len]) ++len;
    int fd = vfs_open(path, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_APPEND);
    if (fd < 0) {
        console_printf(sh->con, "vappend: cannot open '%s'\n", path);
        return;
    }
    int64_t n = vfs_write(fd, args, len);
    if (!vfs_close(fd) || n != len) console_printf(sh->con, "vappend: write failed\n");
    else console_printf(sh->con, "appended %u bytes\n", len);
}

static void shell_run_partinfo(SHELL *sh, const char *args) {
    PARTITION_INFO *part = shell_find_partition(sh, args);
    if (!part) {
        return;
    }

    partition_print_info(sh->con, part);
}

static int shell_parse_part_and_optional_path(SHELL *sh,
                                              const char *args,
                                              PARTITION_INFO **out_part,
                                              char *path_out,
                                              uint32_t path_out_size) {
    uint32_t i = 0;
    uint32_t j = 0;
    char part_arg[PARTITION_NAME_MAX];

    if (!args || !out_part || !path_out || path_out_size == 0) {
        return 0;
    }

    while (args[i] == ' ') {
        i++;
    }

    while (args[i] && args[i] != ' ' && j + 1 < sizeof(part_arg)) {
        part_arg[j++] = args[i++];
    }
    part_arg[j] = '\0';

    if (part_arg[0] == '\0') {
        return 0;
    }

    *out_part = shell_find_partition(sh, part_arg);
    if (!*out_part) {
        return 0;
    }

    while (args[i] == ' ') {
        i++;
    }

    j = 0;
    while (args[i] && j + 1 < path_out_size) {
        path_out[j++] = args[i++];
    }
    path_out[j] = '\0';
    return 1;
}

static int shell_parse_part_and_required_path(SHELL *sh,
                                              const char *args,
                                              PARTITION_INFO **out_part,
                                              char *path_out,
                                              uint32_t path_out_size) {
    if (!shell_parse_part_and_optional_path(sh, args, out_part, path_out, path_out_size)) {
        return 0;
    }

    if (path_out[0] == '\0') {
        return 0;
    }

    return 1;
}

static void shell_run_fatinfo(SHELL *sh, const char *args) {
    PARTITION_INFO *part;
    FAT32_FS fs;

    if (!args || !*args) {
        console_printf(sh->con, "Usage: fatinfo <part>\n");
        return;
    }

    part = shell_find_partition(sh, args);
    if (!part) {
        return;
    }

    if (!fat32_mount(part, &fs)) {
        console_printf(sh->con, "fatinfo: failed to mount FAT32 on %s\n", part->name);
        return;
    }

    fat32_print_info(sh->con, &fs);
}

static void shell_run_fatls(SHELL *sh, const char *args) {
    PARTITION_INFO *part;
    char path[128];

    if (!args || !*args) {
        console_printf(sh->con, "Usage: fatls <part> [path]\n");
        return;
    }

    if (!shell_parse_part_and_optional_path(sh, args, &part, path, sizeof(path))) {
        console_printf(sh->con, "Usage: fatls <part> [path]\n");
        return;
    }

    if (!fat32_list_directory(sh->con, part, path[0] ? path : "/")) {
        console_printf(sh->con, "fatls: cannot list '%s' on %s\n",
                       path[0] ? path : "/",
                       part->name);
    }
}

static void shell_run_fatcat(SHELL *sh, const char *args) {
    PARTITION_INFO *part;
    char path[128];

    if (!args || !*args) {
        console_printf(sh->con, "Usage: fatcat <part> <path>\n");
        return;
    }

    if (!shell_parse_part_and_required_path(sh, args, &part, path, sizeof(path))) {
        console_printf(sh->con, "Usage: fatcat <part> <path>\n");
        return;
    }

    if (!fat32_cat_file(sh->con, part, path)) {
        console_printf(sh->con, "fatcat: cannot read '%s' on %s\n", path, part->name);
    }
}

static void shell_run_fatwrite(SHELL *sh, const char *args) {
    PARTITION_INFO *part;
    char part_name[PARTITION_NAME_MAX];
    char path[128];
    const char *text;
    uint32_t i = 0;
    uint32_t j;
    uint32_t text_len;

    if (!args || !*args) {
        console_printf(sh->con, "Usage: fatwrite <part> <path> <text...>\n");
        return;
    }

    /* skip leading spaces */
    while (args[i] == ' ') i++;

    /* token 1: <part> */
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(part_name)) {
        part_name[j++] = args[i++];
    }
    part_name[j] = '\0';
    if (j == 0) {
        console_printf(sh->con, "Usage: fatwrite <part> <path> <text...>\n");
        return;
    }

    while (args[i] == ' ') i++;

    /* token 2: <path> (no spaces in FAT32 8.3 paths) */
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(path)) {
        path[j++] = args[i++];
    }
    path[j] = '\0';
    if (j == 0) {
        console_printf(sh->con, "Usage: fatwrite <part> <path> <text...>\n");
        return;
    }

    while (args[i] == ' ') i++;

    /* rest: text payload (kept verbatim, including inner spaces) */
    text = &args[i];
    if (!*text) {
        console_printf(sh->con,
            "fatwrite: empty payload (try 'fatwrite %s %s hello world')\n",
            part_name, path);
        return;
    }

    part = shell_find_partition(sh, part_name);
    if (!part) {
        console_printf(sh->con, "fatwrite: unknown partition '%s'\n", part_name);
        return;
    }

    text_len = 0;
    while (text[text_len]) text_len++;

    if (!fat32_write_file(sh->con, part, path, text, text_len)) {
        console_printf(sh->con, "fatwrite: failed on '%s'\n", path);
    }
}

static void shell_run_fatrename(SHELL *sh, const char *args) {
    PARTITION_INFO *part;
    char part_name[PARTITION_NAME_MAX];
    char old_path[128];
    char new_path[128];
    uint32_t i = 0;
    uint32_t j;

    if (!args || !*args) {
        console_printf(sh->con, "Usage: fatrename <part> <old> <new>\n");
        return;
    }

    while (args[i] == ' ') i++;
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(part_name)) part_name[j++] = args[i++];
    part_name[j] = '\0';
    if (j == 0) { console_printf(sh->con, "Usage: fatrename <part> <old> <new>\n"); return; }

    while (args[i] == ' ') i++;
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(old_path)) old_path[j++] = args[i++];
    old_path[j] = '\0';
    if (j == 0) { console_printf(sh->con, "Usage: fatrename <part> <old> <new>\n"); return; }

    while (args[i] == ' ') i++;
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(new_path)) new_path[j++] = args[i++];
    new_path[j] = '\0';
    if (j == 0) { console_printf(sh->con, "Usage: fatrename <part> <old> <new>\n"); return; }

    part = shell_find_partition(sh, part_name);
    if (!part) {
        console_printf(sh->con, "fatrename: unknown partition '%s'\n", part_name);
        return;
    }

    if (!fat32_rename(sh->con, part, old_path, new_path)) {
        console_printf(sh->con, "fatrename: failed\n");
    }
}

static void shell_run_fattouch(SHELL *sh, const char *args) {
    PARTITION_INFO *part;
    char path[128];

    if (!args || !*args) {
        console_printf(sh->con, "Usage: fattouch <part> <path>\n");
        return;
    }
    if (!shell_parse_part_and_required_path(sh, args, &part, path, sizeof(path))) {
        console_printf(sh->con, "Usage: fattouch <part> <path>\n");
        return;
    }
    if (!fat32_create_file(sh->con, part, path)) {
        console_printf(sh->con, "fattouch: failed on '%s'\n", path);
    }
}

static void shell_run_fatrm(SHELL *sh, const char *args) {
    PARTITION_INFO *part;
    char path[128];

    if (!args || !*args) {
        console_printf(sh->con, "Usage: fatrm <part> <path>\n");
        return;
    }
    if (!shell_parse_part_and_required_path(sh, args, &part, path, sizeof(path))) {
        console_printf(sh->con, "Usage: fatrm <part> <path>\n");
        return;
    }
    if (!fat32_delete_file(sh->con, part, path)) {
        console_printf(sh->con, "fatrm: failed on '%s'\n", path);
    }
}

static void shell_run_fatview(SHELL *sh, const char *args) {
    PARTITION_INFO *part;
    char path[128];
    uint32_t page_lines = 0;

    if (!args || !*args) {
        console_printf(sh->con, "Usage: fatview [-N] <part> <path>\n");
        return;
    }

    while (*args == ' ') {
        args++;
    }

    if (*args == '-') {
        uint32_t n = 0;
        args++;

        if (*args < '0' || *args > '9') {
            console_printf(sh->con, "Usage: fatview [-N] <part> <path>\n");
            return;
        }

        while (*args >= '0' && *args <= '9') {
            n = n * 10u + (uint32_t)(*args - '0');
            args++;
        }

        while (*args == ' ') {
            args++;
        }

        if (n < 10) {
            n = 10;
        }
        if (n > 30) {
            n = 30;
        }

        page_lines = n;
    }

    if (!shell_parse_part_and_required_path(sh, args, &part, path, sizeof(path))) {
        console_printf(sh->con, "Usage: fatview [-N] <part> <path>\n");
        return;
    }

    if (!fat32_view_file(sh->con, part, path, page_lines)) {
        console_printf(sh->con, "fatview: cannot view '%s' on %s\n", path, part->name);
    }
}

static void shell_run_fatdump(SHELL *sh, const char *args) {
    PARTITION_INFO *part;
    char path[128];

    if (!args || !*args) {
        console_printf(sh->con, "Usage: fatdump <part> <path>\n");
        return;
    }

    if (!shell_parse_part_and_required_path(sh, args, &part, path, sizeof(path))) {
        console_printf(sh->con, "Usage: fatdump <part> <path>\n");
        return;
    }

    if (!fat32_dump_file(sh->con, part, path, 256U)) {
        console_printf(sh->con, "fatdump: cannot dump '%s' on %s\n", path, part->name);
    }
}

static void shell_run_fatstat(SHELL *sh, const char *args) {
    PARTITION_INFO *part;
    char path[128];

    if (!args || !*args) {
        console_printf(sh->con, "Usage: fatstat <part> <path>\n");
        return;
    }

    if (!shell_parse_part_and_required_path(sh, args, &part, path, sizeof(path))) {
        console_printf(sh->con, "Usage: fatstat <part> <path>\n");
        return;
    }

    if (!fat32_stat_path(sh->con, part, path)) {
        console_printf(sh->con, "fatstat: cannot stat '%s' on %s\n", path, part->name);
    }
}

/* ============================================================
 *  GNU-like filesystem commands (cd, ls, cp, mv, rm, cat)
 * ============================================================ */

static int shell_resolve_path(const char *input, char *out, uint32_t out_size) {
    uint32_t i = 0;
    if (!out_size) return 0;
    if (input[0] != '/') {
        while (g_cwd[i] && i + 1 < out_size) { out[i] = g_cwd[i]; i++; }
        if (i && out[i - 1] != '/' && i + 1 < out_size) out[i++] = '/';
    }
    while (*input && i + 1 < out_size) out[i++] = *input++;
    out[i] = '\0';
    return *input == '\0';
}

static PARTITION_INFO *shell_resolve_part(SHELL *sh, const char *name) {
    if (!name || !name[0]) {
        if (g_cwd_part) return g_cwd_part;
        console_printf(sh->con, "No current partition set. Use: cd <part> / or cd <part>\n");
        return NULL;
    }
    /* Try exact name first, then index-based lookup */
    PARTITION_INFO *part = partition_find_by_name(name);
    if (!part) {
        part = shell_find_partition(sh, name);
    }
    if (!part) {
        console_printf(sh->con, "ls: partition '%s' not found\n", name);
    }
    return part;
}

static void shell_run_cd(SHELL *sh, const char *args) {
    if (!args || !*args) {
        /* cd with no args — go to root of current partition */
        g_cwd[0] = '/';
        g_cwd[1] = '\0';
        if (g_cwd_part)
            console_printf(sh->con, "cd: %s:/\n", g_cwd_part->name);
        else
            console_printf(sh->con, "cd: / (no partition set)\n");
        return;
    }

    /* Parse: cd <part> or cd <part>/path or cd <path> */
    char part_name[SHELL_CWD_MAX];
    const char *subpath = NULL;
    uint32_t i = 0;

    while (args[i] == ' ') i++;

    /* Check if first token is a partition name */
    uint32_t j = 0;
    while (args[i] && args[i] != ' ' && args[i] != '/' && j + 1 < sizeof(part_name))
        part_name[j++] = args[i++];
    part_name[j] = '\0';

    PARTITION_INFO *part = shell_resolve_part(sh, part_name);
    if (!part) {
        /* Maybe it's a path on the current partition */
        if (g_cwd_part) {
            subpath = args;
            part = g_cwd_part;
            /* Re-parse — entire args is a path */
            i = 0;
            while (args[i] == ' ') i++;
            j = 0;
            while (args[i] && args[i] != ' ' && j + 1 < sizeof(part_name))
                part_name[j++] = args[i++];
            part_name[j] = '\0';
            subpath = part_name;
        } else {
            console_printf(sh->con, "cd: no partition. Usage: cd <part> or cd <part>/path\n");
            return;
        }
    }

    /* Check if there's a path after partition name */
    if (args[i] == '/') {
        subpath = &args[i];
    }

    g_cwd_part = part;

    if (subpath && subpath[0] == '/') {
        /* Absolute path within partition */
        uint32_t k = 0;
        while (subpath[k] && k < SHELL_CWD_MAX - 1) {
            g_cwd[k] = subpath[k];
            k++;
        }
        g_cwd[k] = '\0';
    } else if (subpath && subpath[0]) {
        /* Relative path */
        shell_resolve_path(subpath, g_cwd, SHELL_CWD_MAX);
    } else {
        /* Just partition — go to root */
        g_cwd[0] = '/';
        g_cwd[1] = '\0';
    }

    /* Validate: try to list the directory */
    if (!fat32_list_directory(sh->con, part, g_cwd)) {
        console_printf(sh->con, "cd: '%s' on %s is not a valid directory\n", g_cwd, part->name);
        g_cwd[0] = '/';
        g_cwd[1] = '\0';
        return;
    }

    console_printf(sh->con, "cd: %s:%s\n", part->name, g_cwd);
}

static void shell_run_ls(SHELL *sh, const char *args) {
    if (!g_cwd_part) {
        console_printf(sh->con, "ls: no partition set. Use 'cd <part>' first.\n");
        return;
    }

    char path[SHELL_CWD_MAX];
    const char *target = g_cwd;

    if (args && *args) {
        if (args[0] == '/') {
            /* Absolute path */
            uint32_t k = 0;
            while (args[k] && k < sizeof(path) - 1) { path[k] = args[k]; k++; }
            path[k] = '\0';
            target = path;
        } else {
            shell_resolve_path(args, path, sizeof(path));
            target = path;
        }
    }

    if (!fat32_list_directory(sh->con, g_cwd_part, target)) {
        console_printf(sh->con, "ls: cannot list '%s'\n", target);
    }
}

static void shell_run_cat(SHELL *sh, const char *args) {
    if (!g_cwd_part) {
        console_printf(sh->con, "cat: no partition set\n");
        return;
    }

    char path[SHELL_CWD_MAX];
    if (!args || !*args) {
        console_printf(sh->con, "cat: missing file argument\n");
        return;
    }

    if (args[0] == '/') {
        uint32_t k = 0;
        while (args[k] && k < sizeof(path) - 1) { path[k] = args[k]; k++; }
        path[k] = '\0';
    } else {
        shell_resolve_path(args, path, sizeof(path));
    }

    if (!fat32_cat_file(sh->con, g_cwd_part, path)) {
        console_printf(sh->con, "cat: cannot read '%s'\n", path);
    }
}

static void shell_run_cp(SHELL *sh, const char *args) {
    /* cp <src> <dst> — both on current partition */
    char src_path[SHELL_CWD_MAX];
    char dst_path[SHELL_CWD_MAX];
    uint8_t *data = NULL;
    uint32_t data_size = 0;
    uint32_t i = 0;

    if (!g_cwd_part) {
        console_printf(sh->con, "cp: no partition set\n");
        return;
    }

    /* Parse src */
    while (args[i] == ' ') i++;
    uint32_t j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(src_path))
        src_path[j++] = args[i++];
    src_path[j] = '\0';

    /* Parse dst */
    while (args[i] == ' ') i++;
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(dst_path))
        dst_path[j++] = args[i++];
    dst_path[j] = '\0';

    if (!src_path[0] || !dst_path[0]) {
        console_printf(sh->con, "Usage: cp <src> <dst>\n");
        return;
    }

    /* Resolve paths */
    char src_resolved[SHELL_CWD_MAX];
    char dst_resolved[SHELL_CWD_MAX];
    if (src_path[0] == '/') {
        uint32_t k = 0; while (src_path[k] && k < sizeof(src_resolved)-1) { src_resolved[k] = src_path[k]; k++; }
        src_resolved[k] = '\0';
    } else {
        shell_resolve_path(src_path, src_resolved, sizeof(src_resolved));
    }
    if (dst_path[0] == '/') {
        uint32_t k = 0; while (dst_path[k] && k < sizeof(dst_resolved)-1) { dst_resolved[k] = dst_path[k]; k++; }
        dst_resolved[k] = '\0';
    } else {
        shell_resolve_path(dst_path, dst_resolved, sizeof(dst_resolved));
    }

    STORAGE_GUARD();
    /* Read source file */
    if (!fat32_read_file(g_cwd_part, src_resolved, &data, &data_size)) {
        console_printf(sh->con, "cp: cannot read '%s'\n", src_resolved);
        return;
    }

    /* Try to write dst (overwrite). If file doesn't exist, create first. */
    if (!fat32_write_file(sh->con, g_cwd_part, dst_resolved, data, data_size)) {
        if (fat32_create_file(sh->con, g_cwd_part, dst_resolved)) {
            if (!fat32_write_file(sh->con, g_cwd_part, dst_resolved, data, data_size)) {
                console_printf(sh->con, "cp: failed to write '%s'\n", dst_resolved);
                kfree(data);
                return;
            }
        } else {
            console_printf(sh->con, "cp: failed to create '%s'\n", dst_resolved);
            kfree(data);
            return;
        }
    }

    kfree(data);
    console_printf(sh->con, "cp: '%s' -> '%s' (%u bytes)\n", src_resolved, dst_resolved, data_size);
}

static void shell_run_mv(SHELL *sh, const char *args) {
    /* mv <old> <new> — rename within same partition */
    char old_path[SHELL_CWD_MAX];
    char new_path[SHELL_CWD_MAX];
    uint32_t i = 0;

    if (!g_cwd_part) {
        console_printf(sh->con, "mv: no partition set\n");
        return;
    }

    while (args[i] == ' ') i++;
    uint32_t j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(old_path))
        old_path[j++] = args[i++];
    old_path[j] = '\0';

    while (args[i] == ' ') i++;
    j = 0;
    while (args[i] && args[i] != ' ' && j + 1 < sizeof(new_path))
        new_path[j++] = args[i++];
    new_path[j] = '\0';

    if (!old_path[0] || !new_path[0]) {
        console_printf(sh->con, "Usage: mv <old> <new>\n");
        return;
    }

    /* Resolve paths */
    char old_resolved[SHELL_CWD_MAX];
    char new_resolved[SHELL_CWD_MAX];
    if (old_path[0] == '/') {
        uint32_t k = 0; while (old_path[k] && k < sizeof(old_resolved)-1) { old_resolved[k] = old_path[k]; k++; }
        old_resolved[k] = '\0';
    } else {
        shell_resolve_path(old_path, old_resolved, sizeof(old_resolved));
    }
    if (new_path[0] == '/') {
        uint32_t k = 0; while (new_path[k] && k < sizeof(new_resolved)-1) { new_resolved[k] = new_path[k]; k++; }
        new_resolved[k] = '\0';
    } else {
        shell_resolve_path(new_path, new_resolved, sizeof(new_resolved));
    }

    if (!fat32_rename(sh->con, g_cwd_part, old_resolved, new_resolved)) {
        console_printf(sh->con, "mv: failed to rename '%s' -> '%s'\n", old_resolved, new_resolved);
    }
}

static void shell_run_rm(SHELL *sh, const char *args) {
    if (!g_cwd_part) {
        console_printf(sh->con, "rm: no partition set\n");
        return;
    }

    char path[SHELL_CWD_MAX];
    if (!args || !*args) {
        console_printf(sh->con, "rm: missing file argument\n");
        return;
    }

    if (args[0] == '/') {
        uint32_t k = 0;
        while (args[k] && k < sizeof(path) - 1) { path[k] = args[k]; k++; }
        path[k] = '\0';
    } else {
        shell_resolve_path(args, path, sizeof(path));
    }

    if (!fat32_delete_file(sh->con, g_cwd_part, path)) {
        console_printf(sh->con, "rm: failed to delete '%s'\n", path);
    } else {
        console_printf(sh->con, "rm: deleted '%s'\n", path);
    }
}

static void shell_run_pwd(SHELL *sh) {
    if (g_cwd_part) {
        console_printf(sh->con, "%s:%s\n", g_cwd_part->name, g_cwd);
    } else {
        console_printf(sh->con, "(no partition set)\n");
    }
}

static void shell_run_touch(SHELL *sh, const char *args) {
    if (!g_cwd_part) {
        console_printf(sh->con, "touch: no partition set\n");
        return;
    }

    char path[SHELL_CWD_MAX];
    if (!args || !*args) {
        console_printf(sh->con, "touch: missing file argument\n");
        return;
    }

    if (!shell_resolve_path(args, path, sizeof(path))) {
        console_printf(sh->con, "touch: path too long\n");
        return;
    }
    if (!fat32_touch_file(g_cwd_part, path)) {
        console_printf(sh->con, "touch: cannot touch '%s'\n", path);
        return;
    }
    console_printf(sh->con, "touch: '%s'\n", path);
}


static void shell_execute(SHELL *sh) {
    if (sh->length == 0) {
        return;
    }

    shell_history_add(sh->input);
    shell_history_reset_navigation();

    if (str_eq(sh->input, "help")) {
        shell_print_help(sh);
        return;
    }

    if (str_eq(sh->input, "clear") || str_starts_with(sh->input, "clear ")) {
        int mode = clear_option(sh->input[5] ? sh->input + 6 : NULL);
        if (!mode || mode == CLEAR_SHOW_HELP)
            console_write(sh->con, "Usage: " CLEAR_USAGE "\n" CLEAR_HELP "\n");
        if (mode & CLEAR_SCREEN) console_clear(sh->con);
        if (mode & CLEAR_HISTORY) {
            g_history_count = 0;
            for (unsigned i = 0; i < sizeof(g_history); ++i) ((char *)g_history)[i] = 0;
            for (unsigned i = 0; i < sizeof(g_history_saved_input); ++i) g_history_saved_input[i] = 0;
        }
        return;
    }

    if (str_eq(sh->input, "rotate") || str_starts_with(sh->input, "rotate ")) {
        uint32_t angle;
        if (!parse_rotation(sh->input[6] ? sh->input + 7 : NULL, &angle) ||
            !console_rotate(sh->con, angle)) console_write(sh->con, "Usage: " ROTATE_USAGE "\n");
        return;
    }
    if (str_eq(sh->input, "acpi")) {
        acpi_print_info(sh->con);
        return;
    }
    if (str_eq(sh->input, "memmap")) {
        dump_memory_map(sh->con, sh->boot_info);
        return;
    }
    if (str_eq(sh->input, "regions")) {
        pmm_dump(sh->con);
        return;
    }
    if (str_eq(sh->input, "mem")) {
        shell_print_mem(sh);
        return;
    }

    if (str_eq(sh->input, "pmm")) {
        shell_print_pmm(sh);
        return;
    }

    if (str_eq(sh->input, "vmmtest")) {
        shell_vmmtest(sh);
        return;
    }

    if (str_eq(sh->input, "alloc")) {
        void *p = pmm_alloc_page();
    
        if (!p) {
            console_printf(sh->con, "alloc failed\n");
            return;
        }
    
        console_printf(sh->con, "allocated page: %p\n", p);
    
        uint64_t *x = (uint64_t*)p;
        *x = 0xDEADBEEFCAFEBABEULL;
    
        console_printf(sh->con, "write ok, value=%p\n", (void*)(uintptr_t)(*x));
        return;
    }

    if (str_eq(sh->input, "pf")) {
        console_printf(sh->con, "triggering page fault...\n");
    
        volatile uint64_t *bad = (uint64_t*)0xFFFFFFFFFFFFF000ULL;
        *bad = 0x1234ULL;
    
        return;
    }

    if (str_eq(sh->input, "kmem")) {
        shell_print_kmem(sh);
        return;
    }

    if (str_eq(sh->input, "ktest")) {
        shell_run_ktest(sh);
        return;
    }

    if (str_eq(sh->input, "pci")) {
        shell_run_pci_scan(sh);
        return;
    }

    if (str_starts_with(sh->input, "pcidump ")) {
        shell_run_pcidump(sh, sh->input + 8);
        return;
    }

    if (str_eq(sh->input, "vls") || str_starts_with(sh->input, "vls ")) {
        shell_vls(sh, sh->input + (sh->input[3] ? 4 : 3));
        return;
    }
    if (str_starts_with(sh->input, "run ")) {
        uint32_t pid = process_spawn(sh->input + 4), status;
        if (!pid) console_printf(sh->con, "run: cannot load '%s'\n", sh->input + 4);
        else if (process_wait(pid, &status))
            console_printf(sh->con, "run: pid %u exited with status %u\n", pid, status);
        else console_printf(sh->con, "run: wait failed\n");
        return;
    }

    if (str_starts_with(sh->input, "vcat ")) {
        shell_vcat(sh, sh->input + 5);
        return;
    }
    if (str_starts_with(sh->input, "vappend ")) {
        shell_vappend(sh, sh->input + 8);
        return;
    }
    if (str_starts_with(sh->input, "fatinfo ")) {
        shell_run_fatinfo(sh, sh->input + 8);
        return;
    }

    if (str_starts_with(sh->input, "fatls ")) {
        shell_run_fatls(sh, sh->input + 6);
        return;
    }

    if (str_starts_with(sh->input, "fatstat ")) {
        shell_run_fatstat(sh, sh->input + 8);
        return;
    }
    
    if (str_starts_with(sh->input, "fatview ")) {
        shell_run_fatview(sh, sh->input + 8);
        return;
    }
    
    if (str_starts_with(sh->input, "fatdump ")) {
        shell_run_fatdump(sh, sh->input + 8);
        return;
    }

    if (str_starts_with(sh->input, "fatcat ")) {
        shell_run_fatcat(sh, sh->input + 7);
        return;
    }

    if (str_starts_with(sh->input, "fatwrite ")) {
        shell_run_fatwrite(sh, sh->input + 9);
        return;
    }

    if (str_starts_with(sh->input, "fatrename ")) {
        shell_run_fatrename(sh, sh->input + 10);
        return;
    }

    if (str_starts_with(sh->input, "fattouch ")) {
        shell_run_fattouch(sh, sh->input + 9);
        return;
    }
    if (str_starts_with(sh->input, "fatrm ")) {
        shell_run_fatrm(sh, sh->input + 6);
        return;
    }

    if (str_eq(sh->input, "ahci")) {
        shell_run_ahci(sh);
        return;
    }

    if (str_eq(sh->input, "ahciports")) {
        shell_run_ahciports(sh);
        return;
    }

    if (str_starts_with(sh->input, "ahciid ")) {
        shell_run_ahciid(sh, sh->input + 7);
        return;
    }

    if (str_starts_with(sh->input, "readlba ")) {
        shell_run_readlba(sh, sh->input + 8);
        return;
    }

    if (str_eq(sh->input, "blk")) {
        shell_run_blk(sh);
        return;
    }

    if (str_starts_with(sh->input, "blkid ")) {
        shell_run_blkid(sh, sh->input + 6);
        return;
    }

    if (str_starts_with(sh->input, "blkread ")) {
        shell_run_blkread(sh, sh->input + 8);
        return;
    }

    if (str_eq(sh->input, "part")) {
        shell_run_part(sh);
        return;
    }

    if (str_eq(sh->input, "partscan")) {
        shell_run_partscan(sh);
        return;
    }

    if (str_starts_with(sh->input, "partinfo ")) {
        shell_run_partinfo(sh, sh->input + 9);
        return;
    }

    if (str_eq(sh->input, "e1000")) {
        shell_run_e1000(sh);
        return;
    }

    if (str_eq(sh->input, "e1000dump")) {
        shell_run_e1000dump(sh);
        return;
    }

    if (str_eq(sh->input, "e1000rings")) {
        shell_run_e1000rings(sh);
        return;
    }

    if (str_eq(sh->input, "e1000tx")) {
        shell_run_e1000tx(sh);
        return;
    }

    if (str_starts_with(sh->input, "arpwho ")) {
        shell_run_arpwho(sh, sh->input + 7);
        shell_reset_input(sh);
        return;
    }

    if (str_eq(sh->input, "net")) {
        shell_run_net(sh);
        shell_reset_input(sh);
        return;
    }

    if (str_eq(sh->input, "ipcfg")) {
        shell_run_ipcfg(sh);
        shell_reset_input(sh);
        return;
    }

    if (str_starts_with(sh->input, "ipset ")) {
        shell_run_ipset(sh, sh->input + 6);
        shell_reset_input(sh);
        return;
    }

    if (str_starts_with(sh->input, "dnsset ")) {
        shell_run_dnsset(sh, sh->input + 7);
        shell_reset_input(sh);
        return;
    }

    if (str_eq(sh->input, "arp")) {
        shell_run_arp(sh);
        shell_reset_input(sh);
        return;
    }

    if (str_eq(sh->input, "arpclear")) {
        shell_run_arpclear(sh);
        shell_reset_input(sh);
        return;
    }

    if (str_starts_with(sh->input, "ping ")) {
        shell_run_ping(sh, sh->input + 5);
        shell_reset_input(sh);
        return;
    }

    if (str_starts_with(sh->input, "resolve ")) {
        shell_run_resolve(sh, sh->input + 8);
        return;
    }

    if (str_eq(sh->input, "ticks")) {
        shell_print_ticks(sh);
        return;
    }

    if (str_eq(sh->input, "sleep") || str_starts_with(sh->input, "sleep ")) {
        uint32_t ms;
        if (!sh->input[5] || !str_to_u32(sh->input + 6, &ms))
            console_printf(sh->con, "Usage: sleep <ms>\n");
        else if (!sched_sleep_ms(ms))
            console_printf(sh->con, "sleep: timer unavailable or wait interrupted\n");
        return;
    }

    if (str_eq(sh->input, "schedtest")) {
        shell_test_scheduler(sh);
        return;
    }

    if (str_eq(sh->input, "uptime")) {
        shell_print_uptime(sh);
        return;
    }

    if (str_eq(sh->input, "piton")) {
        shell_enable_pit(sh);
        return;
    }

    if (str_eq(sh->input, "pitoff")) {
        shell_disable_pit(sh);
        return;
    }

    if (str_eq(sh->input, "panic")) {
        panic("Manual panic triggered from shell");
    }

    if (str_eq(sh->input, "halt")) {
        console_printf(sh->con, "CPU halted.\n");
        for (;;) {
            __asm__ __volatile__("hlt");
        }
    }

    if (str_eq(sh->input, "reboot") || str_eq(sh->input, "shutdown")) {
        power_stop(str_eq(sh->input, "reboot"));
        console_printf(sh->con, "Power operation failed: disk flush or unsupported hardware\n");
        return;
    }

    if (str_starts_with(sh->input, "echo ")) {
        console_printf(sh->con, "%s\n", sh->input + 5);
        return;
    }

    if (str_eq(sh->input, "echo")) {
        console_printf(sh->con, "\n");
        return;
    }

    /* GNU-like filesystem commands */
    if (str_starts_with(sh->input, "cd ")) {
        shell_run_cd(sh, sh->input + 3);
        return;
    }
    if (str_eq(sh->input, "cd")) {
        shell_run_cd(sh, NULL);
        return;
    }

    if (str_starts_with(sh->input, "ls ")) {
        shell_run_ls(sh, sh->input + 3);
        return;
    }
    if (str_eq(sh->input, "ls")) {
        shell_run_ls(sh, NULL);
        return;
    }

    if (str_starts_with(sh->input, "cat ")) {
        shell_run_cat(sh, sh->input + 4);
        return;
    }

    if (str_starts_with(sh->input, "cp ")) {
        shell_run_cp(sh, sh->input + 3);
        return;
    }

    if (str_starts_with(sh->input, "mv ")) {
        shell_run_mv(sh, sh->input + 3);
        return;
    }

    if (str_starts_with(sh->input, "rm ")) {
        shell_run_rm(sh, sh->input + 3);
        return;
    }

    if (str_eq(sh->input, "pwd")) {
        shell_run_pwd(sh);
        return;
    }

    if (str_eq(sh->input, "touch") || str_starts_with(sh->input, "touch ")) {
        const char *args = sh->input + 5;
        while (*args == ' ') args++;
        shell_run_touch(sh, args);
        return;
    }

    /* TCC commands */
    if (str_starts_with(sh->input, "cc ") || str_eq(sh->input, "cc")) {
        shell_tcc_dispatch(sh);
        return;
    }

    /* CFE Editor */
    if (str_starts_with(sh->input, "cfe ")) {
        const char *args = sh->input + 4;
        char part_arg[PARTITION_NAME_MAX];
        char file_arg[FAT32_NAME_MAX];
        int vim_preset = 0;
        uint32_t i = 0;

        while (args[i] == ' ') i++;
        uint32_t j = 0;
        while (args[i] && args[i] != ' ' && j + 1 < sizeof(part_arg)) part_arg[j++] = args[i++];
        part_arg[j] = '\0';
        if (args[i] && args[i] != ' ') {
            console_printf(sh->con, "cfe: partition name too long\n");
            return;
        }

        while (args[i] == ' ') i++;
        j = 0;
        while (args[i] && args[i] != ' ' && j + 1 < sizeof(file_arg)) file_arg[j++] = args[i++];
        file_arg[j] = '\0';
        if (args[i] && args[i] != ' ') {
            console_printf(sh->con, "cfe: path too long\n");
            return;
        }

        /* Check for -kbp-vim flag */
        while (args[i] == ' ') i++;
        if (str_eq(&args[i], "-kbp-vim")) {
            vim_preset = 1;
        }

        if (!part_arg[0] || !file_arg[0] || (args[i] && !vim_preset)) {
            console_printf(sh->con, "Usage: cfe <part> <file> [-kbp-vim]\n");
            console_printf(sh->con, "Example: cfe p0 hello.c -kbp-vim\n");
            return;
        }

        PARTITION_INFO *part = partition_find_by_name(part_arg);
        if (!part) {
            part = shell_find_partition(sh, part_arg);
        }
        if (!part) return;

        char path[VFS_PATH_MAX] = "/";
        unsigned n = 1;
        for (i = 0; part->name[i]; ++i) path[n++] = part->name[i];
        if (file_arg[0] != '/') path[n++] = '/';
        for (i = 0; file_arg[i] && n < sizeof(path)-1; ++i) path[n++] = file_arg[i];
        if (file_arg[i]) { console_write(sh->con, "cfe: path too long\n"); return; }
        path[n] = 0;
        const char *argv[] = {"/cfe.elf", path, "-kbp-vim", NULL};
        uint32_t pid = process_spawn_argv(argv[0], argv, vim_preset ? 3 : 2), status;
        if (!pid || !process_wait(pid, &status) || status)
            console_write(sh->con, "cfe: failed; check /cfe.elf and file path\n");
        return;
    }

    console_printf(sh->con, "Unknown command: %s\n", sh->input);
    console_printf(sh->con, "Type 'help' for available commands.\n");
}

void shell_init(SHELL *sh, CONSOLE *con, BOOT_INFO *boot_info) {
    sh->con = con;
    sh->boot_info = boot_info;
    g_history_count = 0;
    shell_history_reset_navigation();
    shell_reset_input(sh);
}

void shell_prompt(SHELL *sh) {
    console_printf(sh->con, "\n> ");
}

void shell_handle_char(SHELL *sh, char ch) {
    if ((unsigned char)ch >= 0x80) {
        switch ((unsigned char)ch) {
            case KEY_F1:
                console_printf(sh->con, "\n[F1 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F2:
                console_printf(sh->con, "\n[F2 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F3:
                console_printf(sh->con, "\n[F3 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F4:
                console_printf(sh->con, "\n[F4 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F5:
                console_printf(sh->con, "\n[F5 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F6:
                console_printf(sh->con, "\n[F6 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F7:
                console_printf(sh->con, "\n[F7 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F8:
                console_printf(sh->con, "\n[F8 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F9:
                console_printf(sh->con, "\n[F9 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F10:
                console_printf(sh->con, "\n[F10 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F11:
                console_printf(sh->con, "\n[F11 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_F12:
                console_printf(sh->con, "\n[F12 pressed]\n");
                shell_prompt(sh);
                shell_replace_input_line(sh, sh->input);
                break;
            case KEY_ARROW_UP:
                shell_history_up(sh);
                break;
            case KEY_ARROW_DOWN:
                shell_history_down(sh);
                break;
            default:
                break;
        }

        return;
    }

    if (ch == '\r') {
        return;
    }

    if (ch == '\b') {
        if (sh->length > 0) {
            sh->length--;
            sh->input[sh->length] = '\0';
            console_backspace(sh->con);
        }
        return;
    }

    if (ch == '\n') {
        console_putchar(sh->con, '\n');
        shell_execute(sh);
        shell_reset_input(sh);
        shell_prompt(sh);
        return;
    }

    if (ch == '\t') {
        return;
    }

    if (sh->length + 1 >= SHELL_INPUT_MAX) {
        return;
    }

    shell_history_reset_navigation();

    sh->input[sh->length++] = ch;
    sh->input[sh->length] = '\0';
    console_putchar(sh->con, ch);
}
