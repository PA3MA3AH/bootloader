#ifndef CFOS_WAIT_H
#define CFOS_WAIT_H
#include <unistd.h>
#define WNOHANG CF_WNOHANG
/* CFOS uses raw exit status; -1 or 0 selects any child. */
pid_t waitpid(pid_t pid, int *status, int options);
#endif
