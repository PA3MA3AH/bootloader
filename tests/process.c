#include "check.h"
#include "../kernel/process.h"
#include "../kernel/pmm.h"
#include "../kernel/vfs.h"
#include "../kernel/userelf.h"
#include "../kernel/kheap.h"
#include "../common/cfos_abi.h"

/* Exercise init's default shell and the interactive stdin path in QEMU. */
char __wrap_keyboard_getchar(void) {
    static const char input[] = "pwd\nls /\nexit 42\n";
    static unsigned i;
    CHECK(i < sizeof(input) - 1);
    return input[i++];
}

static int same_name(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static void test_elf(void) {
    vfs_stat_t st;
    CHECK(vfs_stat("/sd1p1/child.elf", &st) && st.size > 4096);
    size_t n = st.size;
    uint64_t pc, before = pmm_free_pages();
    address_space_t *s = elf_load("/sd1p1/child.elf", &pc);
    CHECK(s && pc == USER_BASE + 0x200000);
    uint32_t pid = process_start("child", s, pc), status;
    CHECK(pid && process_wait(pid, &status) && status == 37);
    CHECK(before == pmm_free_pages());
    uint8_t *bad = kmalloc(n);
    CHECK(bad);
    int fd = vfs_open("/sd1p1/child.elf", VFS_O_RDONLY);
    CHECK(fd >= 0 && vfs_read(fd, bad, n) == (int64_t)n && vfs_close(fd));
    /* Bad magic/class, machine, entry, phoff, WX, file offset, VA,
     * memsz, alignment and forbidden DYNAMIC in the second header. */
    const unsigned offsets[] = {0, 4, 18, 31, 39, 68, 79, 87, 111, 112, 120};
    for (unsigned i = 0; i < sizeof(offsets)/sizeof(offsets[0]); ++i) {
        unsigned off = offsets[i];
        uint8_t original = bad[off];
        bad[off] = off == 68 ? 7 : off == 120 ? 2 : 0xff;
        CHECK(!elf_prepare(bad, n, &pc) && before == pmm_free_pages());
        bad[off] = original;
    }
    CHECK(!elf_prepare(bad, 63, &pc) && !elf_prepare(bad, 4096, &pc));
    kfree(bad);
}

extern const uint8_t file_code[], file_end[];
__asm__(".pushsection .rodata\n"
    "file_code: mov $3,%eax; lea 2f(%rip),%rdi; mov $12,%esi; int $0x80\n"
    "cmp $3,%rax; jne 1f; mov %eax,%edi\n"
    "mov $2,%eax; lea 3f(%rip),%rsi; mov $4,%edx; int $0x80; cmp $4,%rax; jne 1f\n"
    "mov $4,%eax; int $0x80; test %rax,%rax; jne 1f\n"
    "mov $3,%eax; lea 2f(%rip),%rdi; mov $1,%esi; int $0x80; cmp $3,%rax; jne 1f\n"
    "mov %eax,%edi; mov $1,%eax; lea 3f(%rip),%rsi; int $0x80; cmp $-1,%rax; jne 1f\n"
    "mov $1,%eax; mov $0x7fffffffeffe,%rsi; int $0x80; cmp $-1,%rax; jne 1f\n"
    "mov $1,%eax; lea -8(%rsp),%rsi; int $0x80; cmp $4,%rax; jne 1f\n"
    "cmpl $0x12345678,(%rsi); jne 1f\n"
    "mov $1,%eax; int $0x80; test %rax,%rax; jne 1f\n"
    "mov $2,%eax; mov $1,%edi; lea 4f(%rip),%rsi; int $0x80; cmp $4,%rax; jne 1f\n"
    "xor %edi,%edi; xor %eax,%eax; int $0x80; 1: ud2\n"
    "2: .asciz \"/sd1p1/io.bin\"\n3: .long 0x12345678\n4: .ascii \"OK!\\n\"\n"
    "file_end: .popsection\n");

static uint32_t start(const uint8_t *code, unsigned n) {
    address_space_t *s = space_create();
    CHECK(s && space_map(s, USER_BASE, USER_RX) && space_stack(s));
    uint8_t *dest = space_alias(s, USER_BASE, NULL);
    for (unsigned i = 0; i < n; ++i) dest[i] = code[i];
    uint32_t pid = process_start("test", s, USER_BASE);
    CHECK(pid && task_get_by_tid(pid)->process->parent == task_get_current()->tid);
    return pid;
}

void __wrap_syscall_init(void) {
    __real_syscall_init();
    uint64_t before = pmm_free_pages();
    /* Logical root "/" exposes the init.elf volume and keeps /sdXpY aliases. */
    {
        vfs_stat_t root_st, alias_st;
        CHECK(vfs_stat("/init.elf", &root_st) && root_st.type == VFS_TYPE_FILE);
        CHECK(vfs_stat("/sd1p1/init.elf", &alias_st) && alias_st.type == VFS_TYPE_FILE);
        CHECK(root_st.size == alias_st.size);
        int root_fd = vfs_open("/", VFS_O_RDONLY);
        CHECK(root_fd >= 0);
        vfs_dirent_t item;
        int saw_init = 0, saw_sh = 0;
        while (vfs_readdir(root_fd, &item) == 1) {
            if (same_name(item.name, "INIT.ELF") && item.type == VFS_TYPE_FILE) saw_init = 1;
            if (same_name(item.name, "SH.ELF") && item.type == VFS_TYPE_FILE) saw_sh = 1;
        }
        CHECK(vfs_close(root_fd) && saw_init && saw_sh);
        CHECK(vfs_create("/rootfile", 0644));
        CHECK(vfs_stat("/sd1p1/rootfile", &alias_st) && alias_st.type == VFS_TYPE_FILE);
        CHECK(vfs_unlink("/rootfile") && !vfs_stat("/rootfile", &root_st));
        CHECK(vfs_mkdir("/rootdir", 0755));
        CHECK(vfs_stat("/sd1p1/rootdir", &alias_st) && alias_st.type == VFS_TYPE_DIR);
        CHECK(vfs_rmdir("/rootdir") && !vfs_stat("/rootdir", &root_st));
    }
    /* getpid; save eax in edi; yield; exit(saved PID) */
    const uint8_t code[] = {0xb8,5,0,0,0,0xcd,0x80,0x89,0xc7,0xb8,11,0,0,0,0xcd,0x80,
                            0x31,0xc0,0xcd,0x80,0x0f,0x0b};
    CHECK(!process_wait(0, NULL) && !process_wait(task_get_current()->tid, NULL));
    for (unsigned round = 0; round < PROCESS_LIMIT + 1; ++round) {
        uint32_t a = start(code, sizeof(code));
        uint32_t b = start((uint8_t[]){0x0f,0x0b}, 2);
        if (!round) {
            process_t *pa = task_get_by_tid(a)->process, *pb = task_get_by_tid(b)->process;
            CHECK(process_fd(pa, 0) == FD_KEYBOARD && process_fd(pb, 2) == FD_CONSOLE);
            CHECK(process_fd(pa, UINT64_MAX) == FD_UNUSED);
            CHECK(process_open(pa, "/sd1p1/test", VFS_O_RDWR | VFS_O_CREAT) == 3);
            CHECK(process_fd(pb, 3) == FD_UNUSED);
            CHECK(process_open(pb, "/sd1p1/test", VFS_O_RDONLY) == 3);
            CHECK(process_fd(pa, 3) != process_fd(pb, 3));
            CHECK(process_close(pa, 3) && !process_close(pa, 3));
            for (int i = 3; i < PROCESS_FDS; ++i)
                CHECK(process_open(pa, "/sd1p1/test", VFS_O_RDONLY) == i);
            CHECK(process_open(pa, "/sd1p1/test", VFS_O_RDONLY) == -1);
        }
        uint32_t status;
        CHECK(a != b && process_wait(a, &status) && status == a);
        CHECK(!task_get_by_tid(b) && process_wait(b, &status) && status == 134);
        CHECK(!process_wait(a, NULL) && !process_wait(b, NULL));
        if (!round) CHECK(vfs_unlink("/sd1p1/test"));
        CHECK(before == pmm_free_pages());
    }
    uint32_t status;
    uint32_t any_a = start(code, sizeof(code)), any_b = start(code, sizeof(code));
    CHECK(any_a && any_b && any_a != any_b);
    uint32_t any_s1 = 0, any_s2 = 0;
    CHECK(process_wait(0, &any_s1) && (any_s1 == any_a || any_s1 == any_b));
    CHECK(process_wait(0, &any_s2) &&
          any_s2 == (any_s1 == any_a ? any_b : any_a));
    CHECK(!process_wait(0, NULL) && before == pmm_free_pages());
    uint32_t pid = start(file_code, (uintptr_t)file_end - (uintptr_t)file_code);
    CHECK(process_wait(pid, &status) && !status && vfs_unlink("/sd1p1/io.bin"));
    CHECK(pmm_free_pages() == before);
    test_elf();
    CHECK(!process_spawn("/sd1p1/missing"));
    pid = process_spawn("/sd1p1/parent.elf");
    CHECK(pid && process_wait(pid, &status) && !status);
    pid = process_spawn("/sd1p1/libtest.elf");
    CHECK(pid && process_wait(pid, &status) && !status);
    pid = process_spawn("/sd1p1/proc.elf");
    CHECK(pid && process_wait(pid, &status) && !status);
    /* Foreground SIGINT delivery wakes a blocked child and exits 130. */
    {
        const uint8_t loop[] = {0xb8, 10, 0, 0, 0, 0xbf, 0x60, 0xea, 0, 0,
                                0xcd, 0x80, 0xeb, 0xf4};
        uint32_t sig_pid = start(loop, sizeof(loop));
        CHECK(sig_pid);
        process_set_foreground(sig_pid);
        CHECK(process_signal_foreground(CFOS_SIGINT));
        CHECK(process_wait(sig_pid, &status) && status == 130);
    }
    pid = process_spawn_init();
    CHECK(pid && process_wait(pid, &status) && status == 42);
    const char *init_args[] = {"/sd1p1/init.elf", "/sd1p1/libtest.elf", NULL};
    pid = process_spawn_argv("/sd1p1/init.elf", init_args, 2);
    CHECK(pid && process_wait(pid, &status) && !status);
    const char *sh_args[] = {"/sd1p1/sh.elf", "/sd1p1/sh_test.sh", NULL};
    pid = process_spawn_argv("/sd1p1/sh.elf", sh_args, 2);
    CHECK(pid && process_wait(pid, &status) && !status);
    const char *scripts[] = {
        "/sd1p1/sh_ls.sh", "/sd1p1/sh_cat.sh", "/sd1p1/sh_echo.sh",
        "/sd1p1/sh_mkdir.sh",
    };
    for (unsigned i = 0; i < sizeof(scripts) / sizeof(scripts[0]); ++i) {
        const char *args[] = {"/sd1p1/sh.elf", scripts[i], NULL};
        pid = process_spawn_argv("/sd1p1/sh.elf", args, 2);
        CHECK(pid && process_wait(pid, &status) && !status);
    }
    /* Shell started through the logical root resolves relative paths there. */
    {
        vfs_stat_t root_st;
        const char *root_args[] = {"/sh.elf", "/sh_root.sh", NULL};
        pid = process_spawn_argv("/sh.elf", root_args, 2);
        CHECK(pid && process_wait(pid, &status) && !status);
        CHECK(vfs_stat("/relrootdir", &root_st) && root_st.type == VFS_TYPE_DIR);
        CHECK(vfs_stat("/relrootdir/Каталог с пробелами", &root_st) &&
              root_st.type == VFS_TYPE_DIR);
        CHECK(vfs_stat("/absrootdir", &root_st) && root_st.type == VFS_TYPE_DIR);
        const char *clean_args[] = {"/sh.elf", "/sh_root2.sh", NULL};
        pid = process_spawn_argv("/sh.elf", clean_args, 2);
        CHECK(pid && process_wait(pid, &status) && !status);
        CHECK(!vfs_stat("/relrootdir", &root_st) && !vfs_stat("/absrootdir", &root_st));
    }
    vfs_stat_t st;
    CHECK(vfs_stat("/sd1p1/newdir", &st) && st.type == VFS_TYPE_DIR);
    CHECK(vfs_stat("/sd1p1/note.txt", &st) && st.size == 16);
    const char *remove_script[] = {"/sd1p1/sh.elf", "/sd1p1/sh_rm.sh", NULL};
    pid = process_spawn_argv("/sd1p1/sh.elf", remove_script, 2);
    CHECK(pid && process_wait(pid, &status) && !status);
    CHECK(!vfs_stat("/sd1p1/note.txt", &st));
    const char *rmdir_script[] = {"/sd1p1/sh.elf", "/sd1p1/sh_rmdir.sh", NULL};
    pid = process_spawn_argv("/sd1p1/sh.elf", rmdir_script, 2);
    CHECK(pid && process_wait(pid, &status) && !status);
    CHECK(!vfs_stat("/sd1p1/newdir", &st));
    task_yield();
    CHECK(pmm_free_pages() == before);
    finish("PASS: processes, FD isolation, Ring 3 I/O, ELF64, spawn/wait/exit, sbrk, libc/crt0, init, shell and utilities\n", 16);
}
