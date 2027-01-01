#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <poll.h>
#include <sys/resource.h>

static char shared_buf[32] = "parent";

static int wait_status(int pid, long expected) {
    long st = cfos_wait(pid);
    return st == expected ? 0 : 1;
}

static int test_fork_memory(void) {
    int parent = getpid();
    int pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        char local[16];
        strcpy(local, "child");
        if (getpid() == parent) _exit(2);
        if (getpid() <= 0) _exit(3);
        if (strcmp(shared_buf, "parent")) _exit(4);
        strcpy(shared_buf, "changed");
        if (strcmp(local, "child")) _exit(5);
        _exit(17);
    }
    if (pid <= 0) return 2;
    if (wait_status(pid, 17)) return 3;
    if (strcmp(shared_buf, "parent")) return 4;
    return 0;
}

static int test_fork_files(void) {
    int fd = open("/sd1p1/proc.txt", O_RDWR | O_CREAT | O_TRUNC);
    if (fd < 0) return 1;
    if (write(fd, "abcdefgh", 8) != 8) return 2;
    if (cfos_seek(fd, 0, CFOS_SEEK_SET) != 0) return 3;
    int pid = fork();
    if (pid < 0) return 4;
    if (pid == 0) {
        char buf[4];
        if (read(fd, buf, 4) != 4 || memcmp(buf, "abcd", 4)) _exit(2);
        close(fd);
        _exit(0);
    }
    if (wait_status(pid, 0)) return 5;
    char buf[5] = {0};
    if (read(fd, buf, 4) != 4 || memcmp(buf, "efgh", 4)) return 6;
    if (read(fd, buf, 1) != 0) return 7;
    if (close(fd)) return 8;
    if (unlink("/sd1p1/proc.txt")) return 9;
    return 0;
}

static int test_pipe_basic(void) {
    int fds[2];
    if (pipe(fds) < 0) return 1;
    int pid = fork();
    if (pid < 0) return 2;
    if (pid == 0) {
        close(fds[1]);
        char buf[16];
        ssize_t n = read(fds[0], buf, sizeof(buf));
        if (n != 5 || memcmp(buf, "hello", 5)) _exit(2);
        if (read(fds[0], buf, 1) != 0) _exit(3);
        close(fds[0]);
        _exit(0);
    }
    close(fds[0]);
    if (write(fds[1], "hello", 5) != 5) return 3;
    close(fds[1]);
    if (wait_status(pid, 0)) return 4;
    return 0;
}

static int test_pipe_large(void) {
    enum { N = 10000 };
    int fds[2];
    if (pipe(fds) < 0) return 1;
    int pid = fork();
    if (pid < 0) return 2;
    if (pid == 0) {
        close(fds[1]);
        size_t total = 0;
        unsigned char buf[777];
        for (;;) {
            ssize_t n = read(fds[0], buf, sizeof(buf));
            if (n < 0) _exit(2);
            if (!n) break;
            for (ssize_t i = 0; i < n; ++i)
                if (buf[i] != (unsigned char)((total + (size_t)i) & 255)) _exit(3);
            total += (size_t)n;
        }
        close(fds[0]);
        _exit(total == N ? 0 : 4);
    }
    close(fds[0]);
    size_t total = 0;
    unsigned char buf[333];
    while (total < N) {
        size_t want = sizeof(buf);
        if (want > N - total) want = N - total;
        for (size_t i = 0; i < want; ++i) buf[i] = (unsigned char)((total + i) & 255);
        ssize_t n = write(fds[1], buf, want);
        if (n <= 0) return 3;
        total += (size_t)n;
    }
    close(fds[1]);
    if (wait_status(pid, 0)) return 4;
    return 0;
}

static int test_dup2_exec_pipe(void) {
    int fds[2];
    if (pipe(fds) < 0) return 1;
    int pid = fork();
    if (pid < 0) return 2;
    if (pid == 0) {
        close(fds[0]);
        if (dup2(fds[1], 1) < 0) _exit(2);
        close(fds[1]);
        char *args[] = {"/sd1p1/echo.elf", "pipe-exec", NULL};
        execv(args[0], args);
        _exit(99);
    }
    close(fds[1]);
    char buf[64];
    size_t used = 0;
    for (;;) {
        ssize_t n = read(fds[0], buf + used, sizeof(buf) - 1 - used);
        if (n < 0) return 3;
        if (!n) break;
        used += (size_t)n;
    }
    buf[used] = '\0';
    close(fds[0]);
    if (wait_status(pid, 0)) return 4;
    if (strcmp(buf, "pipe-exec\n")) return 5;
    return 0;
}

static int test_exec(void) {
    int pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        char *args[] = {"/sd1p1/child.elf", NULL};
        execv(args[0], args);
        _exit(99);
    }
    if (wait_status(pid, 37)) return 2;
    pid = fork();
    if (pid < 0) return 3;
    if (pid == 0) {
        int marker = 123;
        char *args[] = {"/sd1p1/missing.elf", NULL};
        if (execv(args[0], args) != -1) _exit(1);
        if (marker != 123) _exit(2);
        _exit(42);
    }
    if (wait_status(pid, 42)) return 4;
    return 0;
}

static volatile sig_atomic_t caught;
static void catch_signal(int sig) { caught = sig; cfos_yield(); }

static int test_signals(void) {
    if (signal(SIGKILL, SIG_IGN) != SIG_ERR ||
        signal(SIGINT, catch_signal) != SIG_DFL || kill(getpid(), SIGINT) ||
        caught != SIGINT || signal(SIGINT, SIG_IGN) != catch_signal) return 14;
    caught = 0;
    if (kill(getpid(), SIGINT) || caught || signal(SIGINT, SIG_DFL) != SIG_IGN) return 15;
    if (kill(9999, 0) != -1) return 1;
    int pid = fork();
    if (pid < 0) return 2;
    if (pid == 0) {
        for (;;) cfos_sleep(60000);
    }
    if (kill(pid, 0) != 0) return 3;
    int status = 42;
    if (waitpid(pid, &status, WNOHANG) || status != 42) return 16;
    if (kill(pid, CFOS_SIGTERM) != 0) return 4;
    if (waitpid(pid, (int *)1, 0) != -1 || errno != EFAULT ||
        waitpid(-1, &status, 0) != pid || status != 128 + CFOS_SIGTERM ||
        waitpid(pid, NULL, 0) != -1 || errno != ECHILD) return 5;
    if (kill(pid, 0) != -1) return 6;

    pid = fork();
    if (pid < 0) return 7;
    if (pid == 0) {
        for (;;) cfos_sleep(60000);
    }
    if (kill(pid, CFOS_SIGINT) != 0) return 8;
    if (wait_status(pid, 128 + CFOS_SIGINT)) return 9;

    int fds[2];
    if (pipe(fds) < 0) return 10;
    pid = fork();
    if (pid < 0) return 11;
    if (pid == 0) {
        close(fds[1]);
        char c;
        if (read(fds[0], &c, 1) < 0) _exit(5);
        _exit(6);
    }
    close(fds[0]);
    /* Let the child block in pipe read, then terminate it. */
    cfos_sleep(20);
    if (kill(pid, CFOS_SIGKILL) != 0) return 12;
    if (wait_status(pid, 128 + CFOS_SIGKILL)) return 13;
    close(fds[1]);
    return 0;
}

__attribute__((noinline)) static int test_mapping(void) {
    volatile unsigned char stack[160 * 1024];
    for (unsigned i = 0; i < sizeof stack; i += 4096) stack[i] = i / 4096;
    int fd = open("/sd1p1/note.txt", O_RDONLY);
    if (fd < 0 || fsync(fd) || sync() || fsync(-1) != -1 || errno != EBADF) return 1;
    int rw = PROT_READ | PROT_WRITE;
    char *file = mmap(NULL, 4096, rw, MAP_PRIVATE, fd, 0);
    if (file == MAP_FAILED || memcmp(file, "hello", 5) || file[4095] ||
        lseek(fd, 0, SEEK_CUR)) return 2;
    file[0] = 'H';
    char c;
    if (read(fd, &c, 1) != 1 || c != 'h' || close(fd)) return 3;
    char *sh = mmap(NULL, 8192, rw, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (sh == MAP_FAILED || sh[4096] || !__cfos_syscall(SYS_SEAL_RX, (uintptr_t)sh, 4096,0,0,0,0))
        return 4;
    int pid = fork();
    if (!pid) { sh[4096] = 37; file[0] = 'X'; stack[0] = 7; _exit(0); }
    if (pid < 0 || wait_status(pid, 0) || sh[4096] != 37 || file[0] != 'H' ||
        stack[0] || stack[39*4096] != 39 || munmap(sh,8192) || munmap(file,4096)) return 5;
    return 0;
}

static int test_envp(void) {
    int pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        char *args[] = {"/sd1p1/proc.elf", "check-env", NULL};
        char *envp[] = {"A=1", "B=two", NULL};
        execve(args[0], args, envp);
        _exit(99);
    }
    if (wait_status(pid, 55)) return 2;
    pid = fork();
    if (pid < 0) return 3;
    if (pid == 0) {
        char *args[] = {"/sd1p1/proc.elf", "check-empty", NULL};
        execv(args[0], args);
        _exit(99);
    }
    if (wait_status(pid, 56)) return 4;
    pid = fork();
    if (pid < 0) return 5;
    if (!pid) {
        char *args[] = {"/sd1p1/proc.elf", "check-env", NULL};
        if (setenv("A", "1", 1) || setenv("B", "two", 1)) _exit(98);
        execv(args[0], args);
        _exit(99);
    }
    if (wait_status(pid, 55) || getenv("A") || getenv("B")) return 6;
    return 0;
}

int main(int argc, char **argv, char **envp) {
    gid_t groups[2] = {321,76543};
    if (argc == 2 && !strcmp(argv[1],"check-ids"))
        return getuid() != 100 || geteuid() != 100 || getgid() != 101 || getegid() != 101 ||
               !seteuid(0) || !setegid(0) || !setgroups(0,NULL) || getgroups(0,NULL) != 2 ||
               getgroups(1,groups) != -1 || getgroups(2,groups) != 2 || groups[1] != 76543;
    if (argc > 1 && argv[1] && !strcmp(argv[1], "check-env")) {
        if (argc != 2 || !envp) return 1;
        int count = 0, a = 0, b = 0;
        for (; envp[count]; ++count) {
            if (!strcmp(envp[count], "A=1")) a = 1;
            else if (!strcmp(envp[count], "B=two")) b = 1;
            else return 2;
        }
        if (a && b && count == 2 && getenv("B") && !strcmp(getenv("B"), "two")) _exit(55);
        _exit(3);
    }
    if (argc > 1 && argv[1] && !strcmp(argv[1], "check-empty")) {
        if (argc != 2 || !envp || envp[0]) _exit(1);
        _exit(56);
    }
    int r;
    if ((r = test_fork_memory())) return 10 + r;
    if ((r = test_fork_files())) return 20 + r;
    if ((r = test_pipe_basic())) return 30 + r;
    if ((r = test_pipe_large())) return 40 + r;
    if ((r = test_dup2_exec_pipe())) return 50 + r;
    if ((r = test_exec())) return 60 + r;
    if ((r = test_signals())) return 70 + r;
    if ((r = test_envp())) return 80 + r;
    if ((r = test_mapping())) return 110 + r;
    if (cfos_tty_fg(0) != 0) return 90;
    char cwd[1024];
    int parent_id = getpid();
    int private_fd = open("/tmp/private", O_CREAT | O_WRONLY);
    if (private_fd < 0 || close(private_fd) || chmod("/tmp/private", 0600)) return 107;
    int user = fork();
    if (!user) {
        if (setegid(101) || seteuid(100) || getuid() || getgid() || geteuid() != 100 ||
            getegid() != 101 || open("/tmp/private",O_RDONLY) >= 0 ||
            !seteuid(200) || !setegid(200) || seteuid(0) || setegid(0)) _exit(3);
        if (setgroups(2,groups) || setgid(101) || setuid(100) || getuid() != 100 || getgid() != 101 ||
            !setuid(0) || errno != EPERM || !setgid(0) || !kill(parent_id, 0) ||
            errno != EPERM || open("/tmp/private", O_RDONLY) >= 0 ||
            !chmod("/tmp/private", 0644) || !unlink("/tmp/private") ||
            open("/note.txt", O_WRONLY) >= 0 || open("/sd1p1/note.txt", O_WRONLY) >= 0)
            _exit(1);
        int mine = open("/tmp/mine", O_CREAT | O_RDWR);
        struct stat own;
        if (mine < 0 || fstat(mine,&own) || own.st_uid != 100 || own.st_gid != 101 ||
            close(mine) || chmod("/tmp/mine", 0400) ||
            open("/tmp/mine", O_WRONLY | O_TRUNC) >= 0 || unlink("/tmp/mine")) _exit(2);
        int sub = fork();
        if (!sub) {
            if (getuid() != 100 || getgid() != 101 || geteuid() != 100 || getegid() != 101) _exit(4);
            char *args[] = {"/sd1p1/proc.elf","check-ids",NULL};
            execv(args[0],args);
            _exit(5);
        }
        _exit(sub < 0 || wait_status(sub, 0));
    }
    if (user < 0 || wait_status(user, 0) || getuid() || unlink("/tmp/private")) return 108;
    int tty = open("/dev/tty", O_RDWR);
    if (tty < 0 || !isatty(tty) || !isatty(0) || !isatty(1) ||
        read(tty, cwd, 1) != 1 || cwd[0] != 'T' || write(tty, "T\n", 2) != 2 ||
        close(tty) || isatty(tty)) return 106;
    snprintf(cwd, sizeof(cwd), "/proc/%d/status", getpid());
    int self = open(cwd, O_RDONLY);
    memset(cwd, 0, sizeof(cwd));
    if (self < 0 || read(self, cwd, sizeof(cwd)-1) <= 0 ||
        !strstr(cwd, "State: R") || !strstr(cwd, "Name: ") || close(self)) return 105;
    int mem = open("/proc/meminfo", O_RDONLY), cpu = open("/proc/cpuinfo", O_RDONLY);
    memset(cwd, 0, sizeof(cwd));
    if (mem < 0 || cpu < 0 || read(mem, cwd, 511) <= 0 || read(cpu, cwd + 512, 511) <= 0 ||
        !strstr(cwd, "MemFree: ") || !strstr(cwd + 512, "vendor_id: ") ||
        close(mem) || close(cpu)) return 104;
    int sink = open("/dev/null", O_RDWR), zero = open("/dev/zero", O_RDONLY);
    memset(cwd, 1, sizeof(cwd));
    if (sink < 0 || zero < 0 || write(sink, "abc", 3) != 3 || read(sink, cwd, 1) ||
        read(zero, cwd, sizeof(cwd)) != sizeof(cwd) || cwd[0] || cwd[1023] ||
        close(sink) || close(zero)) return 103;
    int pair[2];
    if (pipe(pair)) return 98;
    struct pollfd pf[] = {{pair[0], POLLIN, 0}, {pair[1], POLLOUT, 0}, {99, 0, 0}};
    if (poll(pf, 3, 0) != 2 || pf[0].revents || pf[1].revents != POLLOUT ||
        pf[2].revents != POLLNVAL || write(pair[1], "x", 1) != 1 || close(pair[1]) ||
        poll(pf, 1, -1) != 1 || pf[0].revents != (POLLIN|POLLHUP) || close(pair[0])) return 99;
    if (close(-1) != -1 || errno != EBADF || getpid() < 1 || errno != EBADF ||
        open("missing.txt", O_RDONLY) >= 0 || errno != ENOENT ||
        getcwd(cwd, 1) || errno != ERANGE || !chdir("note.txt") || errno != ENOTDIR)
        return 97;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    char *m = mmap(NULL, 4097, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (m == MAP_FAILED || m[4096] || !munmap(m + 1, 1)) return 95;
    m[4096] = 42;
    if (munmap(m + 4096, 1) || !munmap(m, 8192) ||
        mmap(NULL, 1, PROT_READ, flags, -1, 0) != m + 4096 || m[4096] ||
        munmap(m, 8192) || !munmap(m, 4096)) return 96;
    int tmp = open("/rename.txt", O_WRONLY | O_CREAT);
    if (tmp < 0 || !rename("rename.txt", "busy.txt") || close(tmp) ||
        rename("/rename.txt", "/sd1p1/New Name.txt") ||
        !rename("New Name.txt", "note.txt") || unlink("New Name.txt")) return 94;
    struct stat st, opened;
    int note = open("note.txt", O_RDONLY);
    if (note < 0 || stat("note.txt", &st) || fstat(note, &opened) ||
        !st.st_size || st.st_size != opened.st_size || st.st_ino != opened.st_ino ||
        st.st_type != CFOS_TYPE_FILE || close(note) || !fstat(note, &opened) ||
        stat("/", &st) || st.st_type != CFOS_TYPE_DIR) return 93;
    if (chdir("/sd1p1") || getcwd(cwd, 1) || !getcwd(cwd, sizeof(cwd)) ||
        strcmp(cwd, "/sd1p1") || !chdir("note.txt")) return 91;
    int child = fork();
    if (!child) {
        int fd = open("./note.txt", O_RDONLY);
        _exit(fd < 0 || close(fd) || chdir("..") || !getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/"));
    }
    if (child < 0 || wait_status(child, 0) || !getcwd(cwd, sizeof(cwd)) ||
        strcmp(cwd, "/sd1p1") || chdir("/")) return 92;
    struct rlimit lim = {3, 3};
    if (setrlimit(RLIMIT_NOFILE, &lim) || pipe(pair) != -1 || errno != EMFILE ||
        open("note.txt", O_RDONLY) != -1 || errno != EMFILE) return 100;
    lim.rlim_max = 4;
    if (!setrlimit(RLIMIT_NOFILE, &lim) || errno != EPERM) return 101;
    child = fork();
    if (!child) {
        struct rlimit zero = {0, 0};
        _exit(getrlimit(RLIMIT_NOFILE, &lim) || lim.rlim_max != 3 ||
              setrlimit(RLIMIT_DATA, &zero) || sbrk(1) != (void *)-1 || errno != ENOMEM);
    }
    if (child < 0 || wait_status(child, 0)) return 102;
    return 0;
}
