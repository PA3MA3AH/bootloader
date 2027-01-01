#ifndef CFOS_SOCKETS_H
#define CFOS_SOCKETS_H
#include <stdint.h>
int socket_handle(int h);
int socket_close(int h);
int socket_dup(int h);
int socket_events(int h);
void socket_service(void);
int socket_input(const void *data, unsigned len);
void socket_ip_changed(void);
uint64_t sys_net(uint64_t op,uint64_t fd,uint64_t addr,uint64_t len,uint64_t peer,uint64_t flags);
#endif
