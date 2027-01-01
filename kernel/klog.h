#ifndef CFOS_KLOG_H
#define CFOS_KLOG_H
#include <stddef.h>
#include <stdint.h>
#define KLOG_CAPACITY 4096
void klog(const char *line);
void klog_user_fault(unsigned vector);
void klog_fault_stats(uint64_t *total, uint64_t *pages, unsigned *last);
size_t klog_tail(char *out, size_t capacity);
#endif
