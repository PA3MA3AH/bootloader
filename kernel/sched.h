#ifndef SCHED_H
#define SCHED_H

#include "task.h"
#include <stdint.h>

/* Scheduler initialization */
void sched_init(void);
int sched_is_initialized(void);
task_t *sched_idle_task(void);

/* Add/remove tasks from scheduler */
void sched_add_task(task_t *task);
void sched_remove_task(task_t *task);

/* Enable/disable PIT preemption. Explicit yields and exits remain usable. */
void sched_start(void);
void sched_stop(void);

/* Scheduler tick (called from timer interrupt) */
void sched_tick(void);

/* Manual schedule */
void sched_schedule(void);

/* Yield current task */
void sched_yield(void);

/* Block/unblock tasks */
void sched_block_current(void);
void sched_unblock_task(task_t *task);
void sched_exit_current(void);

/* Zero-initialized FIFO (wait_queue_t in task.h). Check the condition and
 * call sched_wait_locked under the SAME irq_save; recheck after waking.
 * IRQ handlers may wake tasks, but must never wait. */
int sched_wait_locked(wait_queue_t *queue);
int sched_wake_one(wait_queue_t *queue);
void sched_wake_all(wait_queue_t *queue);

/* 1 = elapsed, 0 = unavailable or interrupted. Zero delay yields. */
int sched_sleep_ms(uint32_t ms);
void sched_cancel_sleepers(void);

#endif
