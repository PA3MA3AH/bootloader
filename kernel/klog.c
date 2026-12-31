#include "klog.h"
#include "interrupts.h"

static char ring[KLOG_CAPACITY];
static size_t end, used;

static void append(char c) {
    ring[end] = c;
    end = (end + 1) % KLOG_CAPACITY;
    if (used < KLOG_CAPACITY) ++used;
}

void klog(const char *line) {
    if (!line) return;
    uint64_t flags = irq_save();
    for (unsigned i = 0; i < KLOG_CAPACITY - 1 && line[i]; ++i) append(line[i]);
    append('\n');
    irq_restore(flags);
}

size_t klog_tail(char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    uint64_t flags = irq_save();
    size_t n = used < capacity ? used : capacity;
    for (size_t i = 0; i < n; ++i)
        out[i] = ring[(end + KLOG_CAPACITY - n + i) % KLOG_CAPACITY];
    irq_restore(flags);
    return n;
}
