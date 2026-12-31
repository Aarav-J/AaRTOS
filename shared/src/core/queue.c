#include "core/queue.h"
#include "core/kernel-internal.h"
#include <string.h>

static int block_task(queue_t *q, bool isSending);
static int wake_task(queue_t *q, bool isSending);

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
