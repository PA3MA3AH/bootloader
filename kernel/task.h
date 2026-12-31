#ifndef TASK_H
#define TASK_H

#include <stdint.h>
#include "interrupts.h"

#define TASK_MAX_TASKS        256
#define TASK_NAME_MAX         64
#define TASK_STACK_SIZE       (16 * 1024)  // 16 KB default stack
#define TASK_DEFAULT_SLICE    10U          /* PIT ticks */

#define TASK_STATE_READY      0
#define TASK_STATE_RUNNING    1
#define TASK_STATE_BLOCKED    2
#define TASK_STATE_TERMINATED 3

typedef struct {
    uint64_t rax, rbx, rcx, rdx;
    uint64_t rsi, rdi, rbp, rsp; /* RSP at the saved RIP, after RET. */
    uint64_t r8, r9, r10, r11;
    uint64_t r12, r13, r14, r15;
    uint64_t rip;
    uint64_t rflags;
    uint64_t cr3;
    _Alignas(16) uint8_t fx[512]; /* FXSAVE64: x87, MMX, SSE and MXCSR */
} task_context_t;

/* Zero-initialized FIFO of tasks blocked on a condition. */
typedef struct wait_queue {
    struct task *head, *tail;
} wait_queue_t;

typedef struct task {
    uint32_t tid;
    char name[TASK_NAME_MAX];
    uint32_t state;
    uint32_t priority;
    
    task_context_t context;
    
    uint64_t stack_base;
    uint64_t stack_size;
    
    uint64_t kernel_stack;
    uint64_t user_stack;
    struct address_space *space;
    struct process *process;
    uint32_t exit_status;
    
    uint64_t entry_point;
    
    uint64_t time_slice;
    uint64_t time_used;
    
    struct task *next;       /* task registry */
    struct task *ready_next; /* scheduler FIFO */
    struct wait_queue *waiting_on;
    struct task *wait_prev, *wait_next;
    wait_queue_t child_waiters;
    struct mutex *owned_mutexes;
    struct mutex *waiting_mutex;
    uint64_t wake_tick;
    int sleep_elapsed;
    uint32_t pending_signal;
    
    int is_kernel_task;
    INTERRUPT_FRAME *syscall_frame;
    uint32_t last_error;
} task_t;

/* Task management */
void task_init(void);
int task_is_initialized(void);

/* Kernel tasks use a void entry(void) function.
 * Save the TID before scheduling: return and sys_exit free the task and its
 * stack automatically. Destroy unstarted tasks explicitly on setup failure. */
task_t* task_create(const char *name, uint64_t entry, int is_kernel, uint32_t priority);
/* Transfers ownership of the address space on success. */
task_t *task_create_user(const char *name, struct address_space *space, uint64_t entry);
/* Clone a user task from the copied interrupt frame (RAX forced to zero). */
task_t *task_create_fork(const char *name, struct address_space *space,
                         const INTERRUPT_FRAME *frame, const void *fx);
void task_destroy(task_t *task);
int task_signal_pending(const task_t *task);

task_t* task_get_current(void);
void task_set_current(task_t *task);

/* Borrowed until the next switch. Keep IRQs masked to dereference it. */
task_t* task_get_by_tid(uint32_t tid);

void task_set_state(task_t *task, uint32_t state);
uint32_t task_get_state(task_t *task);

/* Cooperative kernel switch at a SysV call boundary, not an IRQ frame. */
void task_switch(task_t *from, task_t *to);
void task_yield(void);

#endif
