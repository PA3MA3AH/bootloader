#ifndef CFOS_THREADS_H
#define CFOS_THREADS_H
#include <unistd.h>
typedef int (*cf_worker)(void *);
int cf_thread_create(cf_worker fn, void *arg);
int cf_thread_join(int tid, int *result);
int cf_thread_cancel(int tid);
int cf_thread_id(void);
#endif
