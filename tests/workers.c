#include <threads.h>
#include <stdio.h>
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"workers line %d errno %d\n",__LINE__,errno); return 1; } } while (0)
static int pty[2], pid, ids[8];
static int version;

static int run(void *arg) {
    int *id = arg;
    *id = cf_thread_id();
    if (getpid() != pid || *id == pid) return 1;
    struct stat st;
    if (getuid() || geteuid() || fstat(version,&st) || st.st_size < 10) return 2;
    cfos_yield();
    return 40 + (id-ids);
}
static int terminal(void *arg) {
    char ch;
    int fd = *(int *)arg;
    if (!isatty(fd) || read(fd,&ch,1) != 1) return 1;
    return write(fd,&ch,1) == 1 ? 17 : 2;
}

int main(void) {
    pid = getpid();
    int tid[8], code;
    CHECK(pid == cf_thread_id());
    version = open("/proc/version",O_RDONLY);
    CHECK(version >= 0);
    for (unsigned pass = 0; pass < 4; ++pass) {
        for (int i = 0; i < 8; ++i) {
            tid[i] = cf_thread_create(run,&ids[i]);
            CHECK(tid[i] > 0);
        }
        CHECK(cf_thread_create(run,ids) < 0 && errno == EAGAIN);
        CHECK(fork() < 0 && errno == EBUSY);
        for (int i = 7; i >= 0; --i) {
            CHECK(!cf_thread_join(tid[i],&code) && code == 40+i && ids[i] == tid[i]);
            CHECK(cf_thread_join(tid[i],NULL) < 0 && errno == ESRCH);
        }
    }
    CHECK(!close(version));
    CHECK(!cf_openpty(pty) && !isatty(pty[0]) && isatty(pty[1]));
    int id = cf_thread_create(terminal,&pty[1]);
    CHECK(id > 0 && write(pty[0],"X",1) == 1);
    char ch;
    CHECK(read(pty[0],&ch,1) == 1 && ch == 'X');
    CHECK(!cf_thread_join(id,&code) && code == 17);
    id = cf_thread_create(terminal,&pty[1]);
    cfos_yield();
    CHECK(id > 0 && !cf_thread_cancel(id) && !cf_thread_join(id,&code) && code == 137);
    int pair[2];
    CHECK(!cf_channel(pair));
    int child = fork();
    CHECK(child >= 0);
    if (!child) {
        CHECK(!close(pair[0]) && !isatty(pair[1]));
        CHECK(read(pair[1],&ch,1) == 1 && write(pair[1],&ch,1) == 1);
        CHECK(cf_thread_create(terminal,&pty[1]) > 0);
        cfos_yield();
        _exit(33);
    }
    CHECK(!close(pair[1]) && write(pair[0],"Z",1)==1);
    struct pollfd fd = {pair[0],POLLIN,0};
    CHECK(poll(&fd,1,1000)==1 && (fd.revents & POLLIN));
    CHECK(read(pair[0],&ch,1)==1 && ch=='Z' && cfos_wait(child)==33);
    CHECK(!read(pair[0],&ch,1) && !close(pair[0]) && !close(pty[0]) && !close(pty[1]));
    puts("PASS: workers, shared memory, join, cancellation, exit cleanup, duplex IPC and raw PTY");
    return 0;
}
