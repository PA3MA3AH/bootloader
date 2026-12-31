#ifndef CFOS_KLOG_H
#define CFOS_KLOG_H
#include <stddef.h>
#define KLOG_CAPACITY 4096
void klog(const char *line);
size_t klog_tail(char *out, size_t capacity);
#endif
