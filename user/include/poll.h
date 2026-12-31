#ifndef CFOS_POLL_H
#define CFOS_POLL_H
#include <cfos.h>
#define POLLIN CF_POLLIN
#define POLLOUT CF_POLLOUT
#define POLLERR CF_POLLERR
#define POLLHUP CF_POLLHUP
#define POLLNVAL CF_POLLNVAL
int poll(struct pollfd *fds, size_t count, int timeout_ms);
#endif
