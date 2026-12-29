#include "core/system.h"
#include <libopencm3/cm3/scb.h>

volatile uint64_t ticks = 0; // Probelm wiht this is 64 bit increments is not atomic and it can be interrupted by the systick interrupt. 

static void rcc_setup(void) {
    // RCC setup - reset and control clock confiuration
    rcc_clock_setup_pll(&rcc_hsi_configs[RCC_CLOCK_3V3_84MHZ]);
}

static void systick_setup(void) {
    // systick is a 24-bit down counter that generates an interrupt when it reaches zero. 
    systick_set_frequency(SYSTICK_FREQ, CPU_FREQ); // 1000, 84MHZ -> 1ms period
    systick_counter_enable(); // Starts counting down immediately after this is run
}

void sys_tick_handler(void) {
    ticks++;

    /* Trigger PendSV to perform a context switch.
     * PendSV is lowest priority, so it runs after SysTick returns.
     * This makes the scheduler preemptive — every 1ms we switch tasks. */
    // Set bit 28 of the ICSR register this pends PendSV, it doesn't fire immediately but it queues and it only runs 
    // after the current handler runs and the pipeline checks fo exceptions. Lowest priority exception. 
    SCB_ICSR |= SCB_ICSR_PENDSVSET;
}

uint64_t system_get_ticks(void) {
    return ticks;
}

void system_setup(void) {
    rcc_setup();
    systick_setup();
}

void systick_start(void) {
    systick_interrupt_enable();
}

void system_delay(uint64_t ms) {
    uint64_t end_time = system_get_ticks() + ms;
    while (system_get_ticks() < end_time) {
        /* spin */
    }
}
