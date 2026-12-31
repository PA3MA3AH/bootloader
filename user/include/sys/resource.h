#ifndef CFOS_RESOURCE_H
#define CFOS_RESOURCE_H
#include <cfos.h>
#define RLIMIT_NOFILE CF_RLIMIT_NOFILE
#define RLIMIT_DATA CF_RLIMIT_DATA
int getrlimit(int kind, struct rlimit *out);
int setrlimit(int kind, const struct rlimit *in);
#endif
