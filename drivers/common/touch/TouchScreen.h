// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel as macOS takes it: a HID touch screen, the event service the HID family starts on it, and the display's UUID on both.
// HID integration derived from ErhaiTouch, copyright 2026 Leo Zhang and macOS-DroidVM contributors.
// Origin: lenzhang/UniXNU-xiaomipad8pro@ba3f4c833e93e47a319d8a6668f6b2baf06d4311 (package/PianoTouch/PianoTouch.cpp).
#pragma once
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IONotifier.h>
#include <IOKit/hid/IOHIDDevice.h>
#include "TouchDisplaySync.h"
#include "TouchNative.h"
#include "TouchScreenHid.h"

// Standard HID Digitizer / Touch Screen (TouchScreenHid.h) for macOS 27.3's direct-touch stack.
class Sm8750TouchScreen : public IOHIDDevice {
    OSDeclareDefaultStructors(Sm8750TouchScreen)
public:
    const char *product = nullptr, *serial = nullptr;   // set before start()
    IOReturn newReportDescriptor(IOMemoryDescriptor **d) const override;
    OSString *newTransportString() const override;
    OSString *newManufacturerString() const override;
    OSString *newProductString() const override;
    OSString *newSerialNumberString() const override;
    OSNumber *newVendorIDNumber() const override;
    OSNumber *newProductIDNumber() const override;
    OSNumber *newLocationIDNumber() const override;
    OSNumber *newPrimaryUsagePageNumber() const override;
    OSNumber *newPrimaryUsageNumber() const override;
};

namespace sm8750touch {

// The driver's thread publishes, updates and closes; adopt() and displayed() run on notification threads.
struct TouchScreen {
    const char *driver, *product, *serial;
    IOBufferMemoryDescriptor *report = nullptr;
    Sm8750TouchScreen *device = nullptr;
    IOService *eventService = nullptr;
    IONotifier *eventPublished = nullptr;
    IOLock *lock = nullptr;   // device, eventService and uuid
    NativeRouter router{};
    volatile uint32_t sent = 0, errors = 0, dropped = 0;
    // What the event service says of itself, -1 where it does not.
    const char *volatile eventDriver = "none";
    volatile int32_t displayIntegrated = -1, builtIn = -1, collection = -1, uuidOnService = -1;
    volatile uint32_t usagePage = 0, usage = 0;
    DisplayUuidLatch uuid{};

    // `handler` gets `target` and every HID event service, and passes the service to adopt().
    bool open(IOServiceMatchingNotificationHandler handler, void *target);
    void close();
    // True where the owner's published properties are out of date.
    bool adopt(IOService *service);
    bool sync(IOService *owner);
    bool update(const NativeContact *contacts, unsigned count, int32_t width, int32_t height, uint64_t timestampAbs = 0);
    bool cancel();
    bool hold(unsigned count);
    // A display's UUID, true: the driver's thread must call sync().
    bool displayed(IOService *display) { return uuid.record(display, lock, &device); }

private:
    bool publish(IOService *owner, const char *text);
    bool deliver(const NativeOut &out, uint64_t timestampAbs = 0);
};

}  // namespace sm8750touch
