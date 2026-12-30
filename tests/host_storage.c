/* Host FAT/VFS tests run without the privileged scheduler and irq_save(). */
#include "../kernel/storage.h"
#include <threads.h>
#include <stdlib.h>

static once_flag once = ONCE_FLAG_INIT;
static mtx_t storage;

static void init(void) {
    if (mtx_init(&storage, mtx_recursive) != thrd_success) abort();
}

int storage_lock(void) {
    call_once(&once, init);
    return mtx_lock(&storage) == thrd_success;
}

void storage_unlock(void) {
    if (mtx_unlock(&storage) != thrd_success) abort();
}
