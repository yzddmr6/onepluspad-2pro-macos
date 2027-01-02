// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "PrecisionDescriptor.h"

namespace erhaiptp {
struct Device {
    uint32_t vendor, product;
    bool excluded() const {
        // Apple USB and Bluetooth company identifiers, and the existing ErhaiBleCover personality.
        return vendor == 0x05ac || vendor == 0x004c || (vendor == 0x22d9 && product == 0x3869);
    }
};

inline bool accepts(bool bluetooth, Device interface, Device parent, bool split,
                    uint32_t page, uint32_t usage) {
    // IOHIDDevice.cpp:1009-1047 sets the primary usage from this interface's own elements.
    return bluetooth && !interface.excluded() && !parent.excluded() &&
           (!split || (page == 13 && usage == 5));
}

// A consumer can reject an input report. At a lifecycle boundary there
// may never be another packet to drive the normal resync path.
enum class Release { pending, neutral, isolated };
template<class Lift, class Withdraw>
Release settle(Lift lift, Withdraw withdraw) {
    if (lift()) return Release::neutral;
    // Reconcile once at the barrier, then remove the failed event source.
    if (lift()) return Release::neutral;
    withdraw();
    return Release::isolated;
}

struct Packet {
    uint64_t stamp;
    uint16_t size;
    uint8_t bytes[maxReport];
};

template<class Send>
bool forward(const Layout &layout, Packet &p, Send send) {
    // On refusal, reconcile the complete key state, including keys still
    // down in this report. Replaying a relative movement could double it.
    const bool sent = send(p.bytes, p.size);
    layout.clearMotion(p.bytes);
    return sent || (layout.absolute[p.bytes[0]] && send(p.bytes, p.size));
}

// As in BleReports.h, give each endpoint its own 2 KiB FIFO. A missing
// event driver cannot fill the other device's queue. Charge only the
// actual report length so a queued short swipe and its lift fit together.
struct Reports {
    static constexpr unsigned budget = 2048;
    static constexpr unsigned header = __builtin_offsetof(Packet, bytes);
    static_assert(header == sizeof(Packet::stamp) + sizeof(Packet::size));
    static_assert(header + maxReport <= budget);
    uint8_t pending[budget];
    unsigned head, used;
    void clear() { head = used = 0; }
    bool fits(unsigned size) const { return used + header + size <= budget; }
    uint64_t firstStamp() const {
        uint64_t stamp;
        copy(reinterpret_cast<uint8_t *>(&stamp), sizeof stamp);
        return stamp;
    }
    void append(const Packet &p) {
        const unsigned n = header + p.size;
        const unsigned at = (head + used) % budget;
        const unsigned first = n < budget - at ? n : budget - at;
        const auto *bytes = reinterpret_cast<const uint8_t *>(&p);
        __builtin_memcpy(pending + at, bytes, first);
        if (first < n) __builtin_memcpy(pending, bytes + first, n - first);
        used += n;
    }
    bool read(Packet &p) {
        if (used < header) return false;
        take(reinterpret_cast<uint8_t *>(&p), header);
        if (!p.size || p.size > maxReport || p.size > used) return false;
        take(p.bytes, p.size);
        return true;
    }
private:
    void copy(uint8_t *dst, unsigned n) const {
        const unsigned first = n < budget - head ? n : budget - head;
        __builtin_memcpy(dst, pending + head, first);
        if (first < n) __builtin_memcpy(dst + first, pending, n - first);
    }
    void take(uint8_t *dst, unsigned n) {
        copy(dst, n);
        head = (head + n) % budget;
        used -= n;
    }
};

struct Inbox {
    Reports contacts, keys;
    bool empty() const { return !contacts.used && !keys.used; }
    bool lift, asleep, closed, request;
    bool sleepAck, configuring;
    Release release;
    bool handoffReady() const { return closed && drained(); }
    unsigned touchEpoch, keyEpoch;
    bool disabled, touchLift, keyLift, keysMissing, touchMissing;
    void invalidate(bool pad) {
        (pad ? contacts : keys).clear();
        ++(pad ? touchEpoch : keyEpoch);
        (pad ? touchLift : keyLift) = true;
    }
    void isolate(bool pad) {
        (pad ? touchMissing : keysMissing) = true;
        (pad ? contacts : keys).clear();
    }
    void setTouch(bool enabled) {
        const bool disable = !enabled;
        if (closed || disabled == disable) return;
        disabled = disable;
        invalidate(true);
    }
    bool mayDeliverTouch(unsigned token) const {
        return !disabled && !touchLift && token == touchEpoch;
    }
    bool restoringTouch, restoringKeys;
    bool canRestore() const {
        return !closed && !asleep && (restoringTouch || (restoringKeys && !writes));
    }
    unsigned epoch, writes;

    // Sleep and close invalidate work taken from the queue but not started.
    // A reserved operation must finish before power acknowledgement or close.
    bool current(unsigned token) const { return !closed && !asleep && epoch == token; }
    bool reserve(unsigned token) {
        if (!current(token)) return false;
        ++writes;
        return true;
    }
    bool drained() const { return !lift && !writes && release != Release::pending; }
    bool takeAck() {
        if (!sleepAck || !drained()) return false;
        sleepAck = false;
        return true;
    }
    void clear() {
        contacts.clear();
        keys.clear();
        lift = true;
        release = Release::pending;
    }
    void close() {
        if (closed) return;
        ++epoch;
        closed = true;
        request = false;
        clear();
    }
    void power(bool on) {
        if (closed || on != asleep) return;
        ++epoch;
        asleep = sleepAck = !on;
        request = on;
        clear();
    }
    template<class Copy>
    void push(const Layout &l, uint32_t id, uint64_t size, uint64_t stamp, Copy copy) {
        if (closed || asleep) return;
        auto route = l.route(id, size);
        if (route == Layout::ignore) return;
        const bool pad = id == l.touchId;
        if (pad ? disabled || touchMissing : keysMissing) return;
        if (route == Layout::invalid || !size || size > maxReport) { invalidate(pad); return; }
        Packet p;
        if (!copy(p.bytes) || p.bytes[0] != id) { invalidate(pad); return; }
        p.stamp = stamp;
        p.size = uint16_t(size);
        auto &reports = pad ? contacts : keys;
        if (!reports.fits(p.size)) invalidate(pad);
        reports.append(p);
    }
    // Preserve modifier and click order when both consumers are ready.
    bool pop(Packet &p, bool keysReady = true, bool touchReady = true) {
        if (lift || keyLift || touchLift) return false;
        const bool k = keysReady && keys.used, t = touchReady && contacts.used;
        if (!k && !t) return false;
        const bool pad = t && (!k || contacts.firstStamp() < keys.firstStamp());
        if ((pad ? contacts : keys).read(p)) return true;
        invalidate(pad);
        return false;
    }
};
}
