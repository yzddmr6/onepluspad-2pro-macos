// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests: literal Product/key/unit/ABI matrix, real service classes, callbacks, registration and rollback.
#include "hid_sensor_fixture.h"
#include <Sm8750HidSensor.h>
#include "Sm8750ThermalHid.h"
#include "ErhaiPowerHid.h"

using namespace sm8750_hid;

static int lastKind;
static IOFixed lastFixed;
static uint32_t lastPowerType, lastPowerSub;
IOHIDEvent *IOHIDEvent::temperatureEvent(AbsoluteTime, IOFixed value, IOOptionBits)
{
    lastKind = kIOHIDEventTypeTemperature;
    lastFixed = value;
    lastPowerType = lastPowerSub = 0;
    return new IOHIDEvent();
}
IOHIDEvent *IOHIDEvent::powerEvent(AbsoluteTime, int64_t measurement, IOHIDPowerType type, IOHIDPowerSubType sub, IOOptionBits)
{
    lastKind = kIOHIDEventTypePower;
    lastFixed = IOFixed(measurement);
    lastPowerType = type;
    lastPowerSub = sub;
    return new IOHIDEvent();
}

namespace erhaipower {
bool batteryReading(ReadingField field, int32_t *value)
{
    if (!value || unsigned(field) > ReadingVoltage) return false;
    *value = host_hid::batteryValues[field];
    return true;
}
}

static void setNumber(IOService &owner, const char *key, int32_t raw)
{
    OSNumber *n = OSNumber::withNumber(uint64_t(int64_t(raw)), 32);
    assert(n && owner.setProperty(key, n));
    n->release();
}

static void checkPair(IOService *service, uint32_t page, uint32_t usage)
{
    OSArray *pairs = dynamic_cast<OSArray *>(service->getProperty("DeviceUsagePairs"));
    assert(pairs && pairs->getCount() == 1);
    OSDictionary *pair = dynamic_cast<OSDictionary *>(pairs->getObject(0));
    OSNumber *p = pair ? dynamic_cast<OSNumber *>(pair->getObject("DeviceUsagePage")) : nullptr;
    OSNumber *u = pair ? dynamic_cast<OSNumber *>(pair->getObject("DeviceUsage")) : nullptr;
    assert(p && u && p->unsigned32BitValue() == page && u->unsigned32BitValue() == usage);
    OSNumber *pp = dynamic_cast<OSNumber *>(service->getProperty("PrimaryUsagePage"));
    OSNumber *pu = dynamic_cast<OSNumber *>(service->getProperty("PrimaryUsage"));
    assert(pp && pu && pp->unsigned32BitValue() == page && pu->unsigned32BitValue() == usage);
}

struct ThermalExpect {
    const char *product, *key;
    int32_t raw;
    IOFixed fixed;
    int32_t negativeRaw;
    IOFixed negativeFixed;
};

static void testThermal()
{
    const int live0 = host_hid::liveObjects;
    const ThermalExpect expect[] = {
        {"eACC MTR Temp Sensor0", "cpu0-temp-deci-c", 407, 2667315, -50, -327680},
        {"pACC MTR Temp Sensor0", "cpu1-temp-deci-c", 389, 2549350, -50, -327680},
        {"GPU MTR Temp Sensor0", "gpu-temp-deci-c", 373, 2444493, -50, -327680},
    };
    assert(sizeof(expect) / sizeof(expect[0]) == 3);
    assert(sizeof(sm8750thermal::kThermalHidSensors) / sizeof(sm8750thermal::kThermalHidSensors[0]) == 3);
    for (const ThermalExpect &e : expect) {
        IOService owner;
        const Sensor *found = nullptr;
        unsigned matches = 0;
        for (const Sensor &s : sm8750thermal::kThermalHidSensors)
            if (strcmp(s.product, e.product) == 0) { found = &s; ++matches; }
        assert(matches == 1 && found && strcmp(found->key, e.key) == 0 &&
               found->quantity == Quantity::Temperature && found->divisor == 10);
        setNumber(owner, e.key, e.raw);
        Sm8750ThermalHidService *service = OSTypeAlloc(Sm8750ThermalHidService);
        assert(service && service->configure(found, sm8750thermal::readHid, &owner));
        const int reg = host_hid::registered;
        assert(service->attach(&owner) && service->start(&owner));
        assert(host_hid::registered == reg + 1 && host_hid::lastRegister == kIOServiceAsynchronous);
        OSString *product = dynamic_cast<OSString *>(service->getProperty("Product"));
        assert(product && strcmp(product->getCStringNoCopy(), e.product) == 0);
        checkPair(service, 0xff00, 5);
        IOHIDEvent *ev = service->copyEvent(kIOHIDEventTypeTemperature, nullptr, 0);
        assert(ev && lastKind == 15 && lastFixed == e.fixed && lastPowerType == 0 && lastPowerSub == 0);
        ev->release();
        ev = static_cast<IOHIDEventService *>(service)->copyMatchingEvent(nullptr);
        assert(ev && lastKind == 15 && lastFixed == e.fixed);
        ev->release();
        assert(service->copyEvent(kIOHIDEventTypePower, nullptr, 0) == nullptr);
        setNumber(owner, e.key, e.negativeRaw);
        ev = service->copyEvent(kIOHIDEventTypeTemperature, nullptr, 0);
        assert(ev && lastFixed == e.negativeFixed);
        ev->release();
        assert(owner.removeProperty(e.key));
        assert(service->copyEvent(kIOHIDEventTypeTemperature, nullptr, 0) == nullptr);
        service->stop(&owner);
        service->release();
    }
    assert(host_hid::liveObjects == live0);
}

struct BatteryExpect {
    const char *product;
    erhaipower::ReadingField field;
    const char *key;
    Quantity quantity;
    uint32_t page, usage, powerType;
    int32_t raw;
    IOFixed fixed;
    int32_t raw2;
    IOFixed fixed2;
};

static void testBattery()
{
    const int live0 = host_hid::liveObjects;
    const BatteryExpect expect[] = {
        {"gas gauge battery", erhaipower::ReadingTemperature, "Temperature", Quantity::Temperature, 0xff00, 5, 0, 2500, 1638400, -50, -32768},
        {"Battery Current", erhaipower::ReadingCurrent, "InstantAmperage", Quantity::Current, 0xff08, 2, 1, 825, 54067, -1423, -93258},
        {"Battery Voltage", erhaipower::ReadingVoltage, "Voltage", Quantity::Voltage, 0xff08, 3, 2, 3889, 254870, 0, 0},
    };
    assert(sizeof(erhaipower::kBatteryHidSensors) / sizeof(erhaipower::kBatteryHidSensors[0]) == 3);
    for (const BatteryExpect &e : expect) {
        IOService owner;
        const Sensor *found = nullptr;
        unsigned matches = 0;
        for (const Sensor &s : erhaipower::kBatteryHidSensors)
            if (strcmp(s.product, e.product) == 0) { found = &s; ++matches; }
        assert(matches == 1 && found && strcmp(found->key, e.key) == 0 &&
               strcmp(e.key, erhaipower::batteryReadingKey(e.field)) == 0 &&
               found->quantity == e.quantity && found->divisor == (e.quantity == Quantity::Temperature ? 100 : 1000));
        host_hid::batteryValues[e.field] = e.raw;
        ErhaiPowerHidService *service = OSTypeAlloc(ErhaiPowerHidService);
        assert(service && service->configure(found, erhaipower::readBatteryHid, nullptr));
        assert(service->attach(&owner) && service->start(&owner));
        OSString *product = dynamic_cast<OSString *>(service->getProperty("Product"));
        assert(product && strcmp(product->getCStringNoCopy(), e.product) == 0);
        checkPair(service, e.page, e.usage);
        const IOHIDEventType type = e.quantity == Quantity::Temperature ? kIOHIDEventTypeTemperature : kIOHIDEventTypePower;
        IOHIDEvent *ev = service->copyEvent(type, nullptr, 0);
        assert(ev && lastKind == int(type) && lastFixed == e.fixed && lastPowerType == e.powerType && lastPowerSub == 0);
        ev->release();
        if (e.raw2 != 0) {
            host_hid::batteryValues[e.field] = e.raw2;
            ev = static_cast<IOHIDEventService *>(service)->copyMatchingEvent(nullptr);
            assert(ev && lastKind == int(type) && lastFixed == e.fixed2 && lastPowerType == e.powerType && lastPowerSub == 0);
            ev->release();
        }
        assert(service->copyEvent(e.quantity == Quantity::Temperature ? kIOHIDEventTypePower : kIOHIDEventTypeTemperature, nullptr, 0) == nullptr);
        service->stop(&owner);
        service->release();
    }
    assert(host_hid::liveObjects == live0);
}

static void testLifecycle()
{
    IOService owner;
    const int live0 = host_hid::liveObjects;
    Sm8750ThermalHidService *slots[3] = {};
    host_hid::attachCalls = host_hid::startCalls = host_hid::stopCalls = host_hid::terminateCalls = 0;
    host_hid::attachFailAt = 2;
    host_hid::startFailAt = 0;
    host_hid::terminateResult = true;
    assert(!sm8750_hid::start(&owner, slots, sm8750thermal::kThermalHidSensors, sm8750thermal::readHid, &owner, "test"));
    assert(!slots[0] && !slots[1] && !slots[2]);
    assert(host_hid::terminateCalls == 1 && host_hid::lastTerminate == kIOServiceSynchronous);
    assert(host_hid::stopCalls == 0);

    host_hid::attachCalls = host_hid::startCalls = host_hid::stopCalls = host_hid::terminateCalls = 0;
    host_hid::attachFailAt = 0;
    host_hid::startFailAt = 2;
    assert(!sm8750_hid::start(&owner, slots, sm8750thermal::kThermalHidSensors, sm8750thermal::readHid, &owner, "test"));
    assert(!slots[0] && !slots[1] && !slots[2]);
    assert(host_hid::stopCalls == 1 && host_hid::terminateCalls == 1 && host_hid::lastTerminate == kIOServiceSynchronous);

    host_hid::attachCalls = host_hid::startCalls = host_hid::stopCalls = host_hid::terminateCalls = 0;
    host_hid::attachFailAt = 0;
    host_hid::startFailAt = 0;
    host_hid::terminateResult = false;
    assert(sm8750_hid::start(&owner, slots, sm8750thermal::kThermalHidSensors, sm8750thermal::readHid, &owner, "test"));
    assert(slots[0] && slots[1] && slots[2]);
    sm8750_hid::stop(slots, "test");
    assert(!slots[0] && !slots[1] && !slots[2]);
    assert(host_hid::terminateCalls == 3 && host_hid::lastTerminate == kIOServiceSynchronous);
    assert(host_hid::liveObjects == live0 && host_hid::timerLeaks == 0);
}

int main()
{
    testThermal();
    testBattery();
    testLifecycle();
    puts("PASS HID sensor service host");
    return 0;
}
