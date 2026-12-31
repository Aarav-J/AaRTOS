#ifndef INC_MUTEX_H
#define INC_MUTEX_H

#include "core/kernel.h"

struct mutex {
    tcb_t *owner;
    tcb_t *waiting_head;
    mutex_t *held_next;
    volatile bool locked;
};

// Mutex functions
#define MUTEX_INIT { .locked = false }
void mutex_lock(mutex_t *m);
void mutex_unlock(mutex_t *m);

#endif
