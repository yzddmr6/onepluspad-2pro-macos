// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for TouchDisplaySync.h + sm8750display::Follow:
// verifies late NativeGopDisplay publication, invalid UUID rejection, and synchronized
// displayUUID updates on both the touch screen and its child IOHIDEventService.
#include <Sm8750DisplayFollow.h>
#include "TouchDisplaySync.h"
#include <assert.h>
#include <cstdio>
#include <string>

namespace {

std::string
readPropString(IOService *svc, const char *key)
{
    OSObject *o = svc ? svc->copyProperty(key) : nullptr;
    const OSString *s = OSDynamicCast(OSString, o);
    std::string out = s ? s->getCStringNoCopy() : "";
    OSSafeReleaseNULL(o);
    return out;
}

struct TouchHarness {
    IOLock *lock = nullptr;
    IOService *screen = nullptr;
    IOService *eventService = nullptr;
    sm8750touch::DisplayUuidLatch latch{};
    sm8750display::Follow follow{};
    int kicks = 0;
    int screenUpdates = 0;
    int uuidOnService = -1;

    unsigned wakeRequests = 0;
    static void onWakeRequest(void *ctx) { ++static_cast<TouchHarness *>(ctx)->wakeRequests; }
    static void onPower(void *, int) {}

    static void onDisplayPublished(void *ctx, IOService *display)
    {
        auto *self = static_cast<TouchHarness *>(ctx);
        if (self->latch.record(display, self->lock, &self->screen)) {
            ++self->kicks;
        }
    }

    void sync()
    {
        char uuid[40]{};
        if (!latch.takePending(lock, uuid, sizeof(uuid))) return;
        if (!screen) {
            screen = new IOService("Sm8750TouchScreen");
            screen->setProperty("displayUUID", uuid);
            eventService = new IOService("IOHIDEventDriver");
            eventService->setProperty("displayUUID", uuid);
            uuidOnService = 1;
            return;
        }
        const int st = sm8750touch::updateScreenDisplayUuid(screen, eventService, uuid);
        if (st >= 0) uuidOnService = st;
        ++screenUpdates;
    }

    void teardown()
    {
        follow.stop();
        OSSafeReleaseNULL(eventService);
        OSSafeReleaseNULL(screen);
        if (lock) {
            IOLockFree(lock);
            lock = nullptr;
        }
    }
};

void
testLatePublishAndInvalidUuidRejection()
{
    host_iokit::reset();
    TouchHarness th;
    th.lock = IOLockAlloc();
    assert(th.follow.start(&TouchHarness::onPower, &th, &TouchHarness::onDisplayPublished, &TouchHarness::onWakeRequest));

    // Before NativeGopDisplay publishes, no screen is published (no 60 s fallback without displayUUID).
    th.sync();
    assert(!th.screen && th.kicks == 0 && !th.latch.hasPending());

    // An unmarked NativeGopDisplay with an invalid IOMFBUUID is rejected.
    auto *bad = new IOService("NativeGopDisplay");
    bad->setProperty("IOMFBUUID", "<main>");
    host_iokit::publishService(bad);
    th.sync();
    assert(!th.screen && th.kicks == 0);

    // Marked panel arrives late with valid IOMFBUUID -> wakes worker and publishes screen + eventService.
    auto *panel = new IOService("NativeGopDisplay");
    panel->setProp(sm8750display::kMessagesKey, new OSBoolean(true));
    panel->setProperty("IOMFBUUID", "4E474F50-4449-5350-0000-000000008750");
    host_iokit::publishService(panel);
    assert(th.kicks == 1 && th.latch.hasPending());
    th.sync();
    assert(th.screen != nullptr && th.eventService != nullptr);
    assert(readPropString(th.screen, "displayUUID") == "4E474F50-4449-5350-0000-000000008750");
    assert(readPropString(th.eventService, "displayUUID") == "4E474F50-4449-5350-0000-000000008750");
    assert(th.uuidOnService == 1 && !th.latch.hasPending());

    panel->setProperty(sm8750display::kPowerKey, false);
    panel->messagePropertyChange(sm8750display::kPowerKey);
    const unsigned changes = th.follow.changes();
    for (bool on : {true, false}) {
        panel->setProperty(sm8750display::kRequestKey, on);
        panel->messagePropertyChange(sm8750display::kRequestKey);
        assert(th.follow.dark() && th.follow.changes() == changes && th.wakeRequests == 1);
    }

    th.teardown();
    bad->release();
    panel->release();
    assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
}

void
testPanelReplacementUpdatesScreenAndEventService()
{
    host_iokit::reset();
    TouchHarness th;
    th.lock = IOLockAlloc();
    assert(th.follow.start(&TouchHarness::onPower, &th, &TouchHarness::onDisplayPublished));

    // Unmarked instance publishes first with uuid1 -> screen & IOHIDEventService bind to uuid1.
    auto *unmarked = new IOService("NativeGopDisplay");
    unmarked->setProperty("IOMFBUUID", "00000000-0000-0000-0000-000000000001");
    host_iokit::publishService(unmarked);
    th.sync();
    assert(readPropString(th.screen, "displayUUID") == "00000000-0000-0000-0000-000000000001");
    assert(readPropString(th.eventService, "displayUUID") == "00000000-0000-0000-0000-000000000001");

    // Marked panel replaces unmarked with panel UUID -> BOTH Sm8750TouchScreen and child IOHIDEventService update.
    auto *panel = new IOService("NativeGopDisplay");
    panel->setProp(sm8750display::kMessagesKey, new OSBoolean(true));
    panel->setProperty("IOMFBUUID", "4E474F50-4449-5350-0000-000000008750");
    host_iokit::publishService(panel);
    assert(th.kicks == 2 && th.latch.hasPending());
    th.sync();
    assert(th.screenUpdates == 1);
    assert(readPropString(th.screen, "displayUUID") == "4E474F50-4449-5350-0000-000000008750");
    assert(readPropString(th.eventService, "displayUUID") == "4E474F50-4449-5350-0000-000000008750");
    assert(th.uuidOnService == 1);

    // Repeating same UUID does not trigger redundant work.
    assert(!th.latch.record(panel, th.lock, &th.screen));

    th.teardown();
    unmarked->release();
    panel->release();
    assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
}

}  // namespace

int
main()
{
    testLatePublishAndInvalidUuidRejection();
    testPanelReplacementUpdatesScreenAndEventService();
    std::printf("PASS touch display-sync host\n");
    return 0;
}
