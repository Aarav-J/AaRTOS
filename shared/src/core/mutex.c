#include "core/mutex.h"
#include "core/kernel-internal.h"

static uint8_t calculate_effective_priority(const tcb_t *task);
static void propagate_priority(tcb_t *task);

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
