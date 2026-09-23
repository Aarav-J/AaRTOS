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

/* Non-static — context_switch.S references current_task by name.
 * Must have C linkage so the assembler's unmangled symbol resolves. */
extern "C" tcb_t *current_task = nullptr;

static tcb_t *ready_head = nullptr;
extern volatile uint64_t ticks;

/* ==========================================================================
 * TCB pool management
 * ========================================================================== */

static tcb_t *alloc_tcb() {
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tcb_pool[i].state == TASK_DEAD) {
            return &tcb_pool[i];
        }
    }
    return nullptr;
}

/* ==========================================================================
 * Ready list management
 * ========================================================================== */

static void ready_list_add(tcb_t *tcb) {
    tcb->state = TASK_READY;
    if (ready_head == nullptr) {
        ready_head  = tcb;
        tcb->next   = tcb;
        tcb->prev   = tcb;
    } else {
        tcb->next           = ready_head;
        tcb->prev           = ready_head->prev;
        ready_head->prev->next = tcb;
        ready_head->prev    = tcb;
    }
}

/* ==========================================================================
 * Scheduler — round-robin
 * ========================================================================== */

static tcb_t *scheduler() {
    if (ready_head == nullptr) return nullptr;
    if (current_task != nullptr) {
        tcb_t *next = current_task->next;
        if (next != nullptr) return next;
    }
    return ready_head;
}

/* ==========================================================================
 * Functions called from context_switch.S — must have C linkage so the
 * assembler's unmangled BL targets resolve correctly.
 * ========================================================================== */

extern "C" {

void save_context(uint32_t *psp) {
    if (current_task != nullptr) {
        current_task->sp = psp;
    }
}

tcb_t *get_next_task() {
    return scheduler();
}

uint32_t *load_context(tcb_t *next_task) {
    current_task = next_task;
    if (next_task) next_task->state = TASK_RUNNING;
    return next_task ? next_task->sp : nullptr;
}

} /* extern "C" */

/* ==========================================================================
 * Task creation
 * ========================================================================== */

tcb_t *os_task_create(const char *name, void (*entry)(void *), void *arg) {
    tcb_t *tcb = alloc_tcb();
    if (tcb == nullptr) {
        print("ERROR: No free TCB!\r\n");
        return nullptr;
    }

    int stack_idx    = tcb - tcb_pool;
    uint8_t *stack   = task_stacks[stack_idx];

    tcb->state      = TASK_READY;
    tcb->entry      = entry;
    tcb->arg        = arg;
    tcb->stack_base = stack;
    tcb->stack_size = TASK_STACK_SIZE * 4;
    tcb->wakeup_tick = 0;

    int i;
    for (i = 0; i < 11 && name[i] != '\0'; i++) tcb->name[i] = name[i];
    tcb->name[i] = '\0';

    /* Build initial stack frame — see kernel.h for layout diagram. */
    uint32_t *sp = reinterpret_cast<uint32_t *>(stack + tcb->stack_size);

    /* Exception frame (popped by CPU on BX LR) */
    *(--sp) = 0x01000000U;                      /* xPSR: Thumb bit */
    *(--sp) = reinterpret_cast<uint32_t>(entry);/* PC: entry point */
    *(--sp) = 0x00000000U;                      /* LR: crash if task returns */
    *(--sp) = 0x00000000U;                      /* r12 */
    *(--sp) = 0x00000000U;                      /* r3 */
    *(--sp) = 0x00000000U;                      /* r2 */
    *(--sp) = 0x00000000U;                      /* r1 */
    *(--sp) = reinterpret_cast<uint32_t>(arg);  /* r0: task argument */

    /* Callee-saved area (popped by PendSV ldmia) */
    *(--sp) = 0xFFFFFFFDU;  /* LR: EXC_RETURN (Thread+PSP) */
    *(--sp) = 0x00000000U;  /* r11 */
    *(--sp) = 0x00000000U;  /* r10 */
    *(--sp) = 0x00000000U;  /* r9  */
    *(--sp) = 0x00000000U;  /* r8  */
    *(--sp) = 0x00000000U;  /* r7  */
    *(--sp) = 0x00000000U;  /* r6  */
    *(--sp) = 0x00000000U;  /* r5  */
    *(--sp) = 0x00000000U;  /* r4  */

    tcb->sp = sp;
    ready_list_add(tcb);

    print("Task '");
    print(name);
    println("' created.");
    return tcb;
}

/* ==========================================================================
 * Kernel init / start
 * ========================================================================== */

void os_kernel_init() {
    for (int i = 0; i < MAX_TASKS; i++) {
        tcb_pool[i].state = TASK_DEAD;
        tcb_pool[i].sp    = nullptr;
        tcb_pool[i].next  = nullptr;
        tcb_pool[i].prev  = nullptr;
    }
    current_task = nullptr;
    ready_head   = nullptr;
    println("Kernel initialized.");
}

void os_kernel_start() {
    if (ready_head == nullptr) {
        println("ERROR: No tasks to run!");
        return;
    }

    println("Starting kernel...");

    tcb_t *first = scheduler();
    if (first == nullptr) {
        println("ERROR: Scheduler returned NULL!");
        return;
    }

    print("First task: '");
    print(first->name);
    println("'");

    current_task  = first;
    first->state  = TASK_RUNNING;

    __asm volatile("MSR PSP, %0" : : "r"(first->sp));

    SCB_SHPR(SCB_SHPR_PRI_14_PENDSV)  = 0xFF;  /* PendSV lowest priority */
    SCB_SHPR(SCB_SHPR_PRI_15_SYSTICK) = 0x40;  /* SysTick above PendSV  */

    __asm volatile("SVC #0");   /* SVC handler loads context, enables SysTick */
    while (true) { }
}

/* ==========================================================================
 * os_delay — busy-spin on the SysTick counter
 * ========================================================================== */

void os_delay(uint64_t ms) {
    uint64_t target = ticks + ms;
    while (ticks < target) { }
}
