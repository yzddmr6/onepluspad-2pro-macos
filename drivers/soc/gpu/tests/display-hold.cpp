// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include "DisplayHold.h"

int main()
{
    erhai_gpu::DisplayHoldTracker tracker;
    const int ownerA = 1;
    const int ownerB = 2;

    // Empty state: watermark is 0 and every watermark is already drained.
    assert(tracker.activeCount == 0);
    assert(tracker.watermark() == 0);
    assert(tracker.drained(0));
    assert(tracker.drained(1));
    assert(tracker.take(nullptr) == 0);

    // Basic take, watermark snapshot, and release.
    const uint64_t t1 = tracker.take(&ownerA);
    const uint64_t t2 = tracker.take(&ownerA);
    assert(t1 == 1);
    assert(t2 == 2);
    assert(tracker.activeCount == 2);
    const uint64_t mark = tracker.watermark();
    assert(mark == 2);
    assert(!tracker.drained(mark));

    // A later frame taking ticket 3 must not block draining mark == 2.
    const uint64_t t3 = tracker.take(&ownerA);
    assert(t3 == 3);
    assert(tracker.watermark() == 3);

    // Wrong owner cannot end ownerA's ticket.
    assert(!tracker.end(&ownerB, t1));
    assert(tracker.activeCount == 3);

    // Out-of-order release of t2 then t1 drains mark == 2 while t3 stays active.
    assert(tracker.end(&ownerA, t2));
    assert(!tracker.drained(mark));
    assert(tracker.end(&ownerA, t1));
    assert(tracker.drained(mark));
    assert(!tracker.drained(t3));
    assert(!tracker.end(&ownerA, t1)); // double-end is a no-op

    // Client disconnect releases only that owner's active tickets.
    const uint64_t tb = tracker.take(&ownerB);
    assert(tb == 4);
    assert(tracker.releaseOwner(&ownerA) == 1);
    assert(tracker.drained(t3));
    assert(!tracker.drained(tb));
    assert(tracker.releaseOwner(&ownerB) == 1);
    assert(tracker.drained(tb));
    assert(tracker.watermark() == 0);
    assert(tracker.activeCount == 0);

    // Capacity bound returns 0 cleanly without corrupting active holds.
    for (size_t i = 0; i < erhai_gpu::DisplayHoldTracker::kCapacity; ++i)
        assert(tracker.take(&ownerA) != 0);
    assert(tracker.take(&ownerA) == 0);
    assert(tracker.activeCount == erhai_gpu::DisplayHoldTracker::kCapacity);
    assert(tracker.releaseOwner(&ownerA) == erhai_gpu::DisplayHoldTracker::kCapacity);
    assert(tracker.activeCount == 0);
    assert(tracker.watermark() == 0);
    return 0;
}
