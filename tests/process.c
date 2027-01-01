#include "check.h"
#include "../kernel/process.h"
#include "../kernel/pmm.h"
#include "../kernel/vfs.h"
#include "../kernel/userelf.h"
#include "../kernel/kheap.h"
#include "../common/version.h"
#include "../common/cfos_abi.h"

/* Exercise init's default shell and the interactive stdin path in QEMU. */
char __wrap_keyboard_getchar(void) {
    static const char input[] = "ok\023\030" "iX\216:wq\n" "y\023\030" "Tpwd\nexit 139\nls /\nexit 42\n";
    static unsigned i;
    CHECK(i < sizeof(input) - 1);
    return input[i++];
}

static int same_name(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static void script(const char *source, unsigned expected) {
    int fd = vfs_open("/tmp/test.sh", VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    unsigned n = 0;
    while (source[n]) ++n;
    CHECK(fd >= 0 && vfs_write(fd, source, n) == n && vfs_close(fd));
    const char *args[] = {"/sh.elf", "/tmp/test.sh", NULL};
    uint32_t pid = process_spawn_argv(args[0], args, 2), status;
    CHECK(pid && process_wait(pid, &status) && status == expected);
    CHECK(vfs_unlink(args[1]));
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
    int dev = vfs_open("/dev", VFS_O_RDONLY);
    vfs_dirent_t device;
    CHECK(dev >= 0 && vfs_readdir(dev, &device) == 1 && same_name(device.name, "console"));
    CHECK(!vfs_umount("/dev") && vfs_close(dev));
    dev = vfs_open("/dev/console", VFS_O_WRONLY);
    CHECK(dev >= 0 && vfs_write(dev, "ok\n", 3) == 3 && vfs_close(dev));
    int proc = vfs_open("/proc/version", VFS_O_RDONLY);
    char version[10] = {0};
    CHECK(proc >= 0 && vfs_read(proc, version, 4) == 4 &&
          vfs_read(proc, version + 4, 5) == 5 && same_name(version, "CoreForge"));
    CHECK(vfs_close(proc) && vfs_open("/proc/uptime", VFS_O_WRONLY) < 0);
    proc = vfs_open("/proc/abi", VFS_O_RDONLY);
    char abi[18] = {0};
    CHECK(proc >= 0 && vfs_read(proc, abi, 17) == 17 &&
          same_name(abi, "CFOS x86_64 ABI 1") && vfs_close(proc));
    proc = vfs_open("/proc/rtc", VFS_O_RDONLY);
    char stamp[17] = {0};
    CHECK(proc >= 0 && vfs_read(proc, stamp, 16) == 16 &&
          same_name(stamp, "2026-04-15 13:02") && vfs_close(proc));
    CHECK(vfs_mkdir("/tmp/sub", 0755));
    int temp = vfs_open("/tmp/sub/a", VFS_O_CREAT | VFS_O_RDWR);
    CHECK(temp >= 0 && !vfs_unlink("/tmp/sub/a") && !vfs_rmdir("/tmp/sub"));
    CHECK(vfs_seek(temp, 3, 0) == 3 && vfs_write(temp, "x", 1) == 1);
    CHECK(!vfs_seek(temp, 0, 0) && vfs_read(temp, version, 4) == 4 &&
          !version[0] && !version[2] && version[3] == 'x');
    CHECK(vfs_seek(temp, 4 << 20, 0) > 0 && vfs_write(temp, "x", 1) < 0);
    CHECK(vfs_close(temp) && vfs_unlink("/tmp/sub/a") && vfs_rmdir("/tmp/sub"));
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
    uint32_t children[PROCESS_LIMIT];
    for (unsigned i = 0; i < PROCESS_LIMIT; ++i) {
        children[i] = start(code, sizeof(code));
        while (task_get_by_tid(children[i])) task_yield();
    }
    CHECK(!process_spawn("/child.elf"));
    for (unsigned i = 0; i < PROCESS_LIMIT; ++i)
        CHECK(process_wait(children[i], &status) && status == children[i]);
    CHECK(!process_wait(0, NULL) && before == pmm_free_pages());
    uint32_t pid = start(file_code, (uintptr_t)file_end - (uintptr_t)file_code);
    CHECK(process_wait(pid, &status) && !status && vfs_unlink("/sd1p1/io.bin"));
    CHECK(pmm_free_pages() == before);
    test_elf();
    script("cc hello.c >/tmp/greeting\n", 0);
    char greeting[32] = {0};
    int greeting_fd = vfs_open("/tmp/greeting", VFS_O_RDONLY);
    CHECK(greeting_fd >= 0 && vfs_read(greeting_fd, greeting, sizeof(greeting)) == 18 &&
          same_name(greeting, "Hello, CoreForge!\n") && vfs_close(greeting_fd));
    CHECK(vfs_unlink("/tmp/greeting"));
    script("cfe /tmp/edit\ncfe /tmp/edit -kbp-vim\n", 0);
    int edited = vfs_open("/tmp/edit", VFS_O_RDONLY);
    char saved[5] = {0};
    CHECK(edited >= 0 && vfs_read(edited, saved, 4) == 3 && same_name(saved, "Xok"));
    CHECK(vfs_close(edited) && vfs_unlink("/tmp/edit"));
    script("cfe /sd1p1/edit.txt\n", 0);
    edited = vfs_open("/edit.txt", VFS_O_RDONLY);
    CHECK(edited >= 0 && vfs_read(edited, saved, 4) == 1 && saved[0] == 'y');
    CHECK(vfs_close(edited) && vfs_unlink("/edit.txt"));
    script("touch /tmp/src\necho hello >/tmp/src\ntouch /tmp/src\ncp /tmp/src /tmp/copy\n", 0);
    script("cp /tmp/src /tmp/src\n", 1);
    script("mv /tmp/copy /tmp/dst\ncat /tmp/dst | grep ell >/tmp/match\n", 0);
    int match = vfs_open("/tmp/match", VFS_O_RDONLY);
    char line[8] = {0};
    CHECK(match >= 0 && vfs_read(match, line, 7) == 6 && same_name(line, "hello\n"));
    CHECK(vfs_close(match) && vfs_unlink("/tmp/match") && vfs_unlink("/tmp/src") &&
          vfs_unlink("/tmp/dst") && !vfs_unlink("/tmp/copy"));
    script("ps >/tmp/ps\ntop -b >/tmp/top\nfree >/tmp/free\nuname >/tmp/uname\n", 0);
    const char *info[] = {"/tmp/ps", "/tmp/top", "/tmp/free", "/tmp/uname"};
    for (unsigned i = 0; i < 4; ++i) {
        vfs_stat_t data;
        if (i == 3) {
            char version[sizeof(CFOS_RELEASE "\n")] = {0};
            int fd = vfs_open(info[i], VFS_O_RDONLY);
            CHECK(fd >= 0 && vfs_read(fd, version, sizeof(version)) == sizeof(version)-1 &&
                  same_name(version, CFOS_RELEASE "\n") && vfs_close(fd));
        }
        CHECK(vfs_stat(info[i], &data) && data.size > 10 && vfs_unlink(info[i]));
    }
    script("echo 'a|b'|cat|cat\n", 0);
    script("echo bad |\n", 2);
    script("echo 'a|b'|cat|cat >/tmp/a\necho end>>/tmp/a\ncat </tmp/a >/tmp/b\n", 0);
    int output = vfs_open("/tmp/b", VFS_O_RDONLY);
    char content[12] = {0};
    CHECK(output >= 0 && vfs_read(output, content, sizeof(content)) == 8 &&
          same_name(content, "a|b\nend\n") && vfs_close(output));
    CHECK(vfs_unlink("/tmp/a") && vfs_unlink("/tmp/b"));
    script("echo x >\n", 2);
    script("echo async | cat >/tmp/job &\nwait\n", 0);
    output = vfs_open("/tmp/job", VFS_O_RDONLY);
    CHECK(output >= 0 && vfs_read(output, content, sizeof(content)) == 6 &&
          content[0] == 'a' && content[5] == '\n' && vfs_close(output));
    CHECK(vfs_unlink("/tmp/job"));
    script("export X='a b'\necho \"$X\" '$X' >/tmp/env\nunset X\n", 0);
    output = vfs_open("/tmp/env", VFS_O_RDONLY);
    CHECK(output >= 0 && vfs_read(output, content, sizeof(content)) == 7 &&
          content[1] == ' ' && content[4] == '$' && content[5] == 'X' && vfs_close(output));
    CHECK(vfs_unlink("/tmp/env"));
    script("export PATH=/tmp:/sd1p1\nsh -c 'exit 37'\necho $? >/tmp/result\n",0);
    output = vfs_open("/tmp/result", VFS_O_RDONLY);
    CHECK(output >= 0 && vfs_read(output,content,sizeof content) == 3 &&
          content[0]=='3' && content[1]=='7' && content[2]=='\n' && vfs_close(output));
    CHECK(vfs_unlink("/tmp/result"));
    script("export PATH=/tmp\necho absent\n",127);
    pid = process_spawn("/dmesg.elf");
    CHECK(pid && process_wait(pid, &status) && !status);
    CHECK(!process_spawn("/sd1p1/missing"));
    pid = process_spawn("/sd1p1/parent.elf");
    CHECK(pid && process_wait(pid, &status) && !status);
    pid = process_spawn("/sd1p1/libtest.elf");
    CHECK(pid && process_wait(pid, &status) && !status);
    output = vfs_open("/tmp/at-exit", VFS_O_RDONLY);
    CHECK(output >= 0 && vfs_read(output, content, sizeof(content)) == 11 && vfs_close(output));
    for (unsigned i = 0; i < 11; ++i) CHECK(content[i] == "secondfirst"[i]);
    CHECK(vfs_unlink("/tmp/at-exit"));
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
    CHECK(vfs_unlink("/tmp/at-exit"));
    const char *sh_args[] = {"/sd1p1/sh.elf", "/sd1p1/sh_test.sh", NULL};
    pid = process_spawn_argv("/sd1p1/sh.elf", sh_args, 2);
    CHECK(pid && process_wait(pid, &status) && !status);
    CHECK(vfs_unlink("/tmp/at-exit"));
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
