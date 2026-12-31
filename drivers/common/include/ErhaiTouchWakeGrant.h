// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace erhaitouch {

// A physical display-off edge offers at most one attempt. The DPU can ask for it;
// only the SPI worker can prepare it and only the DPU can confirm panel sleep.
class WakeGrant {
    enum : uint32_t {
        Enabled = 1, Dark = 2, Suspended = 4, Stopped = 8,
        Offered = 16, Requested = 32, Opening = 64, Ready = 128, Armed = 256, Claimed = 512,
    };
    static constexpr uint32_t Eligible = Enabled | Dark;
    static constexpr uint32_t Conditions = Eligible | Suspended | Stopped;
    uint32_t state = Enabled;

    uint32_t load() const { return __atomic_load_n(&state, __ATOMIC_ACQUIRE); }
    bool replace(uint32_t from, uint32_t to) {
        return __atomic_compare_exchange_n(&state, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    bool update(uint32_t bit, bool on) {
        for (;;) {
            const uint32_t old = load();
            if (old & Stopped || bool(old & bit) == on) return false;
            uint32_t next = (old ^ bit) & Conditions;
            if (bit == Dark && next == Eligible) next |= Offered;
            if (replace(old, next)) return true;
        }
    }

public:
    void enable(bool on) { update(Enabled, on); }
    bool displayOff(bool off) { return update(Dark, off); }
    void systemSleep(bool sleep) { update(Suspended, sleep); }
    void stop() { __atomic_store_n(&state, Stopped, __ATOMIC_RELEASE); }
    bool stopped() const { return load() & Stopped; }
    bool parked() const { return load() & (Dark | Suspended | Stopped); }
    void revoke() { __atomic_fetch_and(&state, Conditions, __ATOMIC_ACQ_REL); }
    bool request() { return replace(Eligible | Offered, Eligible | Requested); }
    bool begin() { return replace(Eligible | Requested, Eligible | Opening); }
    bool prepared() { return replace(Eligible | Opening, Eligible | Ready); }
    bool waiting() const { return load() & (Requested | Opening); }
    bool ready() const { return load() == (Eligible | Ready); }
    bool arm(uint64_t now, uint64_t deadline) {
        // DCS can complete after the copy worker has stopped waiting for this off edge.
        if (now >= deadline) {
            revoke();
            return false;
        }
        return replace(Eligible | Ready, Eligible | Armed);
    }
    bool armed() const { return load() == (Eligible | Armed); }
    bool consume() { return replace(Eligible | Armed, Eligible | Claimed); }
    bool valid() const { return load() & (Opening | Ready | Armed | Claimed); }
    // A later off edge may already have offered or requested the next interval.
    void finish() { __atomic_fetch_and(&state, Conditions | Offered | Requested, __ATOMIC_ACQ_REL); }
};

} // namespace erhaitouch
