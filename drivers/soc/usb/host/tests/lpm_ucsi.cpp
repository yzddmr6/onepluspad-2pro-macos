// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for SM8750 USB 2.0 hardware LPM disable policy and ErhaiPower -> PianoUsbHost UCSI wakeups.
#include <cstdio>
#include <map>
#include <vector>
#include "UsbHostLpm.h"
#include "UsbcWake.h"

namespace {

using namespace pianousbhost;
using namespace erhaipower;

struct MockHal {
    std::map<uint64_t, uint32_t> regs;
    std::vector<std::pair<uint64_t, uint32_t>> writes;

    uint32_t rd(uint64_t pa) const
    {
        auto it = regs.find(pa);
        return it == regs.end() ? 0 : it->second;
    }
    void wr(uint64_t pa, uint32_t v)
    {
        regs[pa] = v;
        writes.push_back({pa, v});
    }
};

static int gFailures = 0;

static void check(bool cond, const char *msg)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++gFailures;
    }
}

static void testUsb2LpmMasking()
{
    // SM8750 USB 2.0 protocol dword 2 with HLC (bit 19) and BLC (bit 20) plus PSIC/port fields.
    const uint32_t usb2 = 0x20180101u;
    const uint32_t masked = maskUsb2LpmCaps(2, usb2);
    check((masked & (kProtoHlcMask | kProtoBlcMask)) == 0, "USB 2.0 HLC and BLC bits cleared");
    check(masked == 0x20000101u, "USB 2.0 port offset/count and PSIC preserved");

    // USB 3.x protocol dword 2 must not be touched even if bits 19/20 are set.
    const uint32_t usb3 = 0x10180102u;
    check(maskUsb2LpmCaps(3, usb3) == usb3, "USB 3.x protocol dword 2 untouched");
}

static void testPortPmscDisable()
{
    const uint64_t port1 = 0xa600420ULL;

    // Case 1: HLE and RWE enabled + PORTHLPMC active -> cleared, L1S status bits preserved.
    {
        MockHal h;
        h.regs[port1 + kPortPmscOffset] = kPmscHleBit | kPmscRweBit | 0x00000341u;
        h.regs[port1 + kPortHlpmcOffset] = 0x00001234u;
        check(disableUsb2PortLpm(h, port1), "port with HLE and PORTHLPMC reports cleared");
        check((h.regs[port1 + kPortPmscOffset] & (kPmscHleBit | kPmscRweBit)) == 0, "HLE and RWE cleared");
        check((h.regs[port1 + kPortPmscOffset] & 0x7u) == 1u, "read-only L1S status bits preserved");
        check(h.regs[port1 + kPortHlpmcOffset] == 0u, "PORTHLPMC zeroed");
        check(h.writes.size() == 2, "exactly two register writes performed");
    }

    // Case 2: Only PORTHLPMC non-zero -> clears PORTHLPMC without touching PORTPMSC.
    {
        MockHal h;
        h.regs[port1 + kPortPmscOffset] = 0x00000000u;
        h.regs[port1 + kPortHlpmcOffset] = 0x00000080u;
        check(disableUsb2PortLpm(h, port1), "non-zero PORTHLPMC alone cleared");
        check(h.regs[port1 + kPortHlpmcOffset] == 0u, "PORTHLPMC cleared to 0");
        check(h.writes.size() == 1 && h.writes[0].first == port1 + kPortHlpmcOffset, "only PORTHLPMC written");
    }

    // Case 3: Already disabled -> zero redundant writes.
    {
        MockHal h;
        h.regs[port1 + kPortPmscOffset] = 0x00000002u;
        h.regs[port1 + kPortHlpmcOffset] = 0u;
        check(!disableUsb2PortLpm(h, port1), "already disabled port returns false");
        check(h.writes.empty(), "already disabled port performs zero writes");
    }
}

static void testUcsiPollAndWake()
{
    check(ucsiPollIntervalMs(false, false) == 0u, "UCSI off uses no poll timer");
    check(ucsiPollIntervalMs(false, true) == 0u, "UCSI off with wake uses no poll timer");
    check(ucsiPollIntervalMs(true, true) == 0u, "UCSI on with ErhaiPower wake uses zero-poll event-driven sleep");
    check(ucsiPollIntervalMs(true, false) == kUcsiFallbackPollMs, "UCSI on without wake falls back to 1000 ms poll");

    // Tracker wakes on first observation, stays quiet on identical polls, wakes on any state transition.
    UsbcWakeTracker tracker;
    UsbcWakeKey k = {true, 1, 1, 1000, 0x00010000u, 0x10000000u, true, false};
    check(tracker.observe(k), "first UCSI observation triggers wake");
    check(!tracker.observe(k), "steady-state identical observation does not trigger wake");

    k.connected = false;
    check(tracker.observe(k), "unplug triggers immediate wake");
    check(!tracker.observe(k), "steady-state unplugged stays quiet");

    k.connected = true;
    k.sink = true;
    check(tracker.observe(k), "powered dock attach triggers immediate wake");

    k.updatedMs = 2000;
    check(tracker.observe(k), "fresh UCSI status timestamp triggers wake");

    k.generation = 2;
    check(tracker.observe(k), "DSP generation change triggers wake");

    k.ready = false;
    check(tracker.observe(k), "channel down triggers wake");

    // Lock-free wake slot: single owner attach, notify with context, detach drains and allows re-attach.
    UsbcWakeSlot slot;
    int wakeCount = 0;
    auto cb = [](void *ctx) { ++(*static_cast<int *>(ctx)); };

    check(!slot.attach(nullptr, &wakeCount), "null wake callback rejected");
    check(slot.attach(cb, &wakeCount), "first attach succeeds");
    check(!slot.attach(cb, &wakeCount), "second concurrent attach refused");
    slot.notify();
    slot.notify();
    check(wakeCount == 2 && slot.calls == 0, "notify invokes callback and balances in-flight count");

    slot.detach([] {});
    slot.notify();
    check(wakeCount == 2, "detached slot stops delivering notifications");
    check(slot.attach(cb, &wakeCount), "re-attach succeeds after detach");
    slot.notify();
    check(wakeCount == 3, "re-attached callback receives notifications");
    slot.detach([] {});
}

}  // namespace

int main()
{
    testUsb2LpmMasking();
    testPortPmscDisable();
    testUcsiPollAndWake();
    if (gFailures) return 1;
    std::printf("usb-host-lpm-ucsi: ok\n");
    return 0;
}
