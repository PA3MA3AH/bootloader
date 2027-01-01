#ifndef CFOS_SOCKET_H
#define CFOS_SOCKET_H
#include <unistd.h>
#define AF_INET 2
#define SOCK_STREAM CF_STREAM
#define SOCK_DGRAM CF_DGRAM
#define MSG_DONTWAIT 1
int socket(int family, int type, int protocol);
int bind(int fd, const struct cf_addr *addr);
int connect(int fd, const struct cf_addr *addr);
int listen(int fd, int backlog);
int accept(int fd, struct cf_addr *addr);
ssize_t sendto(int fd, const void *buf, size_t n, int flags, const struct cf_addr *peer);
ssize_t recvfrom(int fd, void *buf, size_t n, int flags, struct cf_addr *peer);
int cf_netinfo(struct cf_netinfo *info);
int cf_dhcp(void);
int cf_ping(const char *host);
int cf_resolve(const char *host, uint8_t ip[4]);
#endif
