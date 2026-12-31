#include "task.h"
#include "kheap.h"
#include "pmm.h"
#include "vmm.h"
#include "interrupts.h"
#include "sched.h"
#include "gdt.h"
#include "space.h"
#include <stddef.h>

/* Offsets consumed by task_switch.asm. */
#define CHECK_OFFSET(reg, offset) \
    _Static_assert(offsetof(task_context_t, reg) == (offset), "task context: " #reg)
CHECK_OFFSET(rax, 0);
CHECK_OFFSET(rbx, 8);
CHECK_OFFSET(rcx, 16);
CHECK_OFFSET(rdx, 24);
CHECK_OFFSET(rsi, 32);
CHECK_OFFSET(rdi, 40);
CHECK_OFFSET(rbp, 48);
CHECK_OFFSET(rsp, 56);
CHECK_OFFSET(r8, 64);
CHECK_OFFSET(r9, 72);
CHECK_OFFSET(r10, 80);
CHECK_OFFSET(r11, 88);
CHECK_OFFSET(r12, 96);
CHECK_OFFSET(r13, 104);
CHECK_OFFSET(r14, 112);
CHECK_OFFSET(r15, 120);
CHECK_OFFSET(rip, 128);
CHECK_OFFSET(rflags, 136);
CHECK_OFFSET(cr3, 144);
CHECK_OFFSET(fx, 160);
#undef CHECK_OFFSET

extern void task_switch_asm(task_context_t *from, const task_context_t *to,
                            task_t **current, task_t *next, task_t *retire);
extern void task_return_asm(void);
extern void task_user_asm(void);
extern void task_fork_asm(void);

static int task_initialized = 0;
static task_t *current_task = NULL;
static task_t *task_list = NULL;
static uint32_t next_tid = 1;
static task_t boot_task;

/* Helper: string copy */
static void task_strcpy(char *dst, const char *src, uint32_t max_len) {
    uint32_t i = 0;
    if (!dst || !src || max_len == 0) return;
    while (src[i] && i + 1 < max_len) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* Helper: memory zero */
static void task_memzero(void *ptr, uint64_t size) {
    uint8_t *p = (uint8_t*)ptr;
    for (uint64_t i = 0; i < size; i++) {
        p[i] = 0;
    }
}

void task_init(void) {
    if (task_initialized) return;
    /* The first switch must save the already running kernel stack. */
    boot_task.tid = next_tid++;
    task_strcpy(boot_task.name, "kernel", TASK_NAME_MAX);
    boot_task.state = TASK_STATE_RUNNING;
    boot_task.is_kernel_task = 1;
    boot_task.kernel_stack = tss_kernel_stack();
    boot_task.time_slice = TASK_DEFAULT_SLICE;
    current_task = task_list = &boot_task;
    task_initialized = 1;
}

int task_is_initialized(void) {
    return task_initialized;
}

static task_t *create_locked(const char *name, uint64_t entry, int is_kernel, uint32_t priority) {
    task_t *task;
    uint64_t stack_phys;

    if (!task_initialized || !entry || !is_kernel || !next_tid) {
        return NULL;
    }
    
    task = (task_t*)kmalloc(sizeof(task_t));
    if (!task) {
        return NULL;
    }
    
    task_memzero(task, sizeof(task_t));
    
    task->tid = next_tid++;
    if (name) {
        task_strcpy(task->name, name, TASK_NAME_MAX);
    } else {
        task->name[0] = '\0';
    }
    
    task->state = TASK_STATE_READY;
    task->priority = priority;
    task->entry_point = entry;
    task->is_kernel_task = is_kernel;
    task->time_slice = TASK_DEFAULT_SLICE;
    task->time_used = 0;
    
    /* Allocate stack */
    uint64_t stack_pages = TASK_STACK_SIZE / PMM_PAGE_SIZE;
    if (TASK_STACK_SIZE % PMM_PAGE_SIZE) {
        stack_pages++;
    }
    
    stack_phys = (uint64_t)pmm_alloc_pages(stack_pages);
    if (!stack_phys) {
        kfree(task);
        return NULL;
    }
    
    task->stack_base = stack_phys;
    task->stack_size = stack_pages * PMM_PAGE_SIZE;
    
    /* A kernel stack requires intact identity mappings on every page. */
    for (uint64_t i = 0; i < stack_pages; ++i) {
        uint64_t page = stack_phys + i * PMM_PAGE_SIZE;
        if (vmm_translate(page) != page) {
            for (uint64_t j = 0; j < stack_pages; ++j)
                pmm_free_page((void *)(stack_phys + j * PMM_PAGE_SIZE));
            kfree(task);
            return NULL;
        }
    }
    task->kernel_stack = stack_phys + task->stack_size;

    /* Emulate CALL: at function entry RSP % 16 == 8, with a real return PC. */
    task->context.rsp = task->kernel_stack - sizeof(uint64_t);
    *(uint64_t *)task->context.rsp = (uintptr_t)task_return_asm;
    task->context.rip = entry;
    task->context.rflags = 0x202; /* IF set */
    /* Initial x87 control word 0x037f and MXCSR 0x1f80, empty register file. */
    task->context.fx[0] = 0x7f;
    task->context.fx[1] = 0x03;
    task->context.fx[24] = 0x80;
    task->context.fx[25] = 0x1f;
    
    /* A kernel worker must never inherit a spawning process's private CR3. */
    task->context.cr3 = vmm_kernel_root();
    
    /* Add to task list */
    task->next = task_list;
    task_list = task;
    
    return task;
}

task_t *task_create(const char *name, uint64_t entry, int is_kernel, uint32_t priority) {
    uint64_t flags = irq_save();
    task_t *task = create_locked(name, entry, is_kernel, priority);
    irq_restore(flags);
    return task;
}

task_t *task_create_user(const char *name, address_space_t *space, uint64_t entry) {
    uint64_t perm;
    if (!space_alias(space, entry, &perm) || (perm & VMM_NO_EXEC) ||
        !space_alias(space, USER_STACK_TOP - 1, &perm) || (perm & USER_RW) != USER_RW)
        return NULL;
    uint64_t flags = irq_save();
    task_t *t = create_locked(name, (uintptr_t)task_user_asm, 1, 0);
    if (t) {
        t->space = space;
        t->entry_point = entry;
        t->is_kernel_task = 0;
        t->user_stack = USER_STACK_TOP;
        t->context.cr3 = space_root(space);
        t->context.rflags = 2; /* Interrupts remain masked until IRETQ. */
        t->context.rdi = entry;
        t->context.rsi = t->user_stack;
        t->context.rdx = GDT_USER_CS;
        t->context.rcx = GDT_USER_DS;
    }
    irq_restore(flags);
    return t;
}

task_t *task_create_fork(const char *name, address_space_t *space,
                         const INTERRUPT_FRAME *frame, const void *fx) {
    uint64_t perm;
    if (!space || !frame || !fx || frame->cs != GDT_USER_CS ||
        frame->ss != GDT_USER_DS ||
        !space_alias(space, frame->rip, &perm) || (perm & VMM_NO_EXEC) ||
        !space_alias(space, USER_STACK_TOP - 1, &perm) || !(perm & VMM_NO_EXEC) ||
        !(perm & (VMM_WRITE | USER_COW)))
        return NULL;
    uint64_t flags = irq_save();
    task_t *t = create_locked(name, (uintptr_t)task_fork_asm, 1, 0);
    if (t) {
        uint64_t top = t->kernel_stack;
        uint64_t at = (top - sizeof(INTERRUPT_FRAME)) & ~15ULL;
        INTERRUPT_FRAME *copy = (void *)at;
        *copy = *frame;
        copy->rax = 0;
        copy->vector = 0;
        copy->error_code = 0;
        const uint8_t *src = fx;
        for (unsigned i = 0; i < sizeof(t->context.fx); ++i)
            t->context.fx[i] = src[i];
        t->context.rsp = at;
        t->context.rip = (uintptr_t)task_fork_asm;
        t->context.rflags = 2; /* IF stays clear until IRETQ into user mode. */
        t->context.cr3 = space_root(space);
        t->space = space;
        t->entry_point = copy->rip;
        t->user_stack = copy->rsp;
        t->is_kernel_task = 0;
    }
    irq_restore(flags);
    return t;
}

int task_signal_pending(const task_t *task) {
    return task && task->pending_signal != 0;
}

static void destroy_locked(task_t *task) {
    task_t *prev, *current;
    uint64_t stack_pages;
    
    if (!task_initialized || !task || task == current_task || task == &boot_task ||
        task == sched_idle_task()) {
        return;
    }
    
    /* Remove from task list */
    prev = NULL;
    current = task_list;
    
    while (current) {
        if (current == task) {
            /* Do not tear down an operation suspended inside a mutex. */
            if (task->owned_mutexes || task->process) return;
            if (prev) {
                prev->next = current->next;
            } else {
                task_list = current->next;
            }
            break;
        }
        prev = current;
        current = current->next;
    }
    
    if (!current) return;
    sched_remove_task(task);
    if (task->space) space_destroy(task->space);

    /* Free stack */
    if (task->stack_base) {
        stack_pages = task->stack_size / PMM_PAGE_SIZE;
        for (uint64_t i = 0; i < stack_pages; i++) {
            pmm_free_page((void*)(task->stack_base + i * PMM_PAGE_SIZE));
        }
    }
    
    /* Free task structure */
    kfree(task);
}

void task_destroy(task_t *task) {
    uint64_t flags = irq_save();
    destroy_locked(task);
    irq_restore(flags);
}

task_t* task_get_current(void) {
    return current_task;
}

void task_set_current(task_t *task) {
    current_task = task;
}

task_t* task_get_by_tid(uint32_t tid) {
    task_t *task;
    
    if (!task_initialized) {
        return NULL;
    }
    
    uint64_t flags = irq_save();
    task = task_list;
    while (task && task->tid != tid) task = task->next;
    irq_restore(flags);
    return task;
}

void task_set_state(task_t *task, uint32_t state) {
    if (task) {
        task->state = state;
    }
}

uint32_t task_get_state(task_t *task) {
    if (task) {
        return task->state;
    }
    return TASK_STATE_TERMINATED;
}

void task_switch(task_t *from, task_t *to) {
    if (!from || !to || from == to || to->state == TASK_STATE_TERMINATED) {
        return;
    }

    uint64_t flags = irq_save();
    tss_set_kernel_stack(to->kernel_stack);
    task_switch_asm(&from->context, &to->context, &current_task, to,
                    from->state == TASK_STATE_TERMINATED ? from : NULL);
    irq_restore(flags);
}

void task_yield(void) {
    sched_yield();
}
