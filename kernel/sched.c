#include "sched.h"
#include "interrupts.h"
#include "sync.h"
#include "process.h"
#include "xhci.h"
#include "sockets.h"
#include <stddef.h>

/* Single CPU. All queue operations and the switch itself run with IF clear. */
static task_t *head, *tail, *idle;
static int running;
static wait_queue_t sleepers;
static uint64_t ticks;

static void idle_main(void) {
    for (;;) {
        interrupts_enable();
        xhci_service();
        socket_service();
        interrupts_disable();
        if (!head) __asm__ volatile ("sti; hlt" ::: "memory");
        sched_yield();
    }
}

void sched_init(void) {
    if (!idle && task_is_initialized()) {
        idle = task_create("idle", (uintptr_t)idle_main, 1, 0);
    }
}

int sched_is_initialized(void) {
    return idle != NULL;
}

task_t *sched_idle_task(void) {
    return idle;
}

/* A queued task either has a successor or is the tail. The running task
 * and idle are never in the queue while another CPU context can observe it. */
static void enqueue(task_t *task) {
    if (task->ready_next || tail == task) return;
    task->state = TASK_STATE_READY;
    if (tail) tail->ready_next = task;
    else head = task;
    tail = task;
}

static task_t *dequeue(void) {
    while (head) {
        task_t *task = head;
        head = task->ready_next;
        if (!head) tail = NULL;
        task->ready_next = NULL;
        if (task->state == TASK_STATE_READY) return task;
    }
    return NULL;
}

void sched_add_task(task_t *task) {
    uint64_t flags = irq_save();
    if (idle && task && task != idle && task != task_get_current() &&
        task->state == TASK_STATE_READY) enqueue(task);
    irq_restore(flags);
}

static void detach_waiter(task_t *task) {
    wait_queue_t *q = task->waiting_on;
    if (!q) return;
    if (task->wait_prev) task->wait_prev->wait_next = task->wait_next;
    else q->head = task->wait_next;
    if (task->wait_next) task->wait_next->wait_prev = task->wait_prev;
    else q->tail = task->wait_prev;
    task->wait_prev = task->wait_next = NULL;
    task->waiting_on = NULL;
}

void sched_remove_task(task_t *task) {
    uint64_t flags = irq_save();
    if (task) detach_waiter(task);
    task_t *prev = NULL;
    for (task_t *p = head; p; p = p->ready_next) {
        if (p == task) {
            if (prev) prev->ready_next = p->ready_next;
            else head = p->ready_next;
            if (p == tail) tail = prev;
            p->ready_next = NULL;
            break;
        }
        prev = p;
    }
    irq_restore(flags);
}

void sched_start(void) {
    uint64_t flags = irq_save();
    running = sched_is_initialized();
    irq_restore(flags);
}

void sched_stop(void) {
    uint64_t flags = irq_save();
    running = 0;
    sched_cancel_sleepers();
    irq_restore(flags);
}

static void schedule_locked(void) {
    task_t *current = task_get_current();
    if (!idle || !current) return;

    task_t *next = dequeue();
    current->time_used = 0;
    if (!next) {
        if (current->state == TASK_STATE_RUNNING) return;
        next = idle;
    }
    if (current->state == TASK_STATE_RUNNING) {
        if (current != idle) enqueue(current);
        else current->state = TASK_STATE_READY;
    }
    next->state = TASK_STATE_RUNNING;
    next->time_used = 0;
    task_switch(current, next);
}

void sched_tick(void) {
    /* IRQ0, after PIC EOI. The interrupted registers live on this task's
     * stack until it resumes here and returns through the ISR stub. */
    if (!running) return;
    ++ticks;
    while (sleepers.head && (int64_t)(ticks - sleepers.head->wake_tick) >= 0) {
        sleepers.head->sleep_elapsed = 1;
        sched_unblock_task(sleepers.head);
    }
    task_t *task = task_get_current();
    if (task && (task == idle || ++task->time_used >= task->time_slice))
        schedule_locked();
}

void sched_schedule(void) {
    uint64_t flags = irq_save();
    if (!irq_in_handler()) schedule_locked();
    irq_restore(flags);
}

void sched_yield(void) {
    sched_schedule();
}

static void leave_current(uint32_t state) {
    uint64_t flags = irq_save();
    task_t *task = task_get_current();
    if (idle && task && task != idle && !irq_in_handler()) {
        if (state == TASK_STATE_TERMINATED) {
            process_finish(task);
            mutex_release_on_exit();
        }
        task->state = state;
        schedule_locked();
    }
    irq_restore(flags);
}

void sched_exit_current(void) {
    /* Closing files can sleep on the storage mutex. Do this before marking
     * the process as exited, while its stack and CR3 are still current. */
    task_t *self = task_get_current();
    if (self && self->process && self->tid == self->process->pid && !irq_in_handler()) {
        process_stop_workers(self->process);
        process_close_files(self->process);
    }
    leave_current(TASK_STATE_TERMINATED);
}

void sched_block_current(void) {
    leave_current(TASK_STATE_BLOCKED);
}

void sched_unblock_task(task_t *task) {
    uint64_t flags = irq_save();
    if (idle && task && task->state == TASK_STATE_BLOCKED) {
        detach_waiter(task);
        enqueue(task);
    }
    irq_restore(flags);
}

/* Enqueue and block with IF clear, so a wake cannot slip between them.
 * A task belongs to at most one wait queue, separate from the ready FIFO. */
static int wait_before(wait_queue_t *q, task_t *next) {
    task_t *task = task_get_current();
    if (!idle || !q || !task || task == idle || task->state != TASK_STATE_RUNNING ||
        task->waiting_on || irq_in_handler()) return 0;
    task->waiting_on = q;
    task->wait_prev = next ? next->wait_prev : q->tail;
    task->wait_next = next;
    if (task->wait_prev) task->wait_prev->wait_next = task;
    else q->head = task;
    if (next) next->wait_prev = task;
    else q->tail = task;
    task->state = TASK_STATE_BLOCKED;
    schedule_locked();
    return 1;
}

int sched_wait_locked(wait_queue_t *q) {
    return wait_before(q, NULL);
}

int sched_wake_one(wait_queue_t *q) {
    uint64_t flags = irq_save();
    int woke = q && q->head;
    if (woke) sched_unblock_task(q->head);
    irq_restore(flags);
    return woke;
}

void sched_wake_all(wait_queue_t *q) {
    uint64_t flags = irq_save();
    while (q && q->head) sched_unblock_task(q->head);
    irq_restore(flags);
}

void sched_cancel_sleepers(void) {
    sched_wake_all(&sleepers);
}

int sched_sleep_ms(uint32_t ms) {
    uint64_t flags = irq_save();
    task_t *self = task_get_current();
    int elapsed = 0;
    if (idle && self && self != idle && !irq_in_handler()) {
        if (!ms) {
            schedule_locked();
            elapsed = 1;
        } else if (running && timer_hz()) {
            uint64_t delay = ((uint64_t)ms * timer_hz() + 999) / 1000;
            self->wake_tick = ticks + delay;
            self->sleep_elapsed = 0;
            task_t *next = sleepers.head;
            while (next && (int64_t)(next->wake_tick - self->wake_tick) <= 0)
                next = next->wait_next;
            elapsed = wait_before(&sleepers, next) && self->sleep_elapsed;
        }
    }
    irq_restore(flags);
    return elapsed;
}
