#ifndef INC_KERNEL_H
#define INC_KERNEL_H


#include <stdint.h>
#include <stdbool.h>

/* Maximum number of tasks the RTOS can manage */
#define MAX_TASKS       8

/* Stack size for each task (in 32-bit words, so 256 = 1KB stack) */
#define TASK_STACK_SIZE 256

typedef struct mutex mutex_t;


/* Task states */
typedef enum {
    TASK_READY    = 0,
    TASK_RUNNING  = 1,
    TASK_BLOCKED  = 2,
    TASK_DEAD     = 3
} task_state_t;

typedef enum {
    WAIT_NONE = 0,
    WAIT_SLEEP = 1,
    WAIT_MUTEX = 2,
    WAIT_QUEUE_SEND = 3,
    WAIT_QUEUE_RECEIVE = 4,
} wait_reason_t;
/* Task Control Block */
typedef struct tcb {
    uint32_t *sp;
    task_state_t state;
    void (*entry)(void *);
    void *arg;
    uint8_t *stack_base;
    uint32_t stack_size;
    uint64_t wakeup_tick;
    uint8_t base_priority; // priority assigned when creating the task
    uint8_t eff_priority; // priority used by the scheduler: maybe during inheritance
    struct mutex *waiting_mutex; // mutex the task is currently blocked on
    struct tcb *waiting_next; // next task in the resource wait list
    mutex_t *held_mutexes; // mutexes task currently holds
    wait_reason_t wait_reason;
    struct tcb *next;
    struct tcb *prev;
    char name[12];
} tcb_t;

struct mutex {
    tcb_t *owner;
    tcb_t *waiting_head;
    mutex_t *held_next;
    volatile bool locked;
};

#define MUTEX_INIT { .locked = false }

void mutex_lock(mutex_t *m);
void mutex_unlock(mutex_t *m);

/* ── Kernel API ── */
void        os_kernel_init(void);
void        os_kernel_start(void);
tcb_t*      os_task_create(const char *name, void (*entry)(void *), void *arg, uint8_t priority);
void        os_delay(uint64_t ms);

/* --- Helper functions --- */
void systick_helper();
static uint32_t critical_enter(void);
static void critical_exit(uint32_t saved_primask);

/* ── Functions called from PendSV assembly ── */
void        save_context(uint32_t *psp);
tcb_t*      get_next_task(void);
uint32_t*   load_context(tcb_t *next_task);

#endif /* INC_KERNEL_H */
