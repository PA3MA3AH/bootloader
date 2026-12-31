#include <fcntl.h>
#include <unistd.h>
#include <string.h>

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
    return 0;
}
