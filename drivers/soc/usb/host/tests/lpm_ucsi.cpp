// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for ErhaiPower -> PianoUsbHost event-driven UCSI wakeups.
#include <cstdio>
#include "UsbcWake.h"

namespace {

using namespace erhaipower;

static int gFailures = 0;

static void check(bool cond, const char *msg)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++gFailures;
    }
}

static void testUcsiWakeTracker()
{
    UsbcWakeTracker tracker;
    UsbcWakeKey k{};
    k.ready = true;
    k.valid = true;
    k.pd = 1;
    k.generation = 1;
    k.ucsiVersion = 0x0200;
    k.connector = 1;
    k.statusBytes = 9;
    k.status[2] = 0x01;  // connected

    check(tracker.observe(k), "first UCSI observation triggers wake");
    check(!tracker.observe(k), "steady-state identical observation does not trigger wake");

    // Periodic contractRefresh refreshes timestamps/seq in ErhaiPower without changing status bytes;
    // UsbcWakeKey omits updated_ms so steady state stays quiet.
    check(!tracker.observe(k), "identical status after refresh stays quiet");

    k.status[2] = 0x00;  // unplugged
    check(tracker.observe(k), "unplug status change triggers immediate wake");
    check(!tracker.observe(k), "steady-state unplugged stays quiet");

    k.status[4] = 0x10;  // RDO / power role change
    check(tracker.observe(k), "status byte transition triggers immediate wake");

    k.valid = false;
    check(tracker.observe(k), "fresh-to-stale or quarantine transition triggers wake");

    k.generation = 2;
    check(tracker.observe(k), "DSP generation change triggers wake");

    k.ready = false;
    check(tracker.observe(k), "channel down triggers wake");
}

static void testUsbcWakeSlot()
{
    UsbcWakeSlot slot;
    int wakeCount = 0;
    auto cb = [](void *ctx) { ++(*static_cast<int *>(ctx)); };

    slot.notify();
    check(wakeCount == 0, "notify before attach is a no-op");

    check(!slot.attach(nullptr, &wakeCount), "null wake callback rejected");
    check(slot.attach(cb, &wakeCount), "first CAS attach succeeds");
    check(!slot.attach(cb, &wakeCount), "second CAS attach refused");

    slot.notify();
    slot.notify();
    check(wakeCount == 2, "notify invokes callback with attached context");
}

}  // namespace

int main()
{
    testUcsiWakeTracker();
    testUsbcWakeSlot();
    if (gFailures) return 1;
    std::printf("usb-host-lpm-ucsi: ok\n");
    return 0;
}
