#include "core/kernel.h"
#include "core/print.h"
#include <libopencm3/cm3/scb.h>
#include <libopencm3/cm3/systick.h>
// #include "core/system.h"
// #include "libopencm3/cm3/cortex.h"
// #include "libopencm3/cm3/nvic.h"
// #include <math.h>

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static uint32_t critical_enter(void);
static void critical_exit(uint32_t saved_primask);

static uint8_t calculate_effective_priority(const tcb_t *task);
static void propagate_priority(tcb_t *task);

static int block_task(queue_t *q, bool isSending);
static int wake_task(queue_t *q, bool isSending);

static tcb_t tcb_pool[MAX_TASKS]; // Zero initialized all tasks start as TASK_DEAD
// 1Kb stack
static uint8_t task_stacks[MAX_TASKS][TASK_STACK_SIZE * 4] __attribute__((aligned(8)));

tcb_t *current_task = NULL; // Extern visible

static tcb_t *ready_head = NULL;
extern volatile uint64_t ticks;

#define KERNEL_ASSERT(condition) \
    do {                         \
        if(!(condition)) {     \
            kernel_assert_fail(); \
        }                           \
    } while (0)




static tcb_t *alloc_tcb(void) { // Find a free TCB in the pool ->
    for (int i = 0; i < MAX_TASKS; i++) {
        // First task that is dead is free to use
        if (tcb_pool[i].state == TASK_DEAD) {
            return &tcb_pool[i];
        }
    }
    return NULL;
}

static void kernel_assert_fail(void) {
    __asm volatile("cpsid i" ::: "memory");
    while(1) {
        __asm volatile("nop");
    }
}

// Inserts at the tail of the ready list.
static void ready_list_add(tcb_t *tcb) {
    tcb->state = TASK_READY;
    if (ready_head == NULL) {
        ready_head = tcb;
        tcb->next = tcb;
        tcb->prev = tcb;
    } else {
        tcb->next = ready_head;
        tcb->prev = ready_head->prev;
        ready_head->prev->next = tcb;
        ready_head->prev = tcb;
    }
}


static uint32_t read_ipsr(void) {
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr"
        : "=r" (ipsr)
        );
    return ipsr;
}
// priority based scheduler
static tcb_t *scheduler(void) {
    if (ready_head == NULL) return NULL;
    tcb_t* curr = current_task != NULL  ? current_task->next : ready_head;
    const tcb_t* traversal_start = curr;
    tcb_t* next_task = NULL;
    do {
        if(curr->state == TASK_READY || curr->state == TASK_RUNNING) {
            if(next_task == NULL || curr->eff_priority < next_task->eff_priority) {
                next_task = curr;
            }
        }

        curr = curr->next;

    } while(curr != traversal_start);

    return next_task;

}

// Functions to help PendSV assembly code to save and restore context.
void save_context(uint32_t *psp) {
    if (current_task != NULL) {
        current_task->sp = psp;
    }
}

tcb_t *get_next_task(void) {
    return scheduler();
}

uint32_t *load_context(tcb_t *next_task) {
    if(current_task != NULL && current_task->state == TASK_RUNNING) {
        current_task->state = TASK_READY;
    }
    current_task = next_task;
    if (next_task) next_task->state = TASK_RUNNING;
    return next_task ? next_task->sp : NULL;
}


tcb_t *os_task_create(const char *name, void (*entry)(void *), void *arg, uint8_t priority) {
    tcb_t *tcb = alloc_tcb();
    if (tcb == NULL) {
        print("ERROR: No free TCB!\r\n");
        return NULL;
    }

    int stack_idx = tcb - tcb_pool;
    uint8_t *stack = task_stacks[stack_idx];

    tcb->state = TASK_READY;
    tcb->entry = entry;
    tcb->arg = arg;
    tcb->stack_base = stack;
    tcb->stack_size = TASK_STACK_SIZE * 4;
    tcb->wakeup_tick = 0;
    tcb->base_priority = priority;
    tcb->eff_priority = priority;
    tcb->wait_reason = WAIT_NONE;
    int i;
    for (i = 0; i < 11 && name[i] != '\0'; i++) tcb->name[i] = name[i];
    tcb->name[i] = '\0';


    uint32_t *sp = (uint32_t *)(stack + tcb->stack_size);

    /* Exception frame (higher addresses, popped by CPU on BX LR) */
    *(--sp) = 0x01000000;            /* xPSR: Thumb bit */
    *(--sp) = (uint32_t)entry;       /* PC: entry point */
    *(--sp) = 0x00000000;            /* LR: return addr (crash if returns) */
    *(--sp) = 0x00000000;            /* r12 */
    *(--sp) = 0x00000000;            /* r3 */
    *(--sp) = 0x00000000;            /* r2 */
    *(--sp) = 0x00000000;            /* r1 */
    *(--sp) = (uint32_t)arg;         /* r0: task argument */

    /* Callee-saved area (lower addresses, popped by PendSV ldmia) */
    *(--sp) = 0xFFFFFFFD;            /* LR: EXC_RETURN (Thread+PSP) */
    *(--sp) = 0x00000000;            /* r11 */
    *(--sp) = 0x00000000;            /* r10 */
    *(--sp) = 0x00000000;            /* r9 */
    *(--sp) = 0x00000000;            /* r8 */
    *(--sp) = 0x00000000;            /* r7 */
    *(--sp) = 0x00000000;            /* r6 */
    *(--sp) = 0x00000000;            /* r5 */
    *(--sp) = 0x00000000;            /* r4 */

    tcb->sp = sp;                    /* points to r4 (lowest addr) */
    ready_list_add(tcb);

    print("Task '");
    print(name);
    println("' created.");
    return tcb;
}


void mutex_lock(mutex_t *m) {
    KERNEL_ASSERT(m != NULL);
    KERNEL_ASSERT(read_ipsr() == 0);
    uint32_t primask = critical_enter();

    KERNEL_ASSERT(primask == 0);
    KERNEL_ASSERT(current_task != NULL);
    KERNEL_ASSERT(current_task ->state == TASK_RUNNING);
    if (!m->locked) {
        m->locked = true;
        m->owner = current_task;
        m->held_next = current_task->held_mutexes;
        current_task->held_mutexes = m;
        critical_exit(primask);
        return;
    }

    KERNEL_ASSERT(m->owner != NULL);
    KERNEL_ASSERT(m->owner != current_task);
    if(m->owner != current_task) {
        current_task->waiting_next = NULL;
        if(m->waiting_head == NULL) {
            m->waiting_head = current_task;
        } else {
            tcb_t *curr = m->waiting_head;
            while(curr->waiting_next != NULL) {
                curr = curr->waiting_next;
            }
            curr->waiting_next = current_task;
        }
        current_task->waiting_mutex = m;
        current_task->state = TASK_BLOCKED;
        current_task->wait_reason = WAIT_MUTEX;

        propagate_priority(m->owner);
        REQUEST_PENDSV; // Request pendsv
    }
    critical_exit(primask);
}

void mutex_unlock(mutex_t *m) {
    KERNEL_ASSERT(m != NULL);
    KERNEL_ASSERT(read_ipsr() == 0);
    uint32_t primask = critical_enter();

    KERNEL_ASSERT(primask == 0);
    KERNEL_ASSERT(current_task != NULL);
    KERNEL_ASSERT(current_task->state == TASK_RUNNING);
    KERNEL_ASSERT(m->locked);
    KERNEL_ASSERT(m->owner == current_task);
    mutex_t *prev = NULL;
    mutex_t *curr = current_task->held_mutexes;

    // Remove the mutex from the task's held list.
    while(curr != NULL && curr != m) {
        prev = curr;
        curr = curr->held_next;
    }
    KERNEL_ASSERT(curr == m);

    if(prev == NULL) {
        current_task->held_mutexes = curr->held_next;
    } else {
        prev->held_next = curr->held_next;
    }
    m->held_next = NULL;

    // Figure out next owner
    if(m->waiting_head == NULL) {
        m->locked = false;
        m->owner = NULL;
        propagate_priority(current_task);
        REQUEST_PENDSV;
        critical_exit(primask);
        return;
    } else {
        tcb_t *wait_prev = NULL;
        tcb_t *wait_curr = m->waiting_head;
        tcb_t *best = NULL;
        tcb_t *best_prev = NULL;
        while(wait_curr != NULL) {
            KERNEL_ASSERT(wait_curr->state == TASK_BLOCKED);
            KERNEL_ASSERT(wait_curr->wait_reason == WAIT_MUTEX);
            KERNEL_ASSERT(wait_curr->waiting_mutex == m);
            if(best == NULL || wait_curr->eff_priority < best->eff_priority){
                best = wait_curr;
                best_prev = wait_prev;
            }
            wait_prev = wait_curr;
            wait_curr = wait_curr->waiting_next;
        }

        if(best_prev == NULL) {
            m->waiting_head = best->waiting_next;
        } else {
            best_prev->waiting_next = best->waiting_next;
        }

        m->owner = best;
        m->held_next = best->held_mutexes;
        best->held_mutexes = m;
        best->waiting_next = NULL;
        best->waiting_mutex = NULL;
        best->wait_reason = WAIT_NONE;
        best->state = TASK_READY;
        propagate_priority(current_task);
        propagate_priority(best);
        REQUEST_PENDSV; // Request pendsv
        critical_exit(primask);
    }

}


static uint32_t critical_enter(void) {

    uint32_t saved_primask;

    __asm volatile(
        "mrs %0, primask\n"
        "cpsid i"
        : "=r" (saved_primask)
        :
        : "memory"
    );
    return saved_primask;
}

static void critical_exit(uint32_t saved_primask) {
    __asm volatile(
        "msr primask, %0"
        :
        : "r" (saved_primask)
        : "memory"
    );
}


static void idle_task(void *arg) {
    SCB_SCR &= ~SCB_SCR_SLEEPDEEP;
    while(true) {
        __asm volatile ("dsb" ::: "memory");
        __asm volatile ("wfi" ::: "memory");
        __asm volatile ("isb" ::: "memory");
    }

}
void os_kernel_init(void) {
    for (int i = 0; i < MAX_TASKS; i++) {
        tcb_pool[i].state = TASK_DEAD;
        tcb_pool[i].sp = NULL;
        tcb_pool[i].next = NULL;
        tcb_pool[i].prev = NULL;
    }
    current_task = NULL;
    ready_head = NULL;
    println("Kernel initialized.");
}

void os_kernel_start(void) {
    if (ready_head == NULL) {
        println("ERROR: No tasks to run!");
        return;
    }

    println("Starting kernel...");
    tcb_t *ret = os_task_create("IDLE", idle_task, (void*)0, 255);
    if (ret == NULL) {
        println("ERROR: os_task_create returned NULL");
        return;
    }
    /* Pick the first task before enabling any interrupts */
    tcb_t *first_task = scheduler();
    if (first_task == NULL) {
        println("ERROR: Scheduler returned NULL!");
        return;
    }

    print("First task: '");
    print(first_task->name);
    println("'");

    current_task = first_task;
    first_task->state = TASK_RUNNING;

    /* Set PSP to the first task's stack before starting Thread mode. */
    __asm volatile("MSR PSP, %0" : : "r" (first_task->sp));

    // pendsv lowest priority
    SCB_SHPR(SCB_SHPR_PRI_14_PENDSV) = 0xFF;
    // systick highest priority
    SCB_SHPR(SCB_SHPR_PRI_15_SYSTICK) = 0x40;


    // Moved systick enable out of here since having systick fire before svs makes pendsv save the
    // main() context on to the  first tasks stack and corrupts it.


    __asm volatile("SVC #0");


    while (1) { }
}



void os_delay(uint64_t ms) {
    if (ms == 0) {
        return;
    }
    uint32_t primask = critical_enter();
    uint64_t target = ticks + ms;

    current_task->wakeup_tick = target;
    current_task->wait_reason = WAIT_SLEEP;
    current_task->state = TASK_BLOCKED;
    REQUEST_PENDSV;
    critical_exit(primask);


}

void systick_helper() {
    ticks++;
    for(int i = 0; i < MAX_TASKS; i++) {
        tcb_t *curr = &tcb_pool[i];
        if(curr-> state == TASK_BLOCKED && curr->wait_reason == WAIT_SLEEP) {
            if(curr->wakeup_tick <= ticks) {
                curr->wait_reason = WAIT_NONE;
                curr->state = TASK_READY;
            }
        }
    }
}

static uint8_t calculate_effective_priority(const tcb_t *task) {
    // I want to traverse all of the held_mutexes for the task
    // and then I want to traverse all of the waiting_nexts for each mutex being held
    // Want to save the minimum effective priority

    uint8_t curr_min = task->base_priority;
    mutex_t *curr_mutex = task->held_mutexes;
    while(curr_mutex != NULL) {
        tcb_t *wait_task = curr_mutex->waiting_head;
        while(wait_task != NULL) {
            if (wait_task->eff_priority < curr_min) {
                curr_min = wait_task->eff_priority;
            }
            wait_task = wait_task->waiting_next;
        }
        curr_mutex = curr_mutex->held_next;
    }
    return curr_min;
}

static void propagate_priority(tcb_t *task) {
    uint32_t primask;
    __asm volatile("mrs %0, primask" : "=r" (primask) : : "memory");
    KERNEL_ASSERT(primask != 0);
    KERNEL_ASSERT(task != NULL);

    tcb_t *curr_task = task;
    for (int depth = 0; depth < MAX_TASKS; depth++) {
        uint8_t new_priority = calculate_effective_priority(curr_task);
        if (new_priority == curr_task->eff_priority) {
            return;
        }
        curr_task->eff_priority = new_priority;

        if (curr_task->state != TASK_BLOCKED || curr_task->wait_reason != WAIT_MUTEX) {
            return;
        }

        KERNEL_ASSERT(curr_task->waiting_mutex != NULL);
        KERNEL_ASSERT(curr_task->waiting_mutex->locked);
        KERNEL_ASSERT(curr_task->waiting_mutex->owner != NULL);
        curr_task = curr_task->waiting_mutex->owner;
    }

    KERNEL_ASSERT(0);
}

int semaphore_init(sem_t *s, uint32_t initial_count, uint32_t max_count) {
    if (s == NULL) {
        return SEM_ERR_NULL;
    }
    if (read_ipsr() != 0) {
        return SEM_ERR_CONTEXT;
    }
    if (max_count == 0 || initial_count > max_count) {
        return SEM_ERR_CONFIG;
    }

    s->waiting_head = NULL;
    s->current_count = initial_count;
    s->max_count = max_count;
    return SEM_OK;
}

int semaphore_take(sem_t *s) {
    if (s == NULL) {
        return SEM_ERR_NULL;
    }
    if (read_ipsr() != 0) {
        return SEM_ERR_CONTEXT;
    }
    uint32_t primask = critical_enter();
    if (primask != 0 || current_task == NULL || current_task->state != TASK_RUNNING) {
        critical_exit(primask);
        return SEM_ERR_CONTEXT;
    }
    if (s->max_count == 0 || s->current_count > s->max_count) {
        critical_exit(primask);
        return SEM_ERR_CONFIG;
    }
    if (current_task->wait_reason != WAIT_NONE || current_task->waiting_next != NULL ||
        current_task->waiting_mutex != NULL || current_task->waiting_semaphore != NULL ||
        (s->waiting_head != NULL && s->current_count != 0)) {
        critical_exit(primask);
        return SEM_ERR_STATE;
    }
    if (s->current_count > 0) {
        s->current_count--;
        critical_exit(primask);
        return SEM_OK;
    }

    tcb_t *tail = NULL;
    tcb_t *curr = s->waiting_head;
    int visited = 0;
    while (curr != NULL) {
        if (visited++ >= MAX_TASKS || curr == current_task ||
            curr->state != TASK_BLOCKED || curr->wait_reason != WAIT_SEMAPHORE ||
            curr->waiting_semaphore != s) {
            critical_exit(primask);
            return SEM_ERR_STATE;
        }
        tail = curr;
        curr = curr->waiting_next;
    }

    current_task->waiting_next = NULL;
    if (tail == NULL) {
        s->waiting_head = current_task;
    } else {
        tail->waiting_next = current_task;
    }
    current_task->waiting_semaphore = s;
    current_task->state = TASK_BLOCKED;
    current_task->wait_reason = WAIT_SEMAPHORE;
    REQUEST_PENDSV;
    critical_exit(primask);
    return SEM_OK;
}

int semaphore_give(sem_t *s) {
    if (s == NULL) {
        return SEM_ERR_NULL;
    }
    if (read_ipsr() != 0) {
        return SEM_ERR_CONTEXT;
    }
    uint32_t primask = critical_enter();
    if (primask != 0 || current_task == NULL || current_task->state != TASK_RUNNING) {
        critical_exit(primask);
        return SEM_ERR_CONTEXT;
    }
    if (s->max_count == 0 || s->current_count > s->max_count) {
        critical_exit(primask);
        return SEM_ERR_CONFIG;
    }
    if (s->waiting_head == NULL) {
        if (s->current_count == s->max_count) {
            critical_exit(primask);
            return SEM_ERR_FULL;
        }
        s->current_count++;
        critical_exit(primask);
        return SEM_OK;
    }
    if (s->current_count != 0) {
        critical_exit(primask);
        return SEM_ERR_STATE;
    }

    tcb_t *wait_prev = NULL;
    tcb_t *wait_curr = s->waiting_head;
    tcb_t *best = NULL;
    tcb_t *best_prev = NULL;
    int visited = 0;
    while (wait_curr != NULL) {
        if (visited++ >= MAX_TASKS || wait_curr->state != TASK_BLOCKED ||
            wait_curr->wait_reason != WAIT_SEMAPHORE || wait_curr->waiting_semaphore != s) {
            critical_exit(primask);
            return SEM_ERR_STATE;
        }
        if (best == NULL || wait_curr->eff_priority < best->eff_priority) {
            best = wait_curr;
            best_prev = wait_prev;
        }
        wait_prev = wait_curr;
        wait_curr = wait_curr->waiting_next;
    }
    if (best_prev == NULL) {
        s->waiting_head = best->waiting_next;
    } else {
        best_prev->waiting_next = best->waiting_next;
    }
    best->waiting_next = NULL;
    best->waiting_semaphore = NULL;
    best->wait_reason = WAIT_NONE;
    best->state = TASK_READY;
    REQUEST_PENDSV;
    critical_exit(primask);
    return SEM_OK;
}



int queue_init(queue_t *q, void *storage, uint32_t size, uint32_t capacity, uint32_t message_size) {
    if (q == NULL || storage == NULL) {
        return QUEUE_ERR_NULL;
    }
    if (read_ipsr() != 0) {
        return QUEUE_ERR_CONTEXT;
    }
    if (size == 0 || capacity == 0 || message_size == 0) {
        return QUEUE_ERR_CONFIG;
    }
    if (capacity > size / message_size) {
        return QUEUE_ERR_STORAGE;
    }
    q->storage = storage;
    q->message_size = message_size;
    q->capacity = capacity;
    q->head = 0;
    q->tail = 0;
    q->count = 0;
    q->send_waiting_head = NULL;
    q->receive_waiting_head = NULL;
    return QUEUE_OK;
}

static int queue_validate_state(const queue_t *q) {
    if (q->storage == NULL || q->capacity == 0 || q->message_size == 0 ||
        q->capacity > UINT32_MAX / q->message_size) {
        return QUEUE_ERR_CONFIG;
    }
    if (q->count > q->capacity || q->head >= q->capacity || q->tail >= q->capacity) {
        return QUEUE_ERR_STATE;
    }
    return QUEUE_OK;
}

static int queue_validate(const queue_t *q, const void *message, uint32_t saved_primask) {
    if (q == NULL || message == NULL) {
        return QUEUE_ERR_NULL;
    }
    if (read_ipsr() != 0 || saved_primask != 0 || current_task == NULL ||
        current_task->state != TASK_RUNNING) {
        return QUEUE_ERR_CONTEXT;
    }
    return queue_validate_state(q);
}

static int queue_send_locked(queue_t *q, const void *message) {
    if (q->count == q->capacity) {
        return QUEUE_ERR_FULL;
    }
    int ret = wake_task(q, false);
    if (ret != QUEUE_OK) {
        return ret;
    }
    uint8_t *starting_addr = q->storage + (q->tail * q->message_size);
    memcpy(starting_addr, message, q->message_size);
    q->tail++;
    q->tail %= q->capacity;
    q->count++;
    return QUEUE_OK;
}

static int queue_receive_locked(queue_t *q, void *message) {
    if (q->count == 0) {
        return QUEUE_ERR_EMPTY;
    }
    int ret = wake_task(q, true);
    if (ret != QUEUE_OK) {
        return ret;
    }
    uint8_t *message_addr = q->storage + (q->head * q->message_size);
    memcpy(message, message_addr, q->message_size);
    q->head++;
    q->head %= q->capacity;
    q->count--;
    return QUEUE_OK;
}

int queue_try_send(queue_t *q, const void *message) {
    uint32_t primask = critical_enter();
    int ret = queue_validate(q, message, primask);
    if (ret == QUEUE_OK) {
        ret = queue_send_locked(q, message);
    }
    critical_exit(primask);
    return ret;
}

int queue_try_receive(queue_t *q, void *message) {
    uint32_t primask = critical_enter();
    int ret = queue_validate(q, message, primask);
    if (ret == QUEUE_OK) {
        ret = queue_receive_locked(q, message);
    }
    critical_exit(primask);
    return ret;
}


int queue_send(queue_t *q, const void *message) {
    while (1) {
        uint32_t primask = critical_enter();
        int ret = queue_validate(q, message, primask);
        if (ret == QUEUE_OK) {
            ret = queue_send_locked(q, message);
        }
        if (ret != QUEUE_ERR_FULL) {
            critical_exit(primask);
            return ret;
        }
        ret = block_task(q, true);
        critical_exit(primask);
        if (ret != QUEUE_OK) {
            return ret;
        }
    }
}

int queue_receive(queue_t *q, void *message) {
    while (1) {
        uint32_t primask = critical_enter();
        int ret = queue_validate(q, message, primask);
        if (ret == QUEUE_OK) {
            ret = queue_receive_locked(q, message);
        }
        if (ret != QUEUE_ERR_EMPTY) {
            critical_exit(primask);
            return ret;
        }
        ret = block_task(q, false);
        critical_exit(primask);
        if (ret != QUEUE_OK) {
            return ret;
        }
    }
}

static int block_task(queue_t *q, bool isSending) {
    if (q == NULL) {
        return QUEUE_ERR_NULL;
    }
    uint32_t primask;
    __asm volatile("mrs %0, primask" : "=r" (primask) : : "memory");
    if (primask == 0 || read_ipsr() != 0 || current_task == NULL ||
        current_task->state != TASK_RUNNING) {
        return QUEUE_ERR_CONTEXT;
    }
    int ret = queue_validate_state(q);
    if (ret != QUEUE_OK) {
        return ret;
    }
    if (current_task->wait_reason != WAIT_NONE || current_task->waiting_next != NULL ||
        current_task->waiting_mutex != NULL || current_task->waiting_semaphore != NULL ||
        current_task->waiting_queue != NULL ||
        (isSending ? q->count != q->capacity : q->count != 0)) {
        return QUEUE_ERR_STATE;
    }

    tcb_t **head = isSending ? &q->send_waiting_head : &q->receive_waiting_head;
    wait_reason_t reason = isSending ? WAIT_QUEUE_SEND : WAIT_QUEUE_RECEIVE;
    tcb_t *tail = NULL;
    tcb_t *curr = *head;
    unsigned int visited = 0;
    while (curr != NULL) {
        if (visited++ >= MAX_TASKS || curr == current_task ||
            curr->state != TASK_BLOCKED || curr->wait_reason != reason ||
            curr->waiting_queue != q) {
            return QUEUE_ERR_STATE;
        }
        tail = curr;
        curr = curr->waiting_next;
    }

    current_task->waiting_next = NULL;
    if (tail == NULL) {
        *head = current_task;
    } else {
        tail->waiting_next = current_task;
    }
    current_task->waiting_queue = q;
    current_task->wait_reason = reason;
    current_task->state = TASK_BLOCKED;
    REQUEST_PENDSV;
    return QUEUE_OK;
}




static int wake_task(queue_t *q, bool isSending) {
    if (q == NULL) {
        return QUEUE_ERR_NULL;
    }
    uint32_t primask;
    __asm volatile("mrs %0, primask" : "=r" (primask) : : "memory");
    if (primask == 0 || read_ipsr() != 0 || current_task == NULL ||
        current_task->state != TASK_RUNNING) {
        return QUEUE_ERR_CONTEXT;
    }
    int ret = queue_validate_state(q);
    if (ret != QUEUE_OK) {
        return ret;
    }

    tcb_t **head = isSending ? &q->send_waiting_head : &q->receive_waiting_head;
    wait_reason_t reason = isSending ? WAIT_QUEUE_SEND : WAIT_QUEUE_RECEIVE;
    tcb_t *wait_prev = NULL;
    tcb_t *wait_curr = *head;
    tcb_t *best = NULL;
    tcb_t *best_prev = NULL;
    unsigned int visited = 0;
    while (wait_curr != NULL) {
        if (visited++ >= MAX_TASKS || wait_curr->state != TASK_BLOCKED ||
            wait_curr->wait_reason != reason || wait_curr->waiting_queue != q) {
            return QUEUE_ERR_STATE;
        }
        if (best == NULL || wait_curr->eff_priority < best->eff_priority) {
            best = wait_curr;
            best_prev = wait_prev;
        }
        wait_prev = wait_curr;
        wait_curr = wait_curr->waiting_next;
    }
    if (best == NULL) {
        return QUEUE_OK;
    }

    if (best_prev == NULL) {
        *head = best->waiting_next;
    } else {
        best_prev->waiting_next = best->waiting_next;
    }
    best->waiting_next = NULL;
    best->waiting_queue = NULL;
    best->wait_reason = WAIT_NONE;
    best->state = TASK_READY;
    REQUEST_PENDSV;
    return QUEUE_OK;
}
