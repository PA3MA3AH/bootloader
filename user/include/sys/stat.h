#ifndef CFOS_STAT_H
#define CFOS_STAT_H
#include <cfos.h>
int chmod(const char *path, unsigned mode);
unsigned umask(unsigned mask);
int stat(const char *path, struct stat *out);
int fstat(int fd, struct stat *out);
#endif
