#include "core/kernel.h"
#include "core/print.h"
#include <libopencm3/cm3/scb.h>
#include <libopencm3/cm3/systick.h>
#include "core/system.h"
#include <stddef.h>

/* ==========================================================================
 * Static data
 * ========================================================================== */

static tcb_t tcb_pool[MAX_TASKS];
static uint8_t task_stacks[MAX_TASKS][TASK_STACK_SIZE * 4] __attribute__((aligned(8)));

/* Non-static so assembly (context_switch.S) can access it */
tcb_t *current_task = NULL;

static tcb_t *ready_head = NULL;
extern volatile uint64_t ticks;

/* ==========================================================================
 * TCB pool management
 * ========================================================================== */

static tcb_t *alloc_tcb(void) {
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tcb_pool[i].state == TASK_DEAD) {
            return &tcb_pool[i];
        }
    }
    return NULL;
}

/* ==========================================================================
 * Ready list management
 * ========================================================================== */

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

/* ==========================================================================
 * Kernel init / start
 * ========================================================================== */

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

