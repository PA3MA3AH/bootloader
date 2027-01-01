#include "check.h"
#include "../kernel/process.h"
#include "../kernel/vfs.h"
#include "../kernel/pmm.h"
#include "../kernel/kheap.h"

static const char *input;
static int supervisor;
char __wrap_keyboard_getchar(void) {
    if (supervisor && input && !*input) {
        vfs_stat_t st;
        CHECK(vfs_stat("/home/bob/second-boot",&st) && st.uid == 1001 && st.size == 4);
        CHECK(vfs_stat("/root/second-boot",&st) && !st.uid && st.size == 5);
        finish("PASS: persisted logins, init restart, disabled account and ownership on second boot\n",16);
    }
    CHECK(input && *input);
    return *input++;
}

static void login(const char *keys, unsigned expected) {
    input = keys;
    uint32_t status, pid = process_spawn("/login.elf");
    CHECK(pid && process_wait(pid,&status));
    CHECK(status == expected && !*input);
}

void __wrap_syscall_init(void) {
    __real_syscall_init();
    uint64_t before = pmm_free_pages();
    KHEAP_STATS start, end;
    kheap_get_stats(&start);
    vfs_stat_t st;
    CHECK(vfs_stat("/etc/shadow",&st) && !st.uid && st.mode == 0600);
    if (st.size > 100) {
        login("alice\nalice-test-200\n",1);
        login("bob\nbob-test-1234\n./saved.elf > rebuilt\nexit 38\n",38);
        CHECK(vfs_stat("/home/bob/rebuilt",&st) && st.uid == 1001 && st.size == 5);
        CHECK(vfs_stat("/home/bob/checked",&st) && st.uid == 1001 && st.size == 3);
        CHECK(vfs_stat("/home/alice/name",&st) && st.uid == 1000 && st.size == 6);
        CHECK(before == pmm_free_pages());
        supervisor = 1;
        input = "bob\nbob-test-1234\necho $USER > second-boot\nexit\n"
                "root\ndisposable-123\necho $USER > second-boot\nexit\n";
        uint32_t pid = process_spawn("/init.elf"), status;
        CHECK(pid && process_wait(pid,&status));
        finish("FAIL: init stopped accepting logins\n",17);
    }
    login("disposable-123\ndisposable-123\nroot\nwrong\n",1);
    CHECK(vfs_stat("/etc/shadow",&st) && st.size > 100 && st.mode == 0600);
    login("root\ndisposable-123\ncd /\ncd\necho $USER > profile-test\nexit 37\n",37);
    CHECK(vfs_stat("/root/profile-test",&st) && st.mode == 0600 && st.size == 5);
    CHECK(vfs_stat("/su.elf",&st) && st.mode == 04755 && !st.uid && !st.gid);
    login("root\ndisposable-123\nuseradd alice\nalice-test-100\nalice-test-100\nexit\n",0);
    CHECK(vfs_stat("/home/alice",&st) && st.uid == 1000 && st.gid == 100 && st.mode == 0700);
    login("alice\nalice-test-100\nwhoami > name\nid > identity\n"
          "passwd\nalice-test-100\nalice-test-200\nalice-test-200\nexit\n",0);
    CHECK(vfs_stat("/home/alice/name",&st) && st.uid == 1000 && st.size == 6);
    CHECK(vfs_stat("/home/alice/identity",&st) && st.uid == 1000 && st.size > 20);
    login("alice\nalice-test-100\n",1);
    login("alice\nalice-test-200\nsu root\ndisposable-123\necho ok > su-test\nexit\nexit\n",0);
    CHECK(vfs_stat("/root/su-test",&st) && !st.uid && st.size == 3);
    login("root\ndisposable-123\nuserdel alice\nuseradd bob\nbob-test-1234\nbob-test-1234\nexit\n",0);
    login("alice\nalice-test-200\n",1);
    login("bob\nbob-test-1234\nsu root\nincorrect\naccount_probe\n"
          "echo '#include <stdio.h>' > test.c\n"
          "echo '#include <unistd.h>' >> test.c\n"
          "echo 'int main(void){unsigned uid; FILE *f=fopen(\"record\",\"a+\");' >> test.c\n"
          "echo 'if(!f||fprintf(f,\"%u\\n\",getuid())!=5||fseek(f,0,SEEK_SET))return 1;' >> test.c\n"
          "echo 'if(fscanf(f,\"%u\",&uid)!=1||fclose(f)||uid!=getuid())return 2;' >> test.c\n"
          "echo 'printf(\"%u\\n\",uid);return 0;}' >> test.c\n"
          "cc -run test.c\n"
          "cc -c test.c\ncc test.o -o saved.elf\nrm test.c\nrm test.o\nexit\n",0);
    CHECK(vfs_stat("/home/bob/saved.elf",&st) && st.uid == 1001 && st.mode == 0700);
    CHECK(vfs_stat("/home/bob/record",&st) && st.uid == 1001 && st.size == 5);
    CHECK(!vfs_stat("/home/bob/test.c",&st) && !vfs_stat("/home/bob/test.o",&st));
    CHECK(vfs_stat("/home/bob/checked",&st) && st.uid == 1001 && st.mode == 0600);
    CHECK(before == pmm_free_pages());
    kheap_get_stats(&end);
    CHECK(start.free_bytes == end.free_bytes && start.allocation_count == end.allocation_count &&
          start.free_block_count == end.free_block_count);
    finish("PASS: ext2 login, su, passwd, useradd/userdel, UID, tty, home and shadow isolation\n",16);
}
