#include "storage.h"
#include "sync.h"
#include "interrupts.h"

static mutex_t storage;

int storage_lock(void) {
    /* Boot mounts volumes before task_init(), with a single execution path. */
    if (!task_is_initialized()) return !irq_in_handler();
    return mutex_lock(&storage);
}

void storage_unlock(void) {
    if (task_is_initialized()) mutex_unlock(&storage);
}
