#include <stddef.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/cm3/scb.h>
#include "core/system.h"
#include "core/uart.h"
#include "core/print.h"
#include "core/kernel.h"


#define BOOTLOADER_SIZE (0x8000U)

#define LED_PORT (GPIOA)
#define LED_PIN  (GPIO5)
#define UART_PORT    (GPIOA)
#define UART_RX_PIN  (GPIO3)
#define UART_TX_PIN  (GPIO2)

static void vector_setup(void) {
    SCB_VTOR = BOOTLOADER_SIZE;
}

static void gpio_setup(void) {
    rcc_periph_clock_enable(RCC_GPIOA);
    gpio_mode_setup(LED_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, LED_PIN);
    gpio_mode_setup(UART_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, UART_RX_PIN | UART_TX_PIN);
    gpio_set_af(UART_PORT, GPIO_AF7, UART_RX_PIN | UART_TX_PIN);
}

static mutex_t uart_mutex = MUTEX_INIT;
static sem_t semaphore_test;
static volatile uint32_t semaphore_consumer_count;
static volatile int semaphore_test_error;

enum {
    TEST_ERR_CONSUMER_CREATE = -100,
    TEST_ERR_PRODUCER_CREATE = -101,
    TEST_ERR_KERNEL_RETURNED = -102
};

static void semaphore_test_fail(int error) __attribute__((noreturn));

static void semaphore_test_fail(int error) {
    semaphore_test_error = error;
    __asm volatile("cpsid i" ::: "memory");
    while (1) {
        __asm volatile("nop");
    }
}

static void led_task(void *arg) {
    (void)arg;
    int count = 0;
    gpio_set(LED_PORT, LED_PIN);
    while (1) {
        mutex_lock(&uart_mutex);
        println("Led on");
        mutex_unlock(&uart_mutex);
        gpio_clear(LED_PORT, LED_PIN);
        os_delay(250);
        mutex_lock(&uart_mutex);
        println("Led of");
        mutex_unlock(&uart_mutex);
        gpio_set(LED_PORT, LED_PIN);
        os_delay(250);
        count++;
    }
}

static void print_task(void *arg) {
    (void)arg;
    int count = 0;
    while (1) {
        mutex_lock(&uart_mutex);
        print("Hello, Count:");
        print_dec(count);
        print("\r\n");
        mutex_unlock(&uart_mutex);
        os_delay(1000);
        count++;
    }
}

static void semaphore_consumer(void *arg) {
    (void)arg;
    while (1) {
        int ret = semaphore_take(&semaphore_test);
        if (ret != SEM_OK) {
            semaphore_test_fail(ret);
        }
        semaphore_consumer_count++;
        gpio_toggle(LED_PORT, LED_PIN);
    }
}

static void semaphore_producer(void *arg) {
    (void)arg;
    while (1) {
        os_delay(500);
        int ret = semaphore_give(&semaphore_test);
        if (ret != SEM_OK) {
            semaphore_test_fail(ret);
        }
    }
}

int main(void) {
    vector_setup();
    system_setup();
    gpio_setup();
    uart_setup();

    os_kernel_init();

    int ret = semaphore_init(&semaphore_test, 0, 1);
    if (ret != SEM_OK) {
        semaphore_test_fail(ret);
    }
    gpio_clear(LED_PORT, LED_PIN);
    // os_task_create("LED", led_task, (void*)0, 1);
    // os_task_create("PRINT", print_task, (void*)0, 2);
    if (os_task_create("CONSUMER", semaphore_consumer, NULL, 1) == NULL) {
        semaphore_test_fail(TEST_ERR_CONSUMER_CREATE);
    }
    if (os_task_create("PRODUCER", semaphore_producer, NULL, 2) == NULL) {
        semaphore_test_fail(TEST_ERR_PRODUCER_CREATE);
    }
    os_kernel_start();
    semaphore_test_fail(TEST_ERR_KERNEL_RETURNED);
}
