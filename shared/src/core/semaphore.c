#include "core/semaphore.h"
#include "core/kernel-internal.h"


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
