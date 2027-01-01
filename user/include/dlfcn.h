#ifndef CFOS_DLFCN_H
#define CFOS_DLFCN_H
#define RTLD_NOW 2
void *dlopen(const char *path, int mode);
void *dlsym(void *handle, const char *name);
int dlclose(void *handle);
const char *dlerror(void);
#endif
