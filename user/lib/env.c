#include <stdlib.h>
#include <errno.h>
#include <string.h>

/* Preserve the kernel's initial envp, including any strings held by main.
 * Only replacements allocated by setenv belong to libc. */
enum { MAX_ENV = 16, MAX_BYTES = 4096 };
static char *table[MAX_ENV + 1], *owned[MAX_ENV];

static int find(const char *key) {
    if (!key || !*key || strchr(key, '=')) { errno = EINVAL; return -1; }
    size_t n = strlen(key);
    int i = 0;
    while (environ && environ[i]) {
        if (!strncmp(environ[i], key, n) && environ[i][n] == '=') break;
        ++i;
    }
    return i;
}

char *getenv(const char *key) {
    int i = find(key);
    return i >= 0 && environ && environ[i] ? environ[i]+strlen(key)+1 : NULL;
}

static int detach(void) {
    if (environ == table) return 0;
    unsigned i = 0;
    while (environ && environ[i]) {
        if (i == MAX_ENV) { errno = ERANGE; return -1; }
        ++i;
    }
    /* A caller may have installed a different vector in environ. Its
     * entries are borrowed, even if they reuse strings from the old one. */
    if (i) memmove(table, environ, i * sizeof(*table));
    memset(table+i, 0, sizeof(table) - i * sizeof(*table));
    memset(owned, 0, sizeof(owned));
    environ = table;
    return 0;
}

int setenv(const char *key, const char *value, int overwrite) {
    int index = find(key);
    if (index < 0 || !value) { errno = EINVAL; return -1; }
    if (environ && environ[index] && !overwrite) return 0;
    size_t len = strlen(key), size = len + strlen(value) + 2, total = size;
    for (int i = 0; environ && environ[i]; ++i)
        if (i != index) total += strlen(environ[i]) + 1;
    if (index >= MAX_ENV || total > MAX_BYTES) { errno = ERANGE; return -1; }
    char *item = malloc(size);
    if (!item) return -1;
    memcpy(item, key, len);
    item[len] = '=';
    strcpy(item+len+1, value);
    if (detach()) { free(item); return -1; }
    free(owned[index]);
    table[index] = owned[index] = item;
    return 0;
}

int unsetenv(const char *key) {
    int i = find(key);
    if (i < 0) return -1;
    if (!environ || !environ[i]) return 0;
    if (i >= MAX_ENV) { errno = ERANGE; return -1; }
    if (detach()) return -1;
    free(owned[i]);
    while (table[i+1]) {
        table[i] = table[i+1];
        owned[i] = owned[i+1];
        ++i;
    }
    table[i] = owned[i] = NULL;
    return 0;
}
