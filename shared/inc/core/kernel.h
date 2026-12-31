#ifndef INC_KERNEL_H
#define INC_KERNEL_H


#include <stdint.h>
#include <stdbool.h>

/* Maximum number of tasks the RTOS can manage */
#define MAX_TASKS       8

/* Stack size for each task (in 32-bit words, so 256 = 1KB stack) */
#define TASK_STACK_SIZE 256
#define REQUEST_PENDSV SCB_ICSR = SCB_ICSR_PENDSVSET
typedef struct mutex mutex_t;
typedef struct semaphore sem_t;
typedef struct message_queue queue_t;
// Enum defs
typedef enum { // task states
    TASK_READY    = 0,
    TASK_RUNNING  = 1,
    TASK_BLOCKED  = 2,
    TASK_DEAD     = 3
} task_state_t;

typedef enum { // wait reasons
    WAIT_NONE = 0,
    WAIT_SLEEP = 1,
    WAIT_MUTEX = 2,
    WAIT_QUEUE_SEND = 3,
    WAIT_QUEUE_RECEIVE = 4,
    WAIT_SEMAPHORE = 5,
} wait_reason_t;

// struct defs
typedef struct tcb { // task control block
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
    sem_t *waiting_semaphore;
    queue_t *waiting_queue;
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

struct semaphore {
    uint32_t current_count;
    uint32_t max_count;
    tcb_t *waiting_head;
};

struct message_queue {
    uint8_t *storage;
    uint32_t message_size;
    uint32_t capacity;
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    tcb_t *send_waiting_head;
    tcb_t *receive_waiting_head;
};

typedef enum {
    SEM_OK = 0,
    SEM_ERR_NULL = -1,
    SEM_ERR_CONFIG = -2,
    SEM_ERR_CONTEXT = -3,
    SEM_ERR_STATE = -4,
    SEM_ERR_FULL = -5
} semaphore_result_t;

typedef enum {
    QUEUE_OK = 0,
    QUEUE_ERR_NULL = -1,
    QUEUE_ERR_CONFIG = -2,
    QUEUE_ERR_STORAGE = -3,
    QUEUE_ERR_FULL = -4,
    QUEUE_ERR_EMPTY = -5,
    QUEUE_ERR_CONTEXT = -6,
    QUEUE_ERR_STATE = -7
} queue_result_t;

// Message queue functions
int queue_init(queue_t *q, void *storage, uint32_t size, uint32_t capacity, uint32_t message_size);
int queue_try_send(queue_t *q, const void *message);
int queue_try_receive(queue_t *q, void *message);
int queue_send(queue_t *q, const void *message);
int queue_receive(queue_t *q, void *message);


// Semaphore functions
int semaphore_init(sem_t *s, uint32_t initial_count, uint32_t max_count);
int semaphore_take(sem_t *s);
int semaphore_give(sem_t *s);

// Mutex functions
#define MUTEX_INIT { .locked = false }
void mutex_lock(mutex_t *m);
void mutex_unlock(mutex_t *m);

// Kernel functions
void        os_kernel_init(void);
void        os_kernel_start(void);
tcb_t*      os_task_create(const char *name, void (*entry)(void *), void *arg, uint8_t priority);
void        os_delay(uint64_t ms);

// Helper functions
void systick_helper();

// Functions called from PendSV assembly
void        save_context(uint32_t *psp);
tcb_t*      get_next_task(void);
uint32_t*   load_context(tcb_t *next_task);

#endif /* INC_KERNEL_H */
