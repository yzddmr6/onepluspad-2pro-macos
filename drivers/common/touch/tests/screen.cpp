// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "TouchScreen.h"

using namespace sm8750touch;

#define CHECK(c) do { if (!(c)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

static constexpr char kFirst[] = "4F4C4544-0000-4000-8000-000000000001", kSecond[] = "4F4C4544-0000-4000-8000-000000000002";

struct Driver {
    IOService service{"Driver"};
    TouchScreen screen{"Driver", "Panel", "Serial"};
    int adopted = 0;
    static bool published(void *target, void *, IOService *service, IONotifier *) {
        auto *self = static_cast<Driver *>(target);
        self->adopted += self->screen.adopt(service);
        return true;
    }
};

static std::string text(IOService *service, const char *key) {
    const OSString *s = OSDynamicCast(OSString, service->getProperty(key));
    return s ? s->getCStringNoCopy() : "";
}
template <class T, class V> static bool gives(T *made, V value) {
    bool ok;
    if constexpr (std::is_same_v<T, OSString>) ok = std::string(made->getCStringNoCopy()) == value;
    else ok = made->unsigned32BitValue() == value;
    made->release();
    return ok;
}

int main() {
    const int objects = host_iokit::liveObjects;
    {
        Driver d;
        TouchScreen &s = d.screen;
        CHECK(s.open(Driver::published, &d));
        const NativeContact tap{3, false, 0, 99};

        // No display, no screen: touches go nowhere.
        CHECK(!s.sync(&d.service) && !s.device && !s.update(&tap, 1, 100, 100) && !s.cancel() && host_hid::reports.empty());

        // A screen that does not start is let go; the next UUID tries again.
        IOService display("NativeGopDisplay");
        CHECK(!s.displayed(&display));
        display.setProperty("IOMFBUUID", kFirst);
        host_hid::failStart = true;
        CHECK(s.displayed(&display) && !s.sync(&d.service) && !s.device && !host_hid::attached);
        host_hid::failStart = false;
        CHECK(s.displayed(&display) && s.sync(&d.service) && s.device && host_hid::registered == 1);
        CHECK(s.device->getProvider() == &d.service && text(s.device, "displayUUID") == kFirst);
        for (const char *key : {"Built-In", "DisplayIntegrated", "DigitizerCollectionDispatch"})
            CHECK(OSDynamicCast(OSBoolean, s.device->getProperty(key))->isTrue());
        CHECK(!s.displayed(&display) && !s.sync(&d.service));
        CHECK(gives(s.device->newProductString(), "Panel") && gives(s.device->newSerialNumberString(), "Serial"));
        CHECK(gives(s.device->newVendorIDNumber(), kScreenVendorId) && gives(s.device->newProductIDNumber(), kScreenProductId));
        CHECK(gives(s.device->newPrimaryUsagePageNumber(), 0x0du) && gives(s.device->newPrimaryUsageNumber(), 4u));
        IOMemoryDescriptor *descriptor = nullptr;
        CHECK(s.device->newReportDescriptor(&descriptor) == kIOReturnSuccess);
        CHECK(static_cast<IOBufferMemoryDescriptor *>(descriptor)->bytes.size() == kScreenDescriptor.length);
        descriptor->release();

        // Another device's event service is not ours; ours has the UUID when its publication returns.
        IOService foreign("IOHIDEventDriver"), interface("IOHIDInterface"), event("IOHIDEventService");
        foreign.setProvider(&d.service);
        CHECK(!s.adopt(&foreign) && !s.eventService && text(&foreign, "displayUUID").empty());
        interface.setProvider(s.device);
        event.setProvider(&interface);
        event.setProperty("DisplayIntegrated", kOSBooleanTrue);
        event.setProperty("Built-In", kOSBooleanFalse);
        event.setProperty("PrimaryUsage", OSNumber::withNumber(4, 32));
        event.getProperty("PrimaryUsage")->release();
        host_iokit::publishService(&event);
        CHECK(d.adopted == 1 && s.eventService == &event && text(&event, "displayUUID") == kFirst);
        CHECK(s.uuidOnService == 1 && s.displayIntegrated == 1 && s.builtIn == 0 && s.collection == -1 && s.usage == 4 && !s.usagePage);
        CHECK(std::string(s.eventDriver) == "IOHIDEventService");

        // Another panel's UUID reaches both without a second screen.
        const auto *device = s.device;
        display.setProperty("IOMFBUUID", kSecond);
        CHECK(s.displayed(&display) && s.sync(&d.service) && s.device == device && host_hid::registered == 1);
        CHECK(text(s.device, "displayUUID") == kSecond && text(&event, "displayUUID") == kSecond && s.uuidOnService == 1);

        // A finger down in the panel's corner; a frame that moves nothing is still sent, but changes no counter the driver publishes.
        CHECK(s.update(&tap, 1, 100, 100) && s.sent == 1 && s.router.downs == 1);
        const auto &r = host_hid::reports.back();
        CHECK(r.size() == kScreenReportBytes && r[0] == 1 && r[1] == 7 && r[2] == 1 && !r[3] && !r[4] && r[5] == 0xff && r[6] == 0x7f);
        CHECK(host_hid::reportTimes.back() == 0);
        // Non-zero IRQ timestamp forwards via handleReportWithTime() and preserves sub-pixel scaling.
        const NativeContact sub{3, false, 5, 995};
        CHECK(!s.update(&sub, 1, 1000, 1000, 0x123456789ULL) && s.sent == 2);
        CHECK(host_hid::reportTimes.back() == 0x123456789ULL);
        const auto &rs = host_hid::reports.back();
        const uint16_t sx = uint16_t(rs[3] | (rs[4] << 8));
        const uint16_t sy = uint16_t(rs[5] | (rs[6] << 8));
        CHECK(sx == screenScale(5, 1000) && sy == screenScale(995, 1000));
        CHECK(!s.update(&tap, 1, 100, 100) && s.sent == 3);
        host_hid::result = kIOReturnOffline;
        CHECK(!s.update(&tap, 1, 100, 100) && s.sent == 3 && s.dropped == 1 && !s.errors);
        host_hid::result = kIOReturnNoMemory;
        CHECK(!s.update(&tap, 1, 100, 100) && s.sent == 4 && s.errors == 1);
        host_hid::result = kIOReturnSuccess;

        // The HID family may start its event service again.
        IOService next("IOHIDEventService");
        next.setProvider(&interface);
        CHECK(s.adopt(&next) && s.eventService == &next && event.retainCount() == 1 && text(&next, "displayUUID") == kSecond);

        // Closing under a finger cancels it before the screen goes.
        const size_t before = host_hid::reports.size();
        s.close();
        CHECK(host_hid::reports.size() == before + 2 && host_hid::reportsAtTerminate == before + 2 && host_hid::terminated == 1);
        CHECK(host_hid::reports[before][1] == 0xf && !s.device && !s.eventService && !s.lock);
        CHECK(next.retainCount() == 1);
        s.close();
        host_iokit::publishService(&event);
        CHECK(d.adopted == 1);
        host_iokit::reset();
    }
    CHECK(host_iokit::liveObjects == objects && !host_iokit::liveLocks && !host_iokit::liveNotifiers);
    puts("touch screen: published, renamed, fed and closed");
}
