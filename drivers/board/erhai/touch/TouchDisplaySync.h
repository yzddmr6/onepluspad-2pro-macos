// SPDX-License-Identifier: BSD-2-Clause-Patent
// NativeGopDisplay IOMFBUUID reader and ErhaiTouchScreenHID / IOHIDEventService displayUUID sync helper.
#ifndef ERHAI_TOUCH_DISPLAY_SYNC_H
#define ERHAI_TOUCH_DISPLAY_SYNC_H

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSString.h>
#include <string.h>
#include "TouchScreenHid.h"

namespace erhaitouch {

inline bool readDisplayUuid(IOService *display, char *out, size_t size) {
    if (!display || !out || !size) return false;
    OSObject *obj = display->copyProperty("IOMFBUUID");
    const OSString *u = OSDynamicCast(OSString, obj);
    const bool ok = u && screenUuidValid(u->getCStringNoCopy());
    if (ok) snprintf(out, size, "%s", u->getCStringNoCopy());
    OSSafeReleaseNULL(obj);
    return ok;
}

// Updates displayUUID on an already-published ErhaiTouchScreenHID and (if attached) its child IOHIDEventService.
// Returns 1 if the child event service holds an OSString displayUUID after the update, 0 if setting it failed,
// or -1 if no event service is attached yet.
inline int updateScreenDisplayUuid(IOService *screen, IOService *eventService, const char *uuid) {
    if (!screen || !uuid || !screenUuidValid(uuid)) return -1;
    screen->setProperty("displayUUID", uuid);
    if (!eventService) return -1;
    eventService->setProperty("displayUUID", uuid);
    OSObject *check = eventService->copyProperty("displayUUID");
    const bool ok = OSDynamicCast(OSString, check) != nullptr;
    OSSafeReleaseNULL(check);
    return ok ? 1 : 0;
}

// Lock-serialized displayUUID latch between Follow's notification callback and the touch worker.
struct DisplayUuidLatch {
    char uuid[40]{};
    volatile uint32_t pending = 0;

    // Called from Follow::PublishedCallback; records a valid IOMFBUUID and reports whether the worker should run.
    template <class ScreenPtr>
    bool record(IOService *display, IOLock *lock, ScreenPtr const *screenSlot) {
        char next[40]{};
        if (!readDisplayUuid(display, next, sizeof(next))) return false;
        IOLockLock(lock);
        const bool changed = strcmp(uuid, next) != 0;
        if (changed) snprintf(uuid, sizeof(uuid), "%s", next);
        const bool needWork = changed || !screenSlot || *screenSlot == nullptr;
        IOLockUnlock(lock);
        if (needWork) __atomic_store_n(&pending, 1u, __ATOMIC_RELEASE);
        return needWork;
    }

    bool hasPending() const { return __atomic_load_n(&pending, __ATOMIC_ACQUIRE) != 0; }

    // Called on the worker/start thread to consume a pending UUID publication or update.
    bool takePending(IOLock *lock, char *out, size_t size) {
        if (!__atomic_exchange_n(&pending, 0u, __ATOMIC_ACQ_REL)) return false;
        IOLockLock(lock);
        snprintf(out, size, "%s", uuid);
        IOLockUnlock(lock);
        return out[0] != '\0';
    }

    void copyUuid(IOLock *lock, char *out, size_t size) const {
        if (!out || !size) return;
        out[0] = '\0';
        if (!lock) return;
        IOLockLock(lock);
        snprintf(out, size, "%s", uuid);
        IOLockUnlock(lock);
    }
};

}  // namespace erhaitouch

#endif
