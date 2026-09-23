#include <stddef.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/cm3/scb.h>
#include "core/system.h"
#include "core/uart.h"
#include "core/print.h"
#include "core/kernel.h"
#include "core/Mutex.hpp"

#define BOOTLOADER_SIZE (0x8000U)

#define LED_PORT    (GPIOA)
#define LED_PIN     (GPIO5)
#define UART_PORT   (GPIOA)
#define UART_RX_PIN (GPIO3)
#define UART_TX_PIN (GPIO2)

static void vector_setup() {
    SCB_VTOR = BOOTLOADER_SIZE;
}

static void gpio_setup() {
    rcc_periph_clock_enable(RCC_GPIOA);
    gpio_mode_setup(LED_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, LED_PIN);
    gpio_mode_setup(UART_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, UART_RX_PIN | UART_TX_PIN);
    gpio_set_af(UART_PORT, GPIO_AF7, UART_RX_PIN | UART_TX_PIN);
}

/* Single shared mutex protecting all UART output.
 *
 * Before the C++ port every critical section was three lines:
 *   mutex_lock(&uart_mutex);
 *   ...
 *   mutex_unlock(&uart_mutex);
 *
 * A missed unlock — due to an early return or future refactor — would
 * deadlock the device with no recovery path.  ScopedMutex ties the
 * release to scope lifetime: the destructor fires when the block closes,
 * even if we return early.  The generated code is identical to the
 * manual version; the safety guarantee is structural. */
static Mutex uart_mutex;

static void led_task(void * /*arg*/) {
    int count = 0;
    gpio_set(LED_PORT, LED_PIN);
    while (true) {
        {
            ScopedMutex lock(uart_mutex);
            println("Led on");
        }
        gpio_clear(LED_PORT, LED_PIN);
        os_delay(1000);
        {
            ScopedMutex lock(uart_mutex);
            println("Led off");
        }
        gpio_set(LED_PORT, LED_PIN);
        os_delay(1000);
        count++;
    }
}

static void print_task(void * /*arg*/) {
    int count = 0;
    while (true) {
        {
            ScopedMutex lock(uart_mutex);
            print("Hello, Count:");
            print_dec(count);
            print("\r\n");
        }
        os_delay(1000);
        count++;
    }
}

int main() {
    vector_setup();
    system_setup();
    gpio_setup();
    uart_setup();

    os_kernel_init();

    os_task_create("LED",   led_task,   nullptr);
    os_task_create("PRINT", print_task, nullptr);

    os_kernel_start();

    return 0;
}
