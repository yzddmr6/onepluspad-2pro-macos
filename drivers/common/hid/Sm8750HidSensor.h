// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/hidevent/IOHIDEventService.h>
#include <IOKit/hid/IOHIDEvent.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
namespace sm8750_hid {
enum class Quantity : uint8_t { Temperature, Current, Voltage };
struct Sensor { const char *product; const char *key; Quantity quantity; uint16_t divisor; };
inline uint32_t page(Quantity q) { return q == Quantity::Temperature ? 0xff00u : 0xff08u; }
inline uint32_t usage(Quantity q) { return q == Quantity::Temperature ? 5u : q == Quantity::Current ? 2u : 3u; }
inline IOHIDEventType eventType(Quantity q) { return q == Quantity::Temperature ? kIOHIDEventTypeTemperature : kIOHIDEventTypePower; }
inline uint32_t powerType(Quantity q) { return q == Quantity::Current ? 1u : q == Quantity::Voltage ? 2u : 0u; }
inline IOFixed fixed(int32_t raw, uint16_t divisor) {
    const int64_t scaled = int64_t(raw) * 65536, half = divisor / 2;
    return IOFixed(scaled >= 0 ? (scaled + half) / divisor : (scaled - half) / divisor);
}
inline bool readProperty(IOService *source, const char *key, int32_t *raw) {
    OSObject *object = source && key ? source->copyProperty(key) : nullptr;
    OSNumber *number = OSDynamicCast(OSNumber, object);
    const bool ok = number != nullptr; if (ok) *raw = int32_t(number->unsigned32BitValue());
    OSSafeReleaseNULL(object); return ok;
}
inline IOHIDEvent *makeEvent(const Sensor &sensor, int32_t raw) {
    const IOFixed value = fixed(raw, sensor.divisor); const uint64_t now = mach_absolute_time();
    return sensor.quantity == Quantity::Temperature ? IOHIDEvent::temperatureEvent(now, value) : IOHIDEvent::powerEvent(now, int64_t(value), powerType(sensor.quantity), 0); // subType 0: Apple selects among sensors of one quantity; each service here has one
}
using ReadFn = bool (*)(void *context, const Sensor &sensor, int32_t *raw);
class State {
    const Sensor *sensor_ = nullptr;
    ReadFn read_ = nullptr;
    void *context_ = nullptr;
    OSString *product_ = nullptr;
public:
    bool configure(const Sensor *sensor, ReadFn read, void *context) {
        if (!sensor || !read || !(product_ = OSString::withCString(sensor->product))) return false;
        sensor_ = sensor; read_ = read; context_ = context; return true;
    }
    void reset() { OSSafeReleaseNULL(product_); sensor_ = nullptr; read_ = nullptr; context_ = nullptr; }
    OSString *product() { return product_; }
    UInt32 page() const { return sensor_ ? sm8750_hid::page(sensor_->quantity) : 0; }
    UInt32 usage() const { return sensor_ ? sm8750_hid::usage(sensor_->quantity) : 0; }
    IOHIDEvent *event(IOHIDEventType type) {
        int32_t raw = 0;
        return sensor_ && type == eventType(sensor_->quantity) && read_(context_, *sensor_, &raw) ? makeEvent(*sensor_, raw) : nullptr;
    }
    IOHIDEvent *matching() { return sensor_ ? event(eventType(sensor_->quantity)) : nullptr; }
    bool started(IOHIDEventService *owner) const { return owner->setProperty("HIDServiceSupport", kOSBooleanTrue) && owner->setProperty("Built-In", kOSBooleanTrue); }
};
template <class Service, unsigned N> inline bool start(IOService *owner, Service *slots[N], const Sensor (&sensors)[N], ReadFn read, void *context, const char *who) {
    for (unsigned i = 0; i < N; ++i) {
        Service *s = OSTypeAlloc(Service);
        const bool attached = s && s->configure(&sensors[i], read, context) && s->attach(owner);
        if (attached && s->start(owner)) { slots[i] = s; continue; }
        if (attached) { s->stop(owner); s->detach(owner); }
        if (s) s->release();
        IOLog("%s: HID sensor %s failed\n", who, sensors[i].product);
        for (unsigned j = i; j > 0; --j) {
            Service *old = slots[j - 1]; slots[j - 1] = nullptr;
            if (old && !old->terminate(kIOServiceSynchronous)) IOLog("%s: HID sensor teardown failed\n", who);
            if (old) old->release();
        }
        return false;
    }
    return true;
}
template <class Service, unsigned N> inline void stop(Service *(&slots)[N], const char *who) {
    for (Service *&s : slots) {
        if (!s) continue;
        if (!s->terminate(kIOServiceSynchronous)) IOLog("%s: HID sensor terminate failed\n", who);
        s->release(); s = nullptr;
    }
}
}
