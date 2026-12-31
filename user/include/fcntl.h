#ifndef CFOS_FCNTL_H
#define CFOS_FCNTL_H

#include <cfos.h>

#define O_RDONLY CFOS_O_RDONLY
#define O_WRONLY CFOS_O_WRONLY
#define O_RDWR   CFOS_O_RDWR
#define O_CREAT  CFOS_O_CREAT
#define O_APPEND CFOS_O_APPEND
#define O_TRUNC  CFOS_O_TRUNC
#define O_EXCL   CFOS_O_EXCL

int open(const char *path, int flags, ...);

#endif
