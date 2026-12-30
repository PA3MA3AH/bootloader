#ifndef CFOS_SYNC_H
#define CFOS_SYNC_H

#include "sched.h"

/* Single CPU. Zero initialization is sufficient. Keep the objects alive
 * until all users, including blocked tasks, have finished. */
typedef struct mutex {
    task_t *owner;
    struct mutex *next_owned;
    uint32_t depth;
    wait_queue_t waiters;
} mutex_t;

/* Recursive, FIFO handoff. Only the owning task may unlock. */
int mutex_lock(mutex_t *lock);
int mutex_unlock(mutex_t *lock);
void mutex_release_on_exit(void);

typedef struct {
    uint32_t count;
    wait_queue_t waiters;
} semaphore_t;

/* Only post is permitted in an IRQ handler. */
int semaphore_wait(semaphore_t *sem);
int semaphore_post(semaphore_t *sem);

#endif
