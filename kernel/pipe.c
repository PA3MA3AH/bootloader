#include "pipe.h"
#include "../common/cfos_abi.h"
#include "interrupts.h"
#include "sched.h"
#include "task.h"

typedef struct {
    int used;
    uint32_t readers, writers;
    uint32_t active; /* syscalls currently blocked or copying */
    uint8_t buf[PIPE_BUFFER_SIZE];
    uint32_t head, tail, count;
    wait_queue_t read_wait;
    wait_queue_t write_wait;
} pipe_t;

static pipe_t pipes[PIPE_LIMIT];

/* Paired pipe ends implement a full-duplex channel. Each end is a single
 * descriptor; duplicating an end keeps both directions alive. */
enum { CHANNEL_BASE = PIPE_HANDLE_BASE + 2*PIPE_LIMIT };
typedef struct { int read, write, tty; unsigned refs; } channel_t;
static channel_t channels[PIPE_LIMIT];
static channel_t *channel(int h) {
    if (h > -CHANNEL_BASE || h <= -CHANNEL_BASE-(int)PIPE_LIMIT) return NULL;
    return &channels[-h-CHANNEL_BASE];
}
int channel_tty(int h) {
    channel_t *c = channel(h);
    return c && c->refs && c->tty;
}
int channel_create(int *a,int *b,int tty) {
    uint64_t flags = irq_save();
    int ar,aw,br,bw;
    unsigned i = 0;
    while (i < PIPE_LIMIT && (channels[i].refs || channels[i+1].refs)) i += 2;
    if (i == PIPE_LIMIT || !pipe_create_handles(&ar,&bw)) { irq_restore(flags); return 0; }
    if (!pipe_create_handles(&br,&aw)) {
        pipe_close_handle(ar);
        pipe_close_handle(bw);
        irq_restore(flags);
        return 0;
    }
    channels[i] = (channel_t){ar,aw,0,1};
    channels[i+1] = (channel_t){br,bw,tty,1};
    *a = -CHANNEL_BASE-(int)i;
    *b = *a-1;
    irq_restore(flags);
    return 1;
}

static int encode(unsigned index, int write) {
    return -(int)(PIPE_HANDLE_BASE + index * 2U + (write ? 1U : 0U));
}

int pipe_is_handle(int fd) {
    return fd <= -(int)PIPE_HANDLE_BASE && fd > -CHANNEL_BASE-(int)PIPE_LIMIT;
}

static int decode(int fd, unsigned *index, int *write) {
    if (!pipe_is_handle(fd)) return 0;
    uint64_t off = (uint64_t)(-(int64_t)fd) - PIPE_HANDLE_BASE;
    if ((off >> 1) >= PIPE_LIMIT) return 0;
    *index = (unsigned)(off >> 1);
    *write = (int)(off & 1U);
    return 1;
}

int pipe_is_write_handle(int fd) {
    unsigned index;
    int write;
    return decode(fd, &index, &write) && write;
}

int pipe_ready(int fd) {
    channel_t *c = channel(fd);
    if (c) return c->refs ? pipe_ready(c->read) | pipe_ready(c->write) : CF_POLLNVAL;
    unsigned index;
    int write;
    if (!decode(fd, &index, &write)) return CF_POLLNVAL;
    uint64_t flags = irq_save();
    pipe_t *p = &pipes[index];
    int ready = CF_POLLNVAL;
    if (p->used) {
        if (write) ready = !p->readers ? CF_POLLERR :
                            p->count < PIPE_BUFFER_SIZE ? CF_POLLOUT : 0;
        else ready = (p->count ? CF_POLLIN : 0) | (!p->writers ? CF_POLLHUP : 0);
    }
    irq_restore(flags);
    return ready;
}

static void release_if_dead(pipe_t *p) {
    if (!p->used && !p->readers && !p->writers && !p->active) {
        p->head = p->tail = p->count = 0;
        p->read_wait = (wait_queue_t){0};
        p->write_wait = (wait_queue_t){0};
    }
}

int pipe_create_handles(int *read_fd, int *write_fd) {
    if (!read_fd || !write_fd) return 0;
    uint64_t flags = irq_save();
    int found = 0;
    for (unsigned i = 0; i < PIPE_LIMIT; ++i) {
        pipe_t *p = &pipes[i];
        if (p->used || p->active) continue;
        p->used = 1;
        p->readers = p->writers = 1;
        p->head = p->tail = p->count = 0;
        p->read_wait = (wait_queue_t){0};
        p->write_wait = (wait_queue_t){0};
        *read_fd = encode(i, 0);
        *write_fd = encode(i, 1);
        found = 1;
        break;
    }
    irq_restore(flags);
    return found;
}

int pipe_dup_handle(int fd) {
    channel_t *c = channel(fd);
    if (c) {
        uint64_t flags = irq_save();
        int ok = c->refs && c->refs < UINT32_MAX;
        if (ok) ++c->refs;
        irq_restore(flags);
        return ok;
    }
    unsigned index;
    int write;
    if (!decode(fd, &index, &write)) return 0;
    uint64_t flags = irq_save();
    pipe_t *p = &pipes[index];
    int ok = 0;
    if (p->used) {
        if (write) {
            if (p->writers != UINT32_MAX) { ++p->writers; ok = 1; }
        } else if (p->readers != UINT32_MAX) {
            ++p->readers;
            ok = 1;
        }
    }
    irq_restore(flags);
    return ok;
}

int pipe_close_handle(int fd) {
    channel_t *c = channel(fd);
    if (c) {
        uint64_t flags = irq_save();
        int ok = !!c->refs;
        if (ok && !--c->refs) {
            pipe_close_handle(c->read);
            pipe_close_handle(c->write);
        }
        irq_restore(flags);
        return ok;
    }
    unsigned index;
    int write;
    if (!decode(fd, &index, &write)) return 0;
    uint64_t flags = irq_save();
    pipe_t *p = &pipes[index];
    int ok = p->used && (write ? p->writers : p->readers) != 0;
    if (ok) {
        if (write) {
            if (!--p->writers) sched_wake_all(&p->read_wait);
        } else {
            if (!--p->readers) sched_wake_all(&p->write_wait);
        }
        if (!p->readers && !p->writers) p->used = 0;
        release_if_dead(p);
    }
    irq_restore(flags);
    return ok;
}

int64_t pipe_read_handle(int fd, void *buf, uint64_t size) {
    channel_t *c = channel(fd);
    if (c) return c->refs ? pipe_read_handle(c->read,buf,size) : -1;
    unsigned index;
    int write;
    if (!buf && size) return -1;
    if (!decode(fd, &index, &write) || write) return -1;
    uint64_t flags = irq_save();
    pipe_t *p = &pipes[index];
    if (!p->used || !p->readers) {
        irq_restore(flags);
        return -1;
    }
    if (!size) {
        irq_restore(flags);
        return 0;
    }
    ++p->active;
    uint64_t total = 0;
    int failed = 0;
    for (;;) {
        if (task_signal_pending(task_get_current())) {
            if (!total) failed = 1;
            break;
        }
        if (p->count) {
            uint32_t want = p->count;
            if (want > size - total) want = (uint32_t)(size - total);
            for (uint32_t i = 0; i < want; ++i) {
                ((uint8_t *)buf)[total + i] = p->buf[p->tail];
                p->tail = (p->tail + 1U) % PIPE_BUFFER_SIZE;
            }
            p->count -= want;
            total += want;
            sched_wake_all(&p->write_wait);
            break;
        }
        if (!p->writers) break; /* EOF */
        if (!sched_wait_locked(&p->read_wait)) {
            if (!total) failed = 1;
            break;
        }
    }
    --p->active;
    release_if_dead(p);
    irq_restore(flags);
    return failed ? -1 : (int64_t)total;
}

int64_t pipe_write_handle(int fd, const void *buf, uint64_t size) {
    channel_t *c = channel(fd);
    if (c) return c->refs ? pipe_write_handle(c->write,buf,size) : -1;
    unsigned index;
    int write;
    if (!buf && size) return -1;
    if (!decode(fd, &index, &write) || !write) return -1;
    uint64_t flags = irq_save();
    pipe_t *p = &pipes[index];
    if (!p->used || !p->writers) {
        irq_restore(flags);
        return -1;
    }
    if (!size) {
        irq_restore(flags);
        return 0;
    }
    if (!p->readers) {
        irq_restore(flags);
        return -1;
    }
    ++p->active;
    uint64_t total = 0;
    int failed = 0;
    while (total < size) {
        if (task_signal_pending(task_get_current())) {
            if (!total) failed = 1;
            break;
        }
        if (!p->readers) {
            if (!total) failed = 1;
            break;
        }
        if (p->count < PIPE_BUFFER_SIZE) {
            uint32_t room = PIPE_BUFFER_SIZE - p->count;
            uint64_t want = size - total;
            if (want > room) want = room;
            for (uint64_t i = 0; i < want; ++i) {
                p->buf[p->head] = ((const uint8_t *)buf)[total + i];
                p->head = (p->head + 1U) % PIPE_BUFFER_SIZE;
            }
            p->count += (uint32_t)want;
            total += want;
            sched_wake_all(&p->read_wait);
            continue;
        }
        if (!sched_wait_locked(&p->write_wait)) {
            if (!total) failed = 1;
            break;
        }
    }
    --p->active;
    release_if_dead(p);
    irq_restore(flags);
    return failed ? -1 : (int64_t)total;
}
