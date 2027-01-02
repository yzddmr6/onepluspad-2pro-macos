// SPDX-License-Identifier: BSD-2-Clause-Patent
// HID integration derived from ErhaiTouch, copyright 2026 Leo Zhang and macOS-DroidVM contributors.
// Origin: lenzhang/UniXNU-xiaomipad8pro@ba3f4c833e93e47a319d8a6668f6b2baf06d4311 (package/PianoTouch/PianoTouch.cpp).
#include "TouchScreen.h"

using namespace sm8750touch;

OSDefineMetaClassAndStructors(Sm8750TouchScreen, IOHIDDevice)

IOReturn Sm8750TouchScreen::newReportDescriptor(IOMemoryDescriptor **d) const {
    *d = IOBufferMemoryDescriptor::withBytes(kScreenDescriptor.bytes, kScreenDescriptor.length, kIODirectionNone);
    return *d ? kIOReturnSuccess : kIOReturnNoMemory;
}
OSString *Sm8750TouchScreen::newTransportString() const { return OSString::withCString("SPI"); }
OSString *Sm8750TouchScreen::newManufacturerString() const { return OSString::withCString("OnePlus"); }
OSString *Sm8750TouchScreen::newProductString() const { return OSString::withCString(product); }
OSString *Sm8750TouchScreen::newSerialNumberString() const { return OSString::withCString(serial); }
OSNumber *Sm8750TouchScreen::newVendorIDNumber() const { return OSNumber::withNumber(kScreenVendorId, 32); }
OSNumber *Sm8750TouchScreen::newProductIDNumber() const { return OSNumber::withNumber(kScreenProductId, 32); }
OSNumber *Sm8750TouchScreen::newLocationIDNumber() const { return OSNumber::withNumber(kScreenLocationId, 32); }
OSNumber *Sm8750TouchScreen::newPrimaryUsagePageNumber() const { return OSNumber::withNumber(kPageDigitizer, 32); }
OSNumber *Sm8750TouchScreen::newPrimaryUsageNumber() const { return OSNumber::withNumber(kUsageTouchScreen, 32); }

bool TouchScreen::open(IOServiceMatchingNotificationHandler handler, void *target) {
    report = IOBufferMemoryDescriptor::withCapacity(kScreenReportBytes, kIODirectionNone);
    if (report) report->setLength(kScreenReportBytes);
    lock = IOLockAlloc();
    if (!report || !lock) return false;
    if (OSDictionary *matching = IOService::serviceMatching("IOHIDEventService")) {
        eventPublished = IOService::addMatchingNotification(gIOFirstPublishNotification, matching, handler, target, nullptr);
        matching->release();
    }
    return eventPublished != nullptr;
}

void TouchScreen::close() {
    if (eventPublished) { eventPublished->remove(); eventPublished = nullptr; }
    OSSafeReleaseNULL(eventService);
    if (device) {
        cancel();
        IOLockLock(lock);
        Sm8750TouchScreen *old = device;
        device = nullptr;
        IOLockUnlock(lock);
        old->terminate(kIOServiceSynchronous);
        old->release();
    }
    OSSafeReleaseNULL(report);
    if (lock) { IOLockFree(lock); lock = nullptr; }
}

bool TouchScreen::adopt(IOService *service) {
    IOService *provider = service->getProvider();
    while (provider && !OSDynamicCast(Sm8750TouchScreen, provider)) provider = provider->getProvider();
    if (!provider) return false;
    auto flag = [service](const char *key) {
        const OSObject *o = service->getProperty(key);
        return o == kOSBooleanTrue ? 1 : o == kOSBooleanFalse ? 0 : -1;
    };
    eventDriver = service->getMetaClass()->getClassName();
    displayIntegrated = flag("DisplayIntegrated");
    builtIn = flag("Built-In");
    const OSDictionary *dig = OSDynamicCast(OSDictionary, service->getProperty("Digitizer"));
    const OSObject *cd = dig ? dig->getObject("collectionDispatch") : nullptr;
    collection = cd == kOSBooleanTrue ? 1 : cd == kOSBooleanFalse ? 0 : -1;
    const OSNumber *pg = OSDynamicCast(OSNumber, service->getProperty("PrimaryUsagePage"));
    const OSNumber *us = OSDynamicCast(OSNumber, service->getProperty("PrimaryUsage"));
    usagePage = pg ? pg->unsigned32BitValue() : 0;
    usage = us ? us->unsigned32BitValue() : 0;
    service->retain();
    IOLockLock(lock);
    IOService *previous = eventService;
    eventService = service;
    IOLockUnlock(lock);
    OSSafeReleaseNULL(previous);
    // Attach displayUUID to the event service in first-publish, before WindowServer/BackBoard reads it.
    const OSString *text = OSDynamicCast(OSString, provider->getProperty("displayUUID"));
    if (text) service->setProperty("displayUUID", const_cast<OSString *>(text));
    uuidOnService = text && OSDynamicCast(OSString, service->getProperty("displayUUID"));
    IOLog("%s: native event service %s: DisplayIntegrated=%d Built-In=%d collectionDispatch=%d usage=%#x/%#x displayUUID=%s\n",
          driver, eventDriver, displayIntegrated, builtIn, collection, usagePage, usage,
          uuidOnService ? text->getCStringNoCopy() : "none");
    return true;
}

bool TouchScreen::publish(IOService *owner, const char *text) {
    auto *s = new Sm8750TouchScreen;
    const char *failed = s && s->init() ? nullptr : "init";
    if (!failed) {
        s->product = product;
        s->serial = serial;
        s->setProperty("Built-In", true);
        s->setProperty("DisplayIntegrated", true);
        s->setProperty("DigitizerCollectionDispatch", true);
        s->setProperty("displayUUID", text);
        if (!s->attach(owner)) failed = "attach";
        else if (!s->start(owner)) {
            s->detach(owner);
            failed = "start";
        }
    }
    if (failed) {
        OSSafeReleaseNULL(s);
        IOLog("%s: native screen %s failed\n", driver, failed);
        return false;
    }
    s->registerService();
    nativeReset(router);
    IOLockLock(lock);
    device = s;
    IOLockUnlock(lock);
    IOLog("%s: native touch screen published (%u-byte descriptor, displayUUID=%s)\n", driver, kScreenDescriptor.length, text);
    return true;
}

bool TouchScreen::sync(IOService *owner) {
    char text[40]{};
    if (!uuid.takePending(lock, text, sizeof(text))) return false;
    if (!device) return publish(owner, text);
    IOLockLock(lock);
    IOService *service = eventService;
    if (service) service->retain();
    IOLockUnlock(lock);
    const int state = updateScreenDisplayUuid(device, service, text);
    if (state >= 0) uuidOnService = state;
    OSSafeReleaseNULL(service);
    IOLog("%s: native touch screen displayUUID updated (%s)\n", driver, text);
    return true;
}

bool TouchScreen::deliver(const NativeOut &out, uint64_t timestampAbs) {
    for (unsigned i = 0; i < out.count; ++i) {
        memcpy(report->getBytesNoCopy(), out.report[i], kScreenReportBytes);
        const IOReturn rc = timestampAbs ? device->handleReportWithTime(timestampAbs, report)
                                         : device->handleReport(report);
        if (rc == kIOReturnOffline) {
            __atomic_add_fetch(&dropped, 1u, __ATOMIC_RELAXED);
            continue;
        }
        __atomic_add_fetch(&sent, 1u, __ATOMIC_RELAXED);
        if (rc != kIOReturnSuccess && __atomic_add_fetch(&errors, 1u, __ATOMIC_RELAXED) <= 5)
            IOLog("%s: native handleReport %#x\n", driver, rc);
    }
    return out.noteCount != 0;
}

bool TouchScreen::update(const NativeContact *contacts, unsigned count, int32_t width, int32_t height, uint64_t timestampAbs) {
    if (!device) return false;
    NativeOut out;
    nativeUpdate(router, contacts, count, width, height, out);
    return deliver(out, timestampAbs);
}

bool TouchScreen::cancel() {
    if (!device) return false;
    NativeOut out;
    nativeCancel(router, out);
    return deliver(out);
}

bool TouchScreen::hold(unsigned count) {
    if (!device) return false;
    NativeOut out;
    nativeHold(router, count, out);
    return deliver(out);
}
