#ifndef CFOS_UNISTD_H
#define CFOS_UNISTD_H

#include <cfos.h>

typedef long ssize_t;
typedef int pid_t;
typedef unsigned uid_t;
typedef unsigned gid_t;
uid_t getuid(void);
gid_t getgid(void);
int setuid(uid_t id);
int setgid(gid_t id);
uid_t geteuid(void);
gid_t getegid(void);
int seteuid(uid_t id);
int setegid(gid_t id);
int getgroups(int count, gid_t *groups);
int setgroups(size_t count, const gid_t *groups);
int chown(const char *path, uid_t uid, gid_t gid);
typedef long off_t;
extern char **environ;
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define SEEK_SET CFOS_SEEK_SET
#define SEEK_CUR CFOS_SEEK_CUR
#define SEEK_END CFOS_SEEK_END
off_t lseek(int fd, off_t offset, int whence);

void _exit(int status) __attribute__((noreturn));
int close(int fd);
int fsync(int fd);
int sync(void);
int isatty(int fd);
int chdir(const char *path);
char *getcwd(char *buf, size_t cap);
ssize_t read(int fd, void *buf, size_t count);
ssize_t write(int fd, const void *buf, size_t count);
pid_t getpid(void);
void *sbrk(long delta);
int cfos_sleep(unsigned int ms);
void cfos_yield(void);
unsigned long long cfos_gettime_ms(void);
int cfos_spawn(const char *path);
int cfos_spawnv(const char *path, char *const argv[]);
long cfos_wait(int pid);
pid_t fork(void);
int execv(const char *path, char *const argv[]);
int execve(const char *path, char *const argv[], char *const envp[]);
int cfos_kill(int pid, int sig);
int kill(pid_t pid, int sig);
int pipe(int fds[2]);
int cf_channel(int fds[2]);
int cf_openpty(int fds[2]);
int cf_restrict(unsigned bits);
int dup2(int oldfd, int newfd);
int cfos_tty_fg(int pid);
off_t cfos_seek(int fd, off_t offset, int whence);
int cfos_readdir(int fd, cfos_dirent_t *entry);
int unlink(const char *path);
int link(const char *from, const char *to);
int symlink(const char *target, const char *to);
ssize_t readlink(const char *path, char *buf, size_t count);
int mkdir(const char *path, unsigned int mode);
int rmdir(const char *path);

#endif
