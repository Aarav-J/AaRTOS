#include "core/uart.h"
#include "core/RingBuffer.hpp"
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/usart.h>
#include <libopencm3/cm3/nvic.h>

#define BAUD_RATE        (115200)
#define RING_BUFFER_SIZE (64)   /* must be a power of 2 */

/* RingBuffer<N> owns its own storage — no separate data_buffer[] or
 * ring_buffer_setup() call needed. */
static RingBuffer<RING_BUFFER_SIZE> s_rx_buf;

/* ISR must have C linkage so the vector table entry resolves correctly. */
extern "C" void usart2_isr() {
    const bool overrun  = usart_get_flag(USART2, USART_FLAG_ORE);
    const bool received = usart_get_flag(USART2, USART_FLAG_RXNE);

    if (received || overrun) {
        s_rx_buf.write(static_cast<uint8_t>(usart_recv(USART2)));
    }
}

static void uart_print_banner() {
    static const char banner[] =
        "\r\n"
        "\r\n"
        "  __ _   __ _   ____  _____   ___   ____ \r\n"
        " / _` | / _` | |  _ \\|_   _| / _ \\ / ___|\r\n"
        "| (_| || (_| || |_) |  | |  | (_) |\\__ \\ \r\n"
        " \\__,_| \\__,_||_|__/   |_|   \\___/ |____/\r\n"
        "\r\n"
        "     Real-Time OS  |  USART2  |  115200 8N1\r\n"
        "\r\n";
    uart_write(reinterpret_cast<uint8_t *>(const_cast<char *>(banner)),
               sizeof(banner) - 1);
}

void uart_setup() {
    rcc_periph_clock_enable(RCC_USART2);
    usart_set_flow_control(USART2, USART_FLOWCONTROL_NONE);
    usart_set_databits(USART2, 8);
    usart_set_baudrate(USART2, BAUD_RATE);
    usart_set_parity(USART2, 0);
    usart_set_stopbits(USART2, USART_STOPBITS_1);
    usart_set_mode(USART2, USART_MODE_TX_RX);
    usart_enable_rx_interrupt(USART2);
    nvic_enable_irq(NVIC_USART2_IRQ);
    usart_enable(USART2);
    uart_print_banner();
}

void uart_write(uint8_t *data, const uint32_t length) {
    for (uint32_t i = 0; i < length; i++) {
        usart_send_blocking(USART2, static_cast<uint16_t>(data[i]));
    }
}

void uart_write_byte(uint8_t byte) {
    usart_send_blocking(USART2, static_cast<uint16_t>(byte));
}

uint32_t uart_read(uint8_t *data, const uint32_t length) {
    if (length == 0) return 0;
    for (uint32_t i = 0; i < length; i++) {
        if (!s_rx_buf.read(data[i])) return i;
    }
    return length;
}

uint8_t uart_read_byte() {
    uint8_t byte = 0;
    s_rx_buf.read(byte);
    return byte;
}

bool uart_data_available() {
    return !s_rx_buf.empty();
}
