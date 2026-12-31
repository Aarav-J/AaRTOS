#ifndef INC_KERNEL_INTERNAL_H
#define INC_KERNEL_INTERNAL_H

#include "core/kernel.h"
#include <stddef.h>
#include <libopencm3/cm3/scb.h>

extern tcb_t *current_task;

uint32_t critical_enter(void);
void critical_exit(uint32_t saved_primask);
uint32_t read_ipsr(void);
void kernel_assert_fail(void);

#define KERNEL_ASSERT(condition) \
    do {                         \
        if(!(condition)) {     \
            kernel_assert_fail(); \
        }                           \
    } while (0)

#endif
