#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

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

static int test_signals(void) {
    if (kill(9999, 0) != -1) return 1;
    int pid = fork();
    if (pid < 0) return 2;
    if (pid == 0) {
        for (;;) cfos_sleep(60000);
    }
    if (kill(pid, 0) != 0) return 3;
    if (kill(pid, CFOS_SIGTERM) != 0) return 4;
    if (wait_status(pid, 128 + CFOS_SIGTERM)) return 5;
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
    return 0;
}

int main(int argc, char **argv, char **envp) {
    if (argc > 1 && argv[1] && !strcmp(argv[1], "check-env")) {
        if (argc != 2 || !envp) return 1;
        int count = 0, a = 0, b = 0;
        for (; envp[count]; ++count) {
            if (!strcmp(envp[count], "A=1")) a = 1;
            else if (!strcmp(envp[count], "B=two")) b = 1;
            else return 2;
        }
        if (a && b && count == 2) _exit(55);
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
    if (cfos_tty_fg(0) != 0) return 90;
    return 0;
}
