#pragma once

#include <stdbool.h>

/* ============================================================
 * Mutex — bare-metal spinlock using interrupt masking (CPSID/CPSIE).
 *
 * Non-copyable; intended to be declared as a static/global.
 * ============================================================ */
class Mutex {
public:
    constexpr Mutex() : m_locked(false) {}

    void lock() {
        while (true) {
            __asm volatile("cpsid i" : : : "memory");
            if (!m_locked) {
                m_locked = true;
                __asm volatile("cpsie i" : : : "memory");
                return;
            }
            __asm volatile("cpsie i" : : : "memory");
            __asm volatile("nop");
        }
    }

    void unlock() {
        __asm volatile("cpsid i" : : : "memory");
        m_locked = false;
        __asm volatile("cpsie i" : : : "memory");
    }

    Mutex(const Mutex&)            = delete;
    Mutex& operator=(const Mutex&) = delete;

private:
    volatile bool m_locked;
};

/* ============================================================
 * ScopedMutex — RAII lock guard.
 *
 * Acquires the mutex on construction; releases it the moment
 * the object goes out of scope.  The unlock is tied to lifetime,
 * not to programmer discipline — making a missed unlock a
 * compile-time impossibility rather than a runtime deadlock.
 *
 * Usage:
 *   {
 *       ScopedMutex lock(uart_mutex);
 *       println("hello");
 *   }  // ← unlock fires here, guaranteed
 * ============================================================ */
class ScopedMutex {
public:
    explicit ScopedMutex(Mutex& m) : m_mutex(m) { m_mutex.lock(); }
    ~ScopedMutex() { m_mutex.unlock(); }

    ScopedMutex(const ScopedMutex&)            = delete;
    ScopedMutex& operator=(const ScopedMutex&) = delete;

private:
    Mutex& m_mutex;
};
