#include <stddef.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/cm3/scb.h>
#include "core/system.h"
#include "core/uart.h"
#include "core/print.h"
#include "core/kernel.h"
#include "core/mutex.h"
#include "core/semaphore.h"
#include "core/queue.h"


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
static volatile int queue_test_error;
// static volatile uint32_t queue_test_step;
static volatile int queue_test_actual;
static volatile int queue_test_expected;
// static volatile bool queue_test_passed;
static volatile uint32_t queue_sent_count;
static volatile uint32_t queue_received_count;
static volatile uint32_t queue_full_retries;
static volatile uint32_t queue_empty_retries;
static volatile uint32_t queue_expected_sequence;


enum {
    TEST_ERR_CONSUMER_CREATE = -100,
    TEST_ERR_PRODUCER_CREATE = -101,
    TEST_ERR_KERNEL_RETURNED = -102,
    // TEST_ERR_QUEUE_CREATE = -103,
    TEST_ERR_QUEUE_STATUS = -104,
    TEST_ERR_QUEUE_MESSAGE = -105
};

typedef struct {
    uint32_t sequence;
    uint32_t value;
} test_message_t;

static queue_t test_queue;
static test_message_t queue_storage[2];
static volatile test_message_t queue_test_received;

static void semaphore_test_fail(int error) {
    semaphore_test_error = error;
    __asm volatile("cpsid i" ::: "memory");
    while (1) {
        __asm volatile("nop");
    }
}

static void queue_test_fail(int error) {
    queue_test_error = error;
    __asm volatile("cpsid i" ::: "memory");
    while(1) {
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

static void queue_test_check_status(int actual, int expected) {
    queue_test_actual = actual;
    queue_test_expected = expected;
    if (actual != expected) {
        queue_test_fail(TEST_ERR_QUEUE_STATUS);
    }
}

static void queue_test_check_message(const test_message_t *actual,
                                     const test_message_t *expected) {
    queue_test_received = *actual;
    if (actual->sequence != expected->sequence || actual->value != expected->value) {
        queue_test_fail(TEST_ERR_QUEUE_MESSAGE);
    }
}

/*
static void queue_validation_task(void *arg) {
    (void)arg;
    const test_message_t a = { .sequence = 1, .value = 100 };
    const test_message_t b = { .sequence = 2, .value = 200 };
    const test_message_t c = { .sequence = 3, .value = 300 };
    test_message_t received = {0};

    queue_test_step = 1;
    queue_test_check_status(queue_try_receive(&test_queue, &received), QUEUE_ERR_EMPTY);

    queue_test_step = 2;
    queue_test_check_status(queue_try_send(&test_queue, &a), QUEUE_OK);

    queue_test_step = 3;
    queue_test_check_status(queue_try_send(&test_queue, &b), QUEUE_OK);

    queue_test_step = 4;
    queue_test_check_status(queue_try_send(&test_queue, &c), QUEUE_ERR_FULL);

    queue_test_step = 5;
    queue_test_check_status(queue_try_receive(&test_queue, &received), QUEUE_OK);
    queue_test_check_message(&received, &a);

    queue_test_step = 6;
    queue_test_check_status(queue_try_send(&test_queue, &c), QUEUE_OK);

    queue_test_step = 7;
    queue_test_check_status(queue_try_receive(&test_queue, &received), QUEUE_OK);
    queue_test_check_message(&received, &b);

    queue_test_step = 8;
    queue_test_check_status(queue_try_receive(&test_queue, &received), QUEUE_OK);
    queue_test_check_message(&received, &c);

    queue_test_step = 9;
    queue_test_check_status(queue_try_receive(&test_queue, &received), QUEUE_ERR_EMPTY);

    queue_test_passed = true;
    println("Queue validation passed.");
    while (1) {
        gpio_toggle(LED_PORT, LED_PIN);
        os_delay(500);
    }
}

*/

static void queue_print_storage(void) {
    test_message_t snapshot[2];
    uint32_t primask;
    __asm volatile(
        "mrs %0, primask\n"
        "cpsid i"
        : "=r" (primask)
        :
        : "memory"
    );
    snapshot[0] = queue_storage[0];
    snapshot[1] = queue_storage[1];
    __asm volatile("msr primask, %0" : : "r" (primask) : "memory");

    print("[");
    for (unsigned int i = 0; i < 2; i++) {
        if (i != 0) {
            print(", ");
        }
        print("{sequence=");
        print_hex(snapshot[i].sequence);
        print(", value=");
        print_hex(snapshot[i].value);
        print("}");
    }
    print("]\r\n");
}

static void queue_producer(void *arg) {
    (void)arg;
    uint32_t sequence = 1;
    while (1) {
        test_message_t message = {
            .sequence = sequence,
            .value = sequence * 100U
        };
        int result = queue_try_send(&test_queue, &message);
        if (result == QUEUE_OK) {
            queue_sent_count++;
            sequence++;
        } else if (result == QUEUE_ERR_FULL) {
            queue_full_retries++;
        } else {
            queue_test_actual = result;
            queue_test_expected = QUEUE_OK;
            queue_test_fail(TEST_ERR_QUEUE_STATUS);
        }
        os_delay(100);
    }
}

static void queue_consumer(void *arg) {
    (void)arg;
    uint32_t expected_sequence = 1;
    while (1) {
        test_message_t received = {0};
        queue_expected_sequence = expected_sequence;
        int result = queue_try_receive(&test_queue, &received);
        if (result == QUEUE_OK) {
            test_message_t expected = {
                .sequence = expected_sequence,
                .value = expected_sequence * 100U
            };
            queue_test_check_message(&received, &expected);
            queue_print_storage();
            expected_sequence++;
            queue_received_count++;
            gpio_toggle(LED_PORT, LED_PIN);
        } else if (result == QUEUE_ERR_EMPTY) {
            queue_empty_retries++;
        } else {
            queue_test_actual = result;
            queue_test_expected = QUEUE_OK;
            queue_test_fail(TEST_ERR_QUEUE_STATUS);
        }
        os_delay(250);
    }
}

int main(void) {
    vector_setup();
    system_setup();
    gpio_setup();
    uart_setup();

    os_kernel_init();
    int result = queue_init(&test_queue, queue_storage, sizeof(queue_storage),
                            2, sizeof(test_message_t));
    queue_test_check_status(result, QUEUE_OK);
    // int ret = semaphore_init(&semaphore_test, 0, 1);
    // if (ret != SEM_OK) {
    //     semaphore_test_fail(ret);
    // }
    gpio_clear(LED_PORT, LED_PIN);
    // os_task_create("LED", led_task, (void*)0, 1);
    // os_task_create("PRINT", print_task, (void*)0, 2);
    // if (os_task_create("CONSUMER", semaphore_consumer, NULL, 1) == NULL) {
    //     semaphore_test_fail(TEST_ERR_CONSUMER_CREATE);
    // }
    // if (os_task_create("PRODUCER", semaphore_producer, NULL, 2) == NULL) {
    //     semaphore_test_fail(TEST_ERR_PRODUCER_CREATE);
    // }


    if (os_task_create("QUEUE_RX", queue_consumer, NULL, 1) == NULL) {
        queue_test_fail(TEST_ERR_CONSUMER_CREATE);
    }
    if (os_task_create("QUEUE_TX", queue_producer, NULL, 2) == NULL) {
        queue_test_fail(TEST_ERR_PRODUCER_CREATE);
    }
    println("Queue producer/consumer demo ready.");
    os_kernel_start();
    queue_test_fail(TEST_ERR_KERNEL_RETURNED);
}
