#ifndef CFOS_SIGNAL_H
#define CFOS_SIGNAL_H
#include <unistd.h>
typedef void (*sighandler_t)(int);
typedef int sig_atomic_t;
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIG_ERR ((sighandler_t)-1)
#define SIGINT CFOS_SIGINT
#define SIGTERM CFOS_SIGTERM
#define SIGKILL CFOS_SIGKILL
sighandler_t signal(int sig, sighandler_t handler);
#endif
