// SPDX-License-Identifier: BSD-2-Clause-Patent
// Event-driven UCSI observation wake slot and change tracker shared between ErhaiPower and PianoUsbHost.
#pragma once
#include <stdint.h>

namespace erhaipower {

struct UsbcWakeKey {
    bool ready = false;
    uint32_t pd = 0;
    uint32_t generation = 0;
    uint64_t updatedMs = 0;
    uint32_t statusFlags = 0;
    uint32_t rdo = 0;
    bool connected = false;
    bool sink = false;

    bool operator==(const UsbcWakeKey &o) const
    {
        return ready == o.ready && pd == o.pd && generation == o.generation &&
               updatedMs == o.updatedMs && statusFlags == o.statusFlags &&
               rdo == o.rdo && connected == o.connected && sink == o.sink;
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
    void (*wake)(void *) = nullptr;
    void *ctx = nullptr;
    uint32_t calls = 0;

    bool attach(void (*fn)(void *), void *arg)
    {
        if (!fn || __atomic_load_n(&wake, __ATOMIC_SEQ_CST)) return false;
        __atomic_store_n(&ctx, arg, __ATOMIC_SEQ_CST);
        __atomic_store_n(&wake, fn, __ATOMIC_SEQ_CST);
        return true;
    }

    template <class Delay>
    void detach(Delay delay)
    {
        __atomic_store_n(&wake, nullptr, __ATOMIC_SEQ_CST);
        while (__atomic_load_n(&calls, __ATOMIC_SEQ_CST)) delay();
    }

    void notify()
    {
        __atomic_add_fetch(&calls, 1, __ATOMIC_SEQ_CST);
        void (*fn)(void *) = __atomic_load_n(&wake, __ATOMIC_SEQ_CST);
        void *arg = __atomic_load_n(&ctx, __ATOMIC_SEQ_CST);
        if (fn) fn(arg);
        __atomic_sub_fetch(&calls, 1, __ATOMIC_SEQ_CST);
    }
};

}  // namespace erhaipower
