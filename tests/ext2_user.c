#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <sys/stat.h>
#include <stdio.h>

int main(void) {
    if (chdir("/sd1p1") || mkdir("home",0755) || chdir("home")) return 1;
    int fd = open("source",O_RDWR|O_CREAT|O_EXCL);
    if (fd < 0 || write(fd,"from Ring 3",11) != 11 || close(fd)) return 2;
    if (link("source","other") || symlink("other","via") || unlink("source")) return 3;
    char buf[16] = {0};
    if (readlink("via",buf,3) != 3 || memcmp(buf,"oth",3)) return 4;
    fd = open("via",O_RDONLY);
    if (fd < 0 || read(fd,buf,sizeof(buf)) != 11 || memcmp(buf,"from Ring 3",11)) return 5;
    if (close(fd) || unlink("via")) return 6;
    if (mkdir("private",0700) || chown("private",81000,82000) || chmod("other",0640) ||
        chown("other",0,83000)) return 7;
    gid_t group = 83000;
    if (setgroups(1,&group) || setgid(82000) || setuid(81000) || umask(0077) != 0022) return 8;
    fd = open("other",O_RDONLY);
    if (fd < 0 || close(fd) || open("other",O_RDWR) >= 0 || !chmod("other",0777)) return 9;
    fd = open("private/mine",O_CREAT|O_RDWR);
    struct stat st;
    if (fd < 0 || fstat(fd,&st) || st.st_uid != 81000 || st.st_gid != 82000 ||
        st.st_mode != 0600 || close(fd) || !chown("private/mine",0,0)) return 10;
    if (chmod("private",0600) || !chdir("private") || !stat("private/mine",&st)) return 11;
    if (chmod("private",0700) || stat("private/mine",&st)) return 12;
    if (symlink("missing","private/dangling") || remove("private/dangling") ||
        symlink("..","private/parent") || remove("private/parent")) return 13;
    FILE *f = fopen("private/report", "wx+");
    if (!f || fprintf(f, "uid=%u %.2f\n", getuid(), 1.25) != 15 ||
        fflush(f) || fsync(fileno(f)) || fclose(f)) return 14;
    f = fopen("private/report", "a+");
    if (!f || fputs("done", f) || fseek(f, 0, SEEK_SET)) return 15;
    unsigned uid;
    double value;
    if (fscanf(f, "uid=%u %lf %4s", &uid, &value, buf) != 3 || uid != getuid() ||
        value != 1.25 || strcmp(buf, "done") || fclose(f) || remove("private/report")) return 16;
    return 0;
}
