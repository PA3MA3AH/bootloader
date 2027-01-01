#include <sys/socket.h>
#include <errno.h>

static long call(int op, int fd, const void *data, size_t n, const void *peer, int flags) {
    return __cfos_syscall(SYS_NET,op,fd,(uintptr_t)data,n,(uintptr_t)peer,flags);
}
int socket(int family, int type, int protocol) {
    if (family != AF_INET || protocol) { errno = EINVAL; return -1; }
    return call(CF_SOCKET,type,NULL,0,NULL,0);
}
int bind(int fd, const struct cf_addr *addr) { return call(CF_BIND,fd,NULL,0,addr,0); }
int connect(int fd, const struct cf_addr *addr) { return call(CF_CONNECT,fd,NULL,0,addr,0); }
int listen(int fd, int n) {
    if (n <= 0) { errno = EINVAL; return -1; }
    return call(CF_LISTEN,fd,NULL,n,NULL,0);
}
int accept(int fd, struct cf_addr *addr) { return call(CF_ACCEPT,fd,NULL,0,addr,0); }
ssize_t sendto(int fd, const void *data, size_t n, int flags, const struct cf_addr *peer) {
    return call(CF_SEND,fd,data,n,peer,flags);
}
ssize_t recvfrom(int fd, void *data, size_t n, int flags, struct cf_addr *peer) {
    return call(CF_RECV,fd,data,n,peer,flags);
}
int cf_netinfo(struct cf_netinfo *info) { return call(CF_NET_INFO,0,info,0,NULL,0); }
int cf_dhcp(void) { return call(CF_DHCP,0,NULL,0,NULL,0); }
int cf_ping(const char *host) { return call(CF_PING,0,host,0,NULL,0); }
int cf_resolve(const char *host, uint8_t ip[4]) { return call(CF_RESOLVE,0,host,0,ip,0); }
