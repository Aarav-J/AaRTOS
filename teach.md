 π# Understanding Your RTOS — From the Ground Up

> A walkthrough of what an RTOS is, how the ARM Cortex-M makes it possible, how all the code fits together, and what was hard about it.

---

## Table of Contents

1. [What is an RTOS, actually?](#1-what-is-an-rtos-actually)
2. [Why the ARM Cortex-M is special](#2-why-the-arm-cortex-m-is-special)
3. [The two stacks: MSP vs PSP](#3-the-two-stacks-msp-vs-psp)
4. [The three exceptions that make the RTOS work](#4-the-three-exceptions-that-make-the-rtos-work)
5. [Context switching — the heart of the RTOS](#5-context-switching--the-heart-of-the-rtos)
6. [Task creation — faking an initial state](#6-task-creation--faking-an-initial-state)
7. [The scheduler — how the next task is chosen](#7-the-scheduler--how-the-next-task-is-chosen)
8. [Everything working together — trace a full second](#8-everything-working-together--trace-a-full-second)
9. [The bug we fixed — startup race](#9-the-bug-we-fixed--startup-race)
10. [What was hardest](#10-what-was-hardest)
11. [If you want to go further](#11-if-you-want-to-go-further)
12. [Glossary](#12-glossary)

---

## 1. What is an RTOS, actually?

A normal microcontroller program runs in a single infinite loop:

```c
void main(void) {
    setup();
    while (1) {
        check_sensor();
        update_display();
        handle_serial();
    }
}
```

This is called a **super-loop**. It works fine for simple things, but problems appear when you want to do multiple things at different speeds:

| Task | Desired rate | Problem |
|------|-------------|---------|
| Read IMU | 1000 Hz | Must be very responsive |
| Update display | 60 Hz | Can't be blocked by slow sensor reads |
| Send telemetry | 10 Hz | Low priority, don't care if it's late |
| Handle user button | On press | Must respond instantly even while sending telemetry |

In a super-loop, if `send_telemetry()` takes 200ms, your button press goes unnoticed for 200ms. That's unacceptable.

**An RTOS solves this by giving each "task" its own virtual CPU.** Every task gets:

- Its **own stack** (its own scratch space to store local variables and function calls)
- A **turn on the CPU** (the scheduler decides who runs and for how long)
- The **illusion that it's the only thing running** (the RTOS saves and restores all registers so each task has no idea it got interrupted)

The tasks don't know about each other. The RTOS transparently swaps them on and off the real CPU, 1000 times per second.

---

## 2. Why the ARM Cortex-M is special

You cannot write an RTOS like this on every microcontroller. The ARM Cortex-M (specifically M3, M4, M7) has hardware features that make it possible:

### 2a. Two stack pointers

Most CPUs have one stack pointer (SP). The Cortex-M has **two**:

- **MSP (Main Stack Pointer)** — used by the kernel/interrupt handlers
- **PSP (Process Stack Pointer)** — used by tasks (user code)

This means: when a SysTick interrupt fires, the kernel code uses MSP and does **not** touch the task's PSP at all. The task's stack is preserved automatically because the CPU switches to MSP for handler mode.

Without two stack pointers, the kernel would have to manually swap stack pointers on every entry/exit. The Cortex-M gives you this for free.

### 2b. Hardware exception frame push

When an exception fires on Cortex-M (SysTick, PendSV, any interrupt), the CPU **automatically** pushes 8 registers onto the current stack:

```om
r0, r1, r2, r3, r12, LR, PC, xPSR
```

This is called the **exception frame**. When you do `bx lr` to return from the exception, the CPU **automatically** pops these 8 registers back.

This is huge. Without it, every context switch would require 8 extra push/pop instructions in assembly. The Cortex-M gives you this for free in silicon.

### 2c. PendSV as the lowest-priority exception

PendSV (Pendable Service) is an interrupt you can trigger by writing a bit in a register. It runs at the **lowest configurable priority**.

Why does this matter? Because if you triggered the context switch inside SysTick (the timer tick), and another interrupt fires right after SysTick returns, you want the context switch to wait until that interrupt is done. PendSV being lowest priority means it waits for everything else to finish.

### 2d. EXC_RETURN mechanism

When you return from an exception on Cortex-M, the CPU looks at the `LR` register (which the hardware set on exception entry) to decide:

- Return to Thread mode or Handler mode
- Use MSP or PSP after return




---

## 3. The two stacks: MSP vs PSP

This is one of the most confusing parts, so let's be concrete.

**Each task has its own 1 KB stack** (defined as `TASK_STACK_SIZE * 4 = 1024 bytes` in `kernel.c`):

```c
static uint8_t task_stacks[MAX_TASKS][TASK_STACK_SIZE * 4];
```

When the CPU is running a task, **PSP points into that task's stack**. When an interrupt fires, the CPU switches to MSP automatically (hardware behavior). The ISR runs on MSP, which is the main stack (usually a few hundred bytes at the end of RAM).

**Visual:**

```
RAM layout:
0x20000000  ┌──────────────────────┐
            │   Task 0 stack       │  ← PSP when task 0 runs
            │   (1 KB)             │
            ├──────────────────────┤
            │   Task 1 stack       │  ← PSP when task 1 runs
            │   (1 KB)             │
            ├──────────────────────┤
            │   Task 2 stack       │  ← PSP when task 2 runs
            │   (1 KB)             │
            ├──────────────────────┤
            │   Task 3 stack       │
            │   ...                │
            ├──────────────────────┤
            │   BSS + data         │
            ├──────────────────────┤
            │   Main stack (MSP)   │  ← always the kernel's stack
            └──────────────────────┘
0x20018000
```

When the kernel is in `os_kernel_start()` printing "First task: LED", it's running on MSP. The tasks' stacks are just memory sitting there, untouched. When SVC fires and we do `msr psp, r0`, we tell the CPU which stack the first task should use. Then the `bx lr` with `0xFFFFFFFD` in LR tells the CPU to switch to PSP mode.

---

## 4. The three exceptions that make the RTOS work

The RTOS uses exactly three ARM Cortex-M exceptions:

### 4a. SysTick (exception #15)

**Purpose:** The heartbeat. Fires every 1ms.

**Setup in `system.c`:**
```c
systick_set_frequency(1000, 84000000);  // 1 ms timer
systick_counter_enable();
```

**Handler:**
```c
void sys_tick_handler(void) {
    ticks++;                          // Increment global tick counter
    SCB_ICSR |= SCB_ICSR_PENDSVSET;   // Ask PendSV to run (it's lower priority)
}
```

That's it. SysTick **never does the context switch itself**. It just says "hey PendSV, there's been another tick, you should probably switch tasks now." It sets a bit in a register called the ICSR (Interrupt Control and State Register). This is called **"pending" PendSV**.

### 4b. PendSV (exception #14)

**Purpose:** The actual context switch. Runs after SysTick returns (and after any other interrupt that was pending).

**Priority:** Lowest (`0xFF` = 255, the lowest you can set).

**The complete handler in assembly:**
```asm
pend_sv_handler:
    mrs r0, psp              ; r0 = PSP (current task's stack pointer)
    stmdb r0!, {r4-r11, lr}  ; Push 9 registers onto the task's stack

    bl save_context           ; Store PSP into current_task->sp
    bl get_next_task          ; Ask scheduler: who runs next?
    cbz r0, .Lrestore         ; If NULL, just restore the old one

    bl load_context           ; Set current_task to new task, return its sp
    ldmia r0!, {r4-r11, lr}  ; Pop 9 registers from new task's stack
    msr psp, r0               ; PSP = new task's stack

.Lrestore:
    bx lr                     ; Exception return — CPU pops remaining 8 regs
```

The `bx lr` at the end is the magic. The CPU sees `LR = 0xFFFFFFFD` (which was pushed/popped as part of the 9-register save/restore), and it knows:

- Return to Thread mode
- Use PSP
- Automatically pop r0-r3, r12, LR, PC, xPSR from PSP

The CPU then resumes executing from wherever PC points — which is wherever the new task was when it was last preempted.

### 4c. SVC (Supervisor Call — exception #11)

**Purpose:** Start the first task. Used exactly once, at boot.

**The handler:**
```asm
sv_call_handler:
    bl systick_start          ; NOW enable SysTick (safe inside SVC)

    ldr r0, =current_task     ; Get current_task pointer
    ldr r0, [r0]              ; Dereference to get TCB pointer
    ldr r0, [r0, #0]          ; First field = sp

    ldmia r0!, {r4-r11, lr}  ; Pop the callee-saved area
    msr psp, r0               ; PSP = past those 9 registers
    msr control, r1           ; Set bit to use PSP in thread mode
    bx lr                     ; Exception return → first task runs
```

Why SVC instead of just a function call? Because only SVC can set the CONTROL register to switch from MSP to PSP. Regular C code runs on MSP. To give each task its own stack, you need to be in an exception handler to change that.

---

## 5. Context switching — the heart of the RTOS

Let's trace exactly what happens when the CPU switches from Task A to Task B. This is the single most important sequence to understand.

### Before the switch

```
Task A is running. The CPU is in Thread mode, using PSP.
PSP points somewhere into Task A's 1 KB stack.

Registers contain Task A's local variables:
  r0 = 0x00000005  (count)
  r1 = 0x20000100  (some pointer)
  r2 = ...
  ... (all registers contain Task A's data)
```

### Step 1: SysTick fires

The SysTick timer has been counting down from 84,000 (at 84 MHz, that's 1ms). It reaches 0 and fires an exception.

The CPU **automatically** does:
1. Switches to MSP (kernel stack)
2. Pushes 8 registers onto PSP (Task A's stack): `r0, r1, r2, r3, r12, LR, PC, xPSR`
3. Sets LR to `0xFFFFFFF9` (return to Thread mode, using MSP... wait, that's not right for PendSV)

Actually, when SysTick fires, the exception frame is pushed onto PSP (because we're in Thread mode using PSP), and LR gets `0xFFFFFFF9` (Thread mode using PSP). Then `sys_tick_handler` runs on MSP.

### Step 2: SysTick handler runs (on MSP)

```c
void sys_tick_handler(void) {
    ticks++;                          // ticks = ticks + 1
    SCB_ICSR |= SCB_ICSR_PENDSVSET;   // Set PendSV pending bit
}
```

The SysTick handler returns. Now PendSV is pending. But it's the lowest-priority exception, so the CPU checks if there are other pending interrupts. If there are, PendSV waits.

### Step 3: PendSV fires (still on MSP)

The CPU enters PendSV handler. LR is now `0xFFFFFFF1` (return from Handler mode using MSP, because we're coming from another handler).

### Step 4: Save Task A's context

```asm
mrs r0, psp        ; r0 = Task A's PSP (points to exception frame on Task A's stack)
```

So r0 points to where the hardware pushed the 8 registers (r0-r3, r12, LR, PC, xPSR). The actual hardware frame starts here. Now we push the rest:

```asm
stmdb r0!, {r4-r11, lr}
```

`stmdb` means "Store Multiple, Decrement Before". It pushes r4, r5, r6, r7, r8, r9, r10, r11, and LR (the EXC_RETURN value) onto the stack, and decrements r0 to point to the new top.

After this, Task A's stack looks like:

```
High address (start of stack)
┌──────────────────────────┐
│ xPSR = 0x01000000        │  ← hardware-pushed
│ PC  = address in Task A  │  ← exception frame
│ LR  = some Task A addr   │     (8 words)
│ r12 = ...                │
│ r3  = ...                │
│ r2  = ...                │
│ r1  = ...                │
│ r0  = ...                │  ← PSP pointed here originally
├──────────────────────────┤
│ LR  = 0xFFFFFFF9         │  ← callee-saved
│ r11 = ...                │     (pushed by stmdb)
│ r10 = ...                │
│ r9  = ...                │
│ r8  = ...                │
│ r7  = ...                │
│ r6  = ...                │
│ r5  = ...                │
│ r4  = ...                │  ← r0 (PSP) now points here
Low address                 │
└──────────────────────────┘
```

### Step 5: Save PSP to TCB

```c
void save_context(uint32_t *psp) {
    current_task->sp = psp;   // Save the stack pointer into Task A's TCB
}
```

Now `current_task->sp` contains the address of where r4 was just stored. The TCB remembers: "To restore Task A, start popping from this address."

### Step 6: Pick the next task

```c
tcb_t *get_next_task(void) {
    return scheduler();
}
```

The scheduler looks at `current_task->next` (which is Task B, since the ready list is circular) and returns Task B's TCB.

### Step 7: Load Task B's context

```c
uint32_t *load_context(tcb_t *next_task) {
    current_task = next_task;           // Now "current" is Task B
    next_task->state = TASK_RUNNING;
    return next_task->sp;               // Return Task B's saved PSP
}
```

r0 now contains the PSP value that was saved in Task B's TCB — which points to Task B's r4 on its stack.

### Step 8: Restore Task B's registers

```asm
ldmia r0!, {r4-r11, lr}   ; Pop r4-r11 + EXC_RETURN from Task B's stack
msr psp, r0                ; PSP = point past callee-saved area (at exception frame)
```

Now r4-r11 and LR (EXC_RETURN = 0xFFFFFFFD for a task) are restored to Task B's values. PSP points to where the hardware exception frame starts.

### Step 9: Return to Task B

```asm
bx lr
```

LR contains `0xFFFFFFFD` (popped from Task B's stack). The CPU sees this and knows:

- Return to Thread mode
- Use PSP
- **Automatically pop r0-r3, r12, LR, PC, xPSR from PSP**

The PC popped from PSP is Task B's instruction pointer — wherever Task B was when it was last preempted. Task B resumes running, completely unaware it was gone.

**Total registers saved/restored per context switch: 17 (8 hardware + 9 software)**
**Total time: ~1-2 microseconds at 84 MHz.**

---

## 6. Task creation — faking an initial state

When you create a task, it has never run. But when PendSV switches to it, PendSV expects to **restore** registers that were **saved** earlier. So you have to fake it.

You push registers onto the stack as if the task had just been preempted, and save the PSP in the TCB. When PendSV loads this task for the first time, it pops the fake frames and the CPU starts executing the task's entry function.

Here's the stack that `os_task_create` builds for each new task:

```c
// Start at the TOP of the stack (highest address)
uint32_t *sp = (uint32_t *)(stack + tcb->stack_size);

// Exception frame (popped by CPU on bx lr — the last thing that happens)
*(--sp) = 0x01000000;            // xPSR (bit 24 = Thumb state, must be 1)
*(--sp) = (uint32_t)entry;       // PC = where to start executing
*(--sp) = 0x00000000;            // LR = 0 (crash if task returns)
*(--sp) = 0x00000000;            // r12
*(--sp) = 0x00000000;            // r3
*(--sp) = 0x00000000;            // r2
*(--sp) = 0x00000000;            // r1
*(--sp) = (uint32_t)arg;         // r0 = the argument to the task function

// Callee-saved area (popped by PendSV's ldmia — the first thing that happens)
*(--sp) = 0xFFFFFFFD;            // LR = EXC_RETURN (Thread+PSP, the magic value)
*(--sp) = 0x00000000;            // r11
*(--sp) = 0x00000000;            // r10
*(--sp) = 0x00000000;            // r9
*(--sp) = 0x00000000;            // r8
*(--sp) = 0x00000000;            // r7
*(--sp) = 0x00000000;            // r6
*(--sp) = 0x00000000;            // r5
*(--sp) = 0x00000000;            // r4  ← tcb->sp points here
```

When a task is first switched to:

1. PendSV pops r4-r11 from the callee-saved area (they're all zero, fine)
2. PendSV pops LR = `0xFFFFFFFD` — this is the EXC_RETURN that PendSV's `bx lr` uses
3. PendSV does `bx lr` — CPU sees `0xFFFFFFFD`, switches to Thread mode + PSP
4. CPU **automatically** pops the exception frame: r0 = `arg`, PC = `entry`
5. CPU jumps to `entry(arg)` — the task function starts running!

The `0xFFFFFFFD` is crucial: it tells the CPU "this is a task, use PSP." Without it, the CPU would think it's returning to kernel code and use MSP instead.

---

## 7. The scheduler — how the next task is chosen

Our scheduler is **round-robin**. It's a circular linked list:

```
       ┌──────────────────────────────────┐
       │                                  │
       ↓                                  │
  ┌────────┐    ┌────────┐    ┌────────┐  │
  │  LED   │ →  │ PRINT  │ →  │ CMD    │ ─┘
  │  task  │ ←  │ task   │ ←  │ task   │
  └────────┘    └────────┘    └────────┘
```

The code:

```c
static tcb_t *scheduler(void) {
    if (ready_head == NULL) return NULL;
    if (current_task != NULL) {
        tcb_t *next = current_task->next;  // Just go to next in circle
        if (next != NULL) return next;
    }
    return ready_head;  // Fallback
}
```

That's it. The current task points to the next task in the circle. Every tick, PendSV calls the scheduler, which returns `current_task->next`. 

Since the list is circular, it wraps around: LED → PRINT → CMD → LED → PRINT → CMD → ...

This is about as simple as a scheduler gets. Each task gets the same CPU time slice (1 ms, set by SysTick period).

---

## 8. Everything working together — trace a full second

Let's trace what happens on boot and through one second of runtime. This brings all the pieces together.

### Boot sequence

```
main() [MSP]:
  1. vector_setup()           — point VTOR to app's vector table at 0x08008000
  2. system_setup()           — set PLL to 84 MHz, set SysTick to 1ms (but interrupts disabled)
  3. gpio_setup()             — enable GPIOA clock, set PA5 as output (LED), PA2/PA3 as UART
  4. uart_setup()             — enable USART2 at 115200 baud, enable RX interrupt
  5. os_kernel_init()         — mark all TCBs as DEAD, clear current_task and ready_head
                               → prints "Kernel initialized."
  6. os_task_create("LED", ...) — alloc TCB, build fake stack frame, add to ready list
                               → prints "Task 'LED' created."
  7. os_task_create("PRINT", ...) — same for print task
                               → prints "Task 'PRINT' created."
  8. os_kernel_start()
      a. Pick first task from scheduler → LED
         → prints "First task: 'LED'"
      b. Set current_task = LED task
      c. Set PSP = LED task's fake stack pointer
      d. Set PendSV = priority 0xFF, SysTick = priority 0x40
      e. Trigger SVC #0
```

```
SVC handler [MSP]:
  1. Call systick_start()     — NOW enable SysTick interrupts (safe inside SVC)
  2. Load LED task's sp from current_task->sp
  3. Pop r4-r11 from LED task's fake stack (they're all 0)
  4. Pop LR = 0xFFFFFFFD from LED task's fake stack
  5. Set PSP to point past callee-saved area
  6. Set CONTROL[1] = 1 (Thread mode uses PSP)
  7. bx lr
```

```
CPU returns to LED task [PSP now!]:
  - Hardware pops r0=0, r3=0, r2=0, r1=0, r12=0, LR=0, PC=led_task, xPSR=0x01000000
  - Jumps to led_task(0)
```

### Runtime sequence (first few ms)

```
Time     What happens
────     ────────────
T+0ms    LED task starts. gpio_set(LED, ON). Enters while(1).
         Prints "Led on" (with mutex). gpio_clear(LED, OFF).
         Calls os_delay(250).

T+1ms    SysTick fires. PendSV runs. Scheduler returns LED->next = PRINT.
         Context switch to PRINT task.

T+1ms    PRINT task resumes. Was in os_delay(1000) waiting.
         Still spinning: while(ticks < target) { }  ...

T+2ms    SysTick. PendSV. scheduler returns PRINT->next = LED.
         Context switch to LED task.

T+2ms    LED task resumes in os_delay(250). Still spinning.
         ... spinning through T+3ms, T+4ms ... T+250ms

T+250ms  LED task's os_delay(250) finally exits (ticks >= target).
         Prints "Led off" (with mutex). gpio_set(LED, ON).
         Calls os_delay(250).

T+251ms  SysTick → PendSV → switch to PRINT.
         PRINT is still spinning in its os_delay(1000).
         ... back and forth every 1ms ...

T+1000ms PRINT task's os_delay(1000) finally exits.
         Prints "Hello, Count:0" (with mutex).
         Calls os_delay(1000) again.
         ... pattern repeats forever ...
```

---

## 9. The bug we fixed — startup race

This was the hardest problem we hit, and it took real debugging to figure out.

### The symptom

When we ran the firmware, we'd see:

```
Kernel initialized.
Task 'LED' created.
Task 'PRINT' created.
Starting kernel...
First task: 'LED'
                         ← nothing for a moment
AAAAAAAAAAAAAAAAAA       ← only print_task running
```

The LED task was supposed to start first, but only the PRINT task ran. The LED task would crash silently (no output, LED never blinked, HardFault behind the scenes).

### What was wrong

The original `os_kernel_start()` did:

```c
current_task = first_task;       // Set current to LED
__asm volatile("MSR PSP, %0");   // Set PSP to LED's stack
SCB_SHPR(...) = priorities;      // Set PendSV/SysTick priority
systick_start();                 // ENABLE SYSTICK — HERE'S THE PROBLEM
print("First task: 'LED'");      // Print using UART
__asm volatile("SVC #0");        // Then start the task
```

Between `systick_start()` and `SVC #0`, the `print()` call uses UART. UART transmit at 115200 baud takes time. **Time enough for SysTick to fire.**

When SysTick fires in the middle of `print(...)`:

1. SysTick handler runs, sets PendSV pending
2. PendSV fires after SysTick
3. PendSV does: `mrs r0, psp` → PSP was set to point to **LED's stack**
4. PendSV saves **main()'s current registers** (which are inside `print()`) onto **LED's stack**
5. `save_context(psp)` → stores this corrupted PSP in `current_task->sp` (LED's TCB)
6. `scheduler()` → returns `current_task->next` = **PRINT task**
7. PendSV loads **PRINT task's** context → PRINT starts running
8. When PendSV later tries to return to LED, it pops the corrupted frame — **LED task crashes**

The fix was: **do not enable SysTick until after the first task is installed.** We moved `systick_start()` inside the SVC handler, which runs at a higher priority than SysTick, so SysTick cannot preempt it.

```
Before (broken):
  Set PSP → enable SysTick → print "First task" → SVC

After (fixed):
  Set PSP → print "First task" → SVC (which calls systick_start() inside)
```

### Why it took a while to find

The bug was **intermittent and timing-dependent**:

- If UART was fast enough (higher baud rate), SysTick might not fire during the print
- Sometimes the print would finish before SysTick → task switch works
- Sometimes it wouldn't → crash
- On first boot the LED task would sometimes work, sometimes not
- This variability made it look like the code itself was wrong, not a race condition

The `?` character in the output (`AAAAAAAAAA?`) was a clue — that's usually a corrupted ASCII value or garbage from a partially overwritten stack frame. Once we looked at the execution order more carefully, the race became obvious.

---

## 10. What was hardest

**In order of difficulty:**

### 1. The PendSV stack layout (most confusing)

Getting the initial stack frame exactly right was trial-and-error. The frame has two parts:

- **Exception frame** (8 words, popped by hardware on `bx lr`)
- **Callee-saved frame** (9 words, popped by PendSV's `ldmia r0!, {r4-r11, lr}`)

If these are in the wrong order, or if `tcb->sp` points to the wrong location, everything crashes silently.

The Cortex-M hardware pops the exception frame starting from PSP. So PSP must point to r0 of the exception frame (the top of the frame). But PendSV's `ldmia` pops from where its `stmdb` stored them. The `stmdb` stores r4-r11+LR at lower addresses than the exception frame.

So the layout is:

```
Low addr:  r4 r5 r6 r7 r8 r9 r10 r11 LR  ← PendSV pops these first
High addr: r0 r1 r2 r3 r12 LR PC xPSR     ← hardware pops these second
```

`tcb->sp` points to r4 (lowest address). PendSV pops from there, then PSP points to r0, then `bx lr` pops from there.

Once you internalize this, it makes sense. But getting it right from scratch took several iterations.

### 2. The startup race (most subtle)

Finding a race condition in an embedded system with no printf-debugging (because the bug was in the UART code itself) was hard. We had to reason about the execution trace abstractly.

The fix was one line moved from one function to another, but finding *which* line required understanding the entire execution flow from `os_kernel_start` through `sv_call_handler` to the first task.

### 3. The SVC handler and CONTROL register

Setting `CONTROL[1]` to switch from MSP to PSP is tricky. You must:
1. Set PSP to a valid value **before** switching
2. Use an `ISB` (instruction synchronization barrier) after writing CONTROL
3. Return from SVC with the right EXC_RETURN value already in LR

If any of these are out of order, the CPU ends up with a garbage stack pointer in Thread mode, and the first instruction fetch crashes.

### 4. Keeping C and assembly in sync

The assembly file (`context_switch.S`) calls C functions (`save_context`, `get_next_task`, `load_context`). The C functions return values in r0, which the assembly expects. If the function signatures change (e.g., adding a parameter), the assembly silently breaks.

There's no compiler checking across C and assembly boundaries. The linker just resolves symbols. If `tcb_t` changes layout and you forget to update the offset in SVC handler (`ldr r0, [r0, #0]` — the `#0` is the offset of `sp` in the struct), everything breaks silently.

---

## 11. If you want to go further

The biggest gaps in the current implementation are:

### a. Blocking `os_delay()`

Currently, `os_delay()` is a busy-wait:

```c
void os_delay(uint64_t ms) {
    uint64_t target = ticks + ms;
    while (ticks < target) { }  // Burns CPU the whole time
}
```

A proper implementation would:
1. Set `current_task->wakeup_tick = ticks + ms`
2. Set `current_task->state = TASK_BLOCKED`
3. Remove the task from the ready list
4. Trigger PendSV to switch to another task
5. In `sys_tick_handler`, scan all TCBs and re-add any whose `wakeup_tick <= ticks` to the ready list

This would make `os_delay()` release the CPU entirely while waiting.

### b. Blocking mutex

The current mutex is a spinlock — it disables interrupts, checks a flag, loops if locked. A proper blocking mutex would put the waiting task to sleep and wake it when the lock is released.

### c. Message queue

A fixed-size queue where tasks can block on send (if full) or receive (if empty). This enables the producer-consumer pattern that makes RTOS demos impressive.

### d. Priority scheduling

Round-robin treats every task equally. Real RTOSes let you assign priorities so that high-priority tasks always run first.

---

## 12. Glossary

| Term | Meaning |
|------|---------|
| **RTOS** | Real-Time Operating System — software that manages multiple tasks on a single CPU |
| **Task** | A function with its own stack that runs independently |
| **TCB** | Task Control Block — a struct that holds a task's state, stack pointer, name |
| **Context switch** | Saving one task's registers and restoring another's |
| **Preemptive** | The OS decides when to switch tasks (not the tasks themselves) |
| **Round-robin** | Each task gets a turn in a fixed circle — fair but not prioritized |
| **PSP** | Process Stack Pointer — used by task code |
| **MSP** | Main Stack Pointer — used by kernel/interrupt code |
| **PendSV** | Exception #14, lowest priority, does the actual context switch |
| **SysTick** | Exception #15, a periodic timer that kicks off context switches |
| **SVC** | Exception #11, Supervisor Call — used for starting the first task |
| **EXC_RETURN** | Special value in LR that tells the CPU how to return from an exception (`0xFFFFFFFD`) |
| **Exception frame** | 8 registers (r0-r3, r12, LR, PC, xPSR) that the CPU auto-pushes on exception entry |
| **Idle task** | A task that runs when nothing else is ready — usually just a `wfi` loop |
| **Mutex** | Mutual exclusion — prevents two tasks from using the same resource at once |
| **Spinlock** | A lock where the waiting task just loops (spins) until the lock is free |
| **Blocking** | A task that goes to sleep waiting for something (time, data, a lock) |
| **Ready list** | A circular linked list of tasks that are ready to run |
| **ISR** | Interrupt Service Routine — a function that runs in response to a hardware interrupt |
| **NVIC** | Nested Vectored Interrupt Controller — the hardware that manages interrupts on Cortex-M |
| **VTOR** | Vector Table Offset Register — tells the CPU where the interrupt vector table is |
| **WFI** | Wait For Interrupt — a CPU instruction that puts the core to sleep until an interrupt fires |
