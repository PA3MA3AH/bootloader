#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

int main(void) {
    struct stat st;
    if (getuid() != 1001 || geteuid() != 1001 || getgid() != 100 || !seteuid(0) ||
        !setgroups(0,NULL) || !setgid(0)) return 1;
    if (open("/etc/shadow",O_RDONLY) >= 0 || open("/sd1p1/etc/shadow",O_RDONLY) >= 0 ||
        open("/etc/passwd",O_WRONLY|O_TRUNC) >= 0 || !unlink("/etc/group") ||
        !chmod("/etc/shadow",0777) || !chown("/etc/shadow",1001,100)) return 2;
    if (!chdir("/root") || !stat("/home/alice/name",&st) || !chdir("/sd1p1/home/alice") ||
        !link("/etc/shadow","copy") || symlink("/etc/shadow","ref") ||
        open("ref",O_RDONLY) >= 0 || !chmod("ref",0777) || unlink("ref")) return 3;
    if (!link("/su.elf","helper") || open("/passwd.elf",O_RDWR) >= 0 ||
        open("/proc/version",O_WRONLY) >= 0 || open("/dev/console",O_RDONLY) >= 0 ||
        __cfos_syscall(SYS_DMESG,(uintptr_t)&st,sizeof(st),0,0,0,0) != -1) return 4;
    int parent = getpid(), child = fork();
    if (!child) {
        char ch;
        int fd = open("/dev/tty",O_RDONLY);
        if (fd < 0 || !cfos_tty_fg(getpid()) || read(fd,&ch,1) != -1 || close(fd)) _exit(1);
        if (kill(parent,0) || !kill(1,0)) _exit(2);
        _exit(0);
    }
    if (child < 0 || cfos_wait(child)) return 5;
    /* A valid executable must be rejected solely because its x bits are clear. */
    int src = open("/whoami.elf",O_RDONLY), fd = open("noexec",O_CREAT|O_RDWR);
    if (src < 0 || fd < 0) return 6;
    char buf[4096];
    ssize_t n;
    while ((n = read(src,buf,sizeof(buf))) > 0) if (write(fd,buf,n) != n) return 6;
    if (n < 0 || close(src) || close(fd) || chmod("noexec",0600) || cfos_spawn("noexec") >= 0)
        return 6;
    if (chmod("noexec",0700)) return 6;
    int pid = cfos_spawn("noexec");
    if (pid < 0 || cfos_wait(pid)) return 6;
    fd = open("checked",O_CREAT|O_WRONLY|O_EXCL);
    if (fd < 0 || write(fd,"yes",3) != 3 || close(fd)) return 7;
    return 0;
}
