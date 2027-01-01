#include "klog.h"
#include "interrupts.h"

static char ring[KLOG_CAPACITY];
static size_t end, used;
static uint64_t faults, page_faults;
static unsigned last_vector;

void klog_user_fault(unsigned vector) {
    uint64_t flags = irq_save();
    ++faults;
    if (vector == 14) ++page_faults;
    last_vector = vector;
    irq_restore(flags);
}

void klog_fault_stats(uint64_t *total, uint64_t *pages, unsigned *last) {
    uint64_t flags = irq_save();
    *total = faults;
    *pages = page_faults;
    *last = last_vector;
    irq_restore(flags);
}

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
