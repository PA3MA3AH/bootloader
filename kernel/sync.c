#include "sync.h"
#include "interrupts.h"

static void assign(mutex_t *lock, task_t *owner) {
    lock->owner = owner;
    lock->depth = 1;
    lock->next_owned = owner->owned_mutexes;
    owner->owned_mutexes = lock;
}

int mutex_lock(mutex_t *lock) {
    uint64_t flags = irq_save();
    task_t *self = task_get_current();
    int ok = 0;
    if (!lock || !self || self == sched_idle_task() || irq_in_handler()) goto done;
    if (lock->owner == self) {
        if (lock->depth == UINT32_MAX) goto done;
        ++lock->depth;
    } else {
        while (lock->owner && lock->owner != self) {
            if (task_signal_pending(self)) goto done;
            /* With interrupts off the chain is stable. Only follow actual
             * sleepers: a task may have been woken before its next timeslice. */
            for (task_t *t = lock->owner; t; ) {
                if (t == self) goto done;
                mutex_t *next = t->waiting_mutex;
                if (!next || t->waiting_on != &next->waiters) break;
                t = next->owner;
            }
            self->waiting_mutex = lock;
            int woke = sched_wait_locked(&lock->waiters);
            self->waiting_mutex = NULL;
            if (!woke) goto done;
        }
        /* Either uncontended, or ownership was transferred before wakeup. */
        if (!lock->owner) assign(lock, self);
    }
    ok = 1;
done:
    irq_restore(flags);
    return ok;
}

static void release(mutex_t *lock) {
    mutex_t **link = &lock->owner->owned_mutexes;
    while (*link != lock) link = &(*link)->next_owned;
    *link = lock->next_owned;
    lock->next_owned = NULL;
    lock->owner = NULL;
    lock->depth = 0;
    if (lock->waiters.head) {
        assign(lock, lock->waiters.head);
        sched_wake_one(&lock->waiters);
    }
}

int mutex_unlock(mutex_t *lock) {
    uint64_t flags = irq_save();
    int ok = lock && lock->owner && lock->owner == task_get_current() && !irq_in_handler();
    if (ok && !--lock->depth) release(lock);
    irq_restore(flags);
    return ok;
}

/* Called by the scheduler with IF clear, before abandoning the exit stack. */
void mutex_release_on_exit(void) {
    task_t *self = task_get_current();
    while (self->owned_mutexes) release(self->owned_mutexes);
}

int semaphore_wait(semaphore_t *sem) {
    uint64_t flags = irq_save();
    int ok = sem && !irq_in_handler() && task_get_current() &&
             task_get_current() != sched_idle_task();
    while (ok && !sem->count) {
        if (task_signal_pending(task_get_current())) { ok = 0; break; }
        ok = sched_wait_locked(&sem->waiters);
    }
    if (ok) --sem->count;
    irq_restore(flags);
    return ok;
}

int semaphore_post(semaphore_t *sem) {
    uint64_t flags = irq_save();
    int ok = sem && sem->count != UINT32_MAX;
    if (ok) {
        ++sem->count;
        /* Waiters recheck the count. Cancelling one after wakeup must not
         * leave other waiters asleep with a token available. */
        sched_wake_all(&sem->waiters);
    }
    irq_restore(flags);
    return ok;
}
