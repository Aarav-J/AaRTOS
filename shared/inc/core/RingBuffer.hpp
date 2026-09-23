#pragma once

#include <stdint.h>

/* ============================================================
 * RingBuffer<N> — fixed-size, power-of-two circular buffer.
 *
 * The capacity is a compile-time template parameter; the backing
 * array lives inside the object (no heap, no setup call).
 * The power-of-two constraint is enforced at compile time via
 * static_assert, enabling the cheap bitmask wrap instead of %.
 *
 * Not thread-safe on its own — protect concurrent access with
 * a Mutex / ScopedMutex at the call site (or disable interrupts
 * before calling from an ISR).
 * ============================================================ */
template<uint32_t N>
class RingBuffer {
    static_assert((N & (N - 1)) == 0, "RingBuffer size must be a power of 2");

public:
    constexpr RingBuffer() : m_buf{}, m_read(0), m_write(0) {}

    bool empty() const {
        return m_read == m_write;
    }

    /* Returns false if the buffer is full; data is dropped. */
    bool write(uint8_t byte) {
        uint32_t next = (m_write + 1) & MASK;
        if (next == m_read) return false;   /* full */
        m_buf[m_write] = byte;
        m_write = next;
        return true;
    }

    /* Returns false if the buffer is empty; byte is untouched. */
    bool read(uint8_t& byte) {
        if (empty()) return false;
        byte    = m_buf[m_read];
        m_read  = (m_read + 1) & MASK;
        return true;
    }

private:
    static constexpr uint32_t MASK = N - 1;
    uint8_t  m_buf[N];
    uint32_t m_read;
    uint32_t m_write;
};
