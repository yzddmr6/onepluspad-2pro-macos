// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable display-hold ticket tracker shared by PianoA830 and host tests.
// Tracks render-server Metal commits that returned before Vulkan submission so
// NativeGopDisplay can wait for all tickets <= swap watermark before sampling
// the newest submitted GPU fence.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace erhai_gpu {

struct DisplayHoldTracker {
    static constexpr size_t kCapacity = 32;

    struct Slot {
        uint64_t ticket = 0;
        const void *owner = nullptr;
    };

    Slot slots[kCapacity]{};
    uint64_t nextTicket = 0;
    size_t activeCount = 0;

    uint64_t take(const void *owner)
    {
        if (!owner)
            return 0;
        for (size_t i = 0; i < kCapacity; ++i) {
            if (slots[i].ticket == 0) {
                const uint64_t ticket = ++nextTicket;
                if (ticket == 0)
                    return 0;
                slots[i].ticket = ticket;
                slots[i].owner = owner;
                ++activeCount;
                return ticket;
            }
        }
        return 0;
    }

    bool end(const void *owner, uint64_t ticket)
    {
        if (!ticket)
            return false;
        for (size_t i = 0; i < kCapacity; ++i) {
            if (slots[i].ticket == ticket && (!owner || slots[i].owner == owner)) {
                slots[i].ticket = 0;
                slots[i].owner = nullptr;
                --activeCount;
                return true;
            }
        }
        return false;
    }

    size_t releaseOwner(const void *owner)
    {
        if (!owner)
            return 0;
        size_t released = 0;
        for (size_t i = 0; i < kCapacity; ++i) {
            if (slots[i].ticket != 0 && slots[i].owner == owner) {
                slots[i].ticket = 0;
                slots[i].owner = nullptr;
                --activeCount;
                ++released;
            }
        }
        return released;
    }

    // Highest active ticket when at least one hold is active; 0 when idle.
    uint64_t watermark() const
    {
        uint64_t maxTicket = 0;
        for (size_t i = 0; i < kCapacity; ++i) {
            if (slots[i].ticket > maxTicket)
                maxTicket = slots[i].ticket;
        }
        return maxTicket;
    }

    bool drained(uint64_t mark) const
    {
        if (!mark)
            return true;
        for (size_t i = 0; i < kCapacity; ++i) {
            if (slots[i].ticket != 0 && slots[i].ticket <= mark)
                return false;
        }
        return true;
    }
};

} // namespace erhai_gpu
