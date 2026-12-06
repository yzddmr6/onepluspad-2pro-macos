// SPDX-License-Identifier: BSD-2-Clause-Patent
// Event-driven UCSI observation wake slot and change tracker shared between ErhaiPower and PianoUsbHost.
#pragma once
#include <stdint.h>

namespace erhaipower {

struct UsbcWakeKey {
    bool ready = false;
    bool valid = false;
    uint32_t pd = 0;
    uint32_t generation = 0;
    uint16_t ucsiVersion = 0;
    uint8_t connector = 0;
    uint8_t statusBytes = 0;
    uint8_t status[16] = {};

    bool operator==(const UsbcWakeKey &o) const
    {
        if (ready != o.ready || valid != o.valid || pd != o.pd || generation != o.generation ||
            ucsiVersion != o.ucsiVersion || connector != o.connector || statusBytes != o.statusBytes)
            return false;
        for (unsigned i = 0; i < 16; ++i)
            if (status[i] != o.status[i]) return false;
        return true;
    }
    bool operator!=(const UsbcWakeKey &o) const { return !(*this == o); }
};

struct UsbcWakeTracker {
    bool initialized = false;
    UsbcWakeKey last{};

    bool observe(const UsbcWakeKey &next)
    {
        if (!initialized || next != last) {
            initialized = true;
            last = next;
            return true;
        }
        return false;
    }
};

struct UsbcWakeSlot {
    uint32_t claimed = 0;
    void (*wake)(void *) = nullptr;
    void *ctx = nullptr;

    bool attach(void (*fn)(void *), void *arg)
    {
        if (!fn) return false;
        uint32_t expected = 0;
        if (!__atomic_compare_exchange_n(&claimed, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return false;
        ctx = arg;
        __atomic_store_n(&wake, fn, __ATOMIC_RELEASE);
        return true;
    }

    void notify()
    {
        void (*fn)(void *) = __atomic_load_n(&wake, __ATOMIC_ACQUIRE);
        if (fn) fn(ctx);
    }
};

}  // namespace erhaipower
