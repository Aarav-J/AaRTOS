#ifndef INC_QUEUE_H
#define INC_QUEUE_H

#include "core/kernel.h"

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

#endif
