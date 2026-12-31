#ifndef INC_SEMAPHORE_H
#define INC_SEMAPHORE_H

#include "core/kernel.h"

struct semaphore {
    uint32_t current_count;
    uint32_t max_count;
    tcb_t *waiting_head;
};

typedef enum {
    SEM_OK = 0,
    SEM_ERR_NULL = -1,
    SEM_ERR_CONFIG = -2,
    SEM_ERR_CONTEXT = -3,
    SEM_ERR_STATE = -4,
    SEM_ERR_FULL = -5
} semaphore_result_t;

// Semaphore functions
int semaphore_init(sem_t *s, uint32_t initial_count, uint32_t max_count);
int semaphore_take(sem_t *s);
int semaphore_give(sem_t *s);

#endif
