#ifndef CFOS_STORAGE_H
#define CFOS_STORAGE_H

/* One recursive lock covers compound operations across VFS, direct FAT32
 * callers and the shared AHCI command slot. Never wait for user input here. */
int storage_lock(void);
void storage_unlock(void);

static inline void storage_cleanup(int *held) {
    if (*held) storage_unlock();
}

#define STORAGE_GUARD(failure) \
    int storage_held __attribute__((cleanup(storage_cleanup))) = storage_lock(); \
    if (!storage_held) return failure

#endif
