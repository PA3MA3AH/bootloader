#include <sys/socket.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <poll.h>
#define VERIFY(x) do { if (!(x)) { fprintf(stderr,"network line %d errno %d\n",__LINE__,errno); return 1; } } while (0)
int main(void) {
    struct cf_addr local = {{127,0,0,1},8125}, peer;
    char buf[64];
    int a = socket(AF_INET,SOCK_DGRAM,0), b = socket(AF_INET,SOCK_DGRAM,0);
    VERIFY(a >= 0 && b >= 0 && !bind(a,&local));
    VERIFY(recvfrom(a,buf,64,MSG_DONTWAIT,NULL) == -1 && errno == EAGAIN);
    VERIFY(sendto(b,"hello",5,0,&local) == 5);
    struct pollfd poller = {a,POLLIN,0};
    VERIFY(poll(&poller,1,1000)==1 && poller.revents==POLLIN);
    VERIFY(recvfrom(a,buf,64,0,&peer)==5 && !memcmp(buf,"hello",5) && peer.port);
    VERIFY(sendto(a,"ok",2,0,&peer)==2 && read(b,buf,64)==2 && !memcmp(buf,"ok",2));
    VERIFY(!close(a) && !close(b));
    a = socket(AF_INET,SOCK_STREAM,0);
    VERIFY(a >= 0 && !bind(a,&local) && !listen(a,2));
    int child = fork();
    VERIFY(child >= 0);
    if (!child) {
        VERIFY(!close(a));
        int c = socket(AF_INET,SOCK_STREAM,0);
        VERIFY(c >= 0 && !connect(c,&local));
        VERIFY(write(c,"message",7)==7 && read(c,buf,64)==2 && !memcmp(buf,"OK",2));
        VERIFY(!close(c));
        return 0;
    }
    b = accept(a,&peer);
    VERIFY(b >= 0 && peer.ip[0]==127 && peer.port);
    VERIFY(!dup2(b,12) && !close(b));
    VERIFY(read(12,buf,3)==3 && read(12,buf+3,4)==4 && !memcmp(buf,"message",7));
    VERIFY(write(12,"OK",2)==2 && !read(12,buf,64));
    VERIFY(!cfos_wait(child) && !close(12) && !close(a));
    for (int i = 0; i < 64; ++i) {
        int fd = socket(AF_INET,SOCK_DGRAM,0);
        VERIFY(fd >= 0 && !close(fd));
    }
    puts("PASS: datagram boundaries, TCP fork and dup2, partial reads, EOF and reuse");
    return 0;
}
