# STM32F4 RTOS

A small RTOS written in C and ARM assembly, using libopencm3. The application runs at 84 MHz with a 1 ms tick.

## Status

Implemented:
- Priority-based preemptive scheduling, with round-robin scheduling between equal-priority tasks.
- Static task allocation and blocking `os_delay()`.
- Idle task.
- Non-recursive blocking mutexes with priority inheritance.
- Counting semaphores.
- Fixed-size message queues with blocking and nonblocking send/receive.
- Context switching with conditional floating-point register preservation.
- UART output and interrupt-driven UART RX.

Next:
- GPIO/EXTI and timer interrupt examples.
- ISR-safe task notification APIs.
- DMA transfers and completion handling.
- More hardware validation, especially blocking queues, priority inheritance, and floating-point context switching.

The semaphore handoff and nonblocking queue demos have been run on hardware. The rest still needs broader testing; implemented does not mean fully validated.

## Build and flash

Requires `arm-none-eabi-gcc`, Make, Python for bootloader padding, and ST-LINK tools. Initialize the libopencm3 submodule if needed:

```sh
git submodule update --init --recursive
```

From the repository root:

```sh
make -C bootloader
make -C app
st-flash --reset write app/firmware.bin 0x08000000
```

`firmware.bin` includes the 32 KB bootloader followed by the application at `0x08008000`. Flash the combined binary at `0x08000000`.

If you rebuild the bootloader after building the app, remove `app/src/bootloader.o` before rebuilding the app so the embedded binary is refreshed.

UART uses PA2 (TX), PA3 (RX), 115200 baud, 8N1. For example, on macOS:

```sh
screen /dev/cu.usbmodem1403 115200
```

Use your board's actual serial-device path. Press reset after connecting to see startup output. Exit screen with Ctrl+A, then `\`, then Y.

## API usage

Use the feature header you need:

```c
#include "core/kernel.h"
#include "core/mutex.h"
#include "core/semaphore.h"
#include "core/queue.h"
```

Create tasks and initialize shared objects before `os_kernel_start()`. Task functions must never return. Call blocking APIs only from tasks, with interrupts enabled—not from an ISR or inside a critical section.

The examples below use this local failure handler; it is not a kernel API:

```c
static void halt(void)
{
    __asm volatile("cpsid i" ::: "memory");
    for (;;) {
        __asm volatile("nop");
    }
}
```

### Tasks and delay

```c
static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        os_delay(500);
    }
}
```

After hardware and UART setup, start the kernel:

```c
os_kernel_init();

if (os_task_create("WORKER", worker, NULL, 1) == NULL) {
    halt();
}

os_kernel_start();
halt();
```

- Lower priority numbers run first. Use `0–254` for application tasks; reserve `255` for idle.
- Each task gets a 1 KB stack. There are 8 slots total; leave one for the automatically created idle task.
- `os_task_create()` returns a task pointer, or `NULL` if no slot is available. Supply a valid name and entry function. An argument pointer must remain valid while the task uses it.
- `os_delay(ms)` blocks the caller for a tick-based delay. `os_delay(0)` returns immediately. Wakeup timing is tick-quantized; execution can be delayed by higher-priority tasks.
- Initialize once before creating tasks. Startup normally does not return; it can return if startup fails.

### Mutexes

```c
static mutex_t resource_lock = MUTEX_INIT;
```

From a task:

```c
mutex_lock(&resource_lock);
/* Access the shared resource. */
mutex_unlock(&resource_lock);
```

Only the owner may unlock. Locking the same mutex twice from one task is unsupported. Invalid use stops at a kernel assertion; these functions do not return error codes.

Use a consistent lock order when taking multiple mutexes. Priority inheritance does not prevent deadlock.

### Semaphores

Initialize before use:

```c
static sem_t work_ready;

if (semaphore_init(&work_ready, 0, 3) != SEM_OK) {
    halt();
}
```

The arguments are the initial count and maximum count. A maximum of 1 gives a binary semaphore.

In a consumer task:

```c
int result = semaphore_take(&work_ready);
if (result != SEM_OK) {
    halt();
}
```

In a producer task:

```c
int result = semaphore_give(&work_ready);
if (result != SEM_OK) {
    halt();
}
```

Take waits when no permits are available. Give grants one waiter a permit, or increments the count when nobody is waiting. There is no ownership requirement. Give at maximum count returns `SEM_ERR_FULL`.

| Result | Meaning |
|---|---|
| `SEM_OK` | Success |
| `SEM_ERR_NULL` | Null semaphore pointer |
| `SEM_ERR_CONFIG` | Invalid count configuration |
| `SEM_ERR_CONTEXT` | Unsupported calling context |
| `SEM_ERR_STATE` | Inconsistent task or wait-list state |
| `SEM_ERR_FULL` | Count already at maximum |

### Message queues

Each queue stores one fixed-size message type. Structs are supported:

```c
typedef struct {
    uint32_t sequence;
    uint32_t value;
} message_t;

static queue_t messages;
static message_t storage[4];
```

Initialize before use:

```c
int result = queue_init(&messages, storage, sizeof(storage),
                        4, sizeof(message_t));
if (result != QUEUE_OK) {
    halt();
}
```

Arguments: queue, backing storage, storage size in bytes, message capacity, and bytes per message. Keep the storage alive for the queue's lifetime. Do not reinitialize an object while tasks are using it.

Blocking send, from a task:

```c
message_t outgoing = { .sequence = 1, .value = 100 };
int result = queue_send(&messages, &outgoing);
if (result != QUEUE_OK) {
    halt();
}
```

Blocking receive, from a task:

```c
message_t incoming;
int result = queue_receive(&messages, &incoming);
if (result != QUEUE_OK) {
    halt();
}
```

For an immediate attempt, use the try APIs:

```c
int result = queue_try_send(&messages, &outgoing);
if (result == QUEUE_ERR_FULL) {
    /* Retry later or drop the message, depending on the application. */
} else if (result != QUEUE_OK) {
    halt();
}
```

`queue_try_receive()` similarly returns `QUEUE_ERR_EMPTY` without waiting. Blocking send waits for space; blocking receive waits for data. Neither has a timeout.

Messages are copied. Keep a send source valid and unchanged until send returns, and a receive destination valid until receive returns. Both buffers must hold at least one complete message and must not overlap queue storage. Pointer fields copy addresses, not the pointed-to data.

All four send/receive functions are currently task-only, including the try versions. Queues and semaphores wake the highest-effective-priority waiter, with FIFO order for ties. A queue wakeup does not reserve a slot or message.

| Result | Meaning |
|---|---|
| `QUEUE_OK` | Success |
| `QUEUE_ERR_NULL` | Null queue or buffer pointer |
| `QUEUE_ERR_CONFIG` | Invalid size or configuration |
| `QUEUE_ERR_STORAGE` | Backing storage is too small |
| `QUEUE_ERR_FULL` | Try-send cannot proceed |
| `QUEUE_ERR_EMPTY` | Try-receive cannot proceed |
| `QUEUE_ERR_CONTEXT` | Unsupported calling context |
| `QUEUE_ERR_STATE` | Inconsistent queue or wait-list state |

### Serial output

Include `core/print.h` and call `uart_setup()` after configuring the UART pins and system clock.

```c
print("value=");
print_hex(100);
println("");
```

`print()` does not append a newline; `println()` appends CRLF. `print_dec()` accepts a signed 32-bit value; `print_hex()` accepts an unsigned 32-bit value. Serialize access with a mutex if multiple tasks print. Do not print inside critical sections or ISRs.

## Current demo

`app/src/firmware.c` runs a two-task nonblocking queue demo:
- Producer tries to send every 100 ms.
- Consumer tries to receive every 250 ms and checks the sequence and payload.
- UART prints both backing-storage slots after each successful receive.
- PA5 toggles on each successful receive.

Consumed slots are not erased, so the storage dump can include old messages. This demo does not test blocking queue calls.

## Files

- `app/src/firmware.c`: hardware setup and demos.
- `shared/src/core/kernel.c`: task management, scheduling, idle, and sleep.
- `shared/src/core/context_switch.S`: PendSV and SVC handlers.
- `shared/src/core/mutex.c`: mutexes and priority inheritance.
- `shared/src/core/semaphore.c`: counting semaphores.
- `shared/src/core/queue.c`: message queues.
- `shared/src/core/system.c`: clocks and SysTick.
- `shared/src/core/uart.c`, `print.c`, `ring-buffer.c`: serial support.
- `shared/inc/core/`: public headers; `kernel-internal.h` is for kernel modules, not application code.
- `bootloader/`: bootloader and padding script.
- `libopencm3/`: peripheral library submodule.

There are no timeout, cancellation, task deletion, queue deletion, or ISR-safe synchronization APIs yet. Stack-overflow detection is not implemented.
