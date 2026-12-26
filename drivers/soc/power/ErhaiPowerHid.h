// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <BatteryReadings.h>
#include <Sm8750HidSensor.h>
namespace erhaipower {
inline bool readBatteryHid(void *, const sm8750_hid::Sensor &sensor, int32_t *raw) {
    const ReadingField field = sensor.quantity == sm8750_hid::Quantity::Temperature ? ReadingTemperature : sensor.quantity == sm8750_hid::Quantity::Current ? ReadingCurrent : ReadingVoltage;
    return batteryReading(field, raw);
}
// 0xff08 current/voltage are the battery gauge's readings, not power-rail sensors.
inline constexpr sm8750_hid::Sensor kBatteryHidSensors[] = {
    {"gas gauge battery", kBatteryTemperatureKey, sm8750_hid::Quantity::Temperature, 100},
    {"Battery Current", batteryReadingKey(ReadingCurrent), sm8750_hid::Quantity::Current, 1000},
    {"Battery Voltage", batteryReadingKey(ReadingVoltage), sm8750_hid::Quantity::Voltage, 1000},
};
}
class ErhaiPowerHidService : public IOHIDEventService {
    OSDeclareDefaultStructors(ErhaiPowerHidService)
    sm8750_hid::State state_;
protected:
    void free() override { state_.reset(); IOHIDEventService::free(); }
    bool handleStart(IOService *provider) override { return IOHIDEventService::handleStart(provider) && state_.started(this); }
    OSString *getProduct() override { return state_.product(); }
    UInt32 getPrimaryUsagePage() override { return state_.page(); }
    UInt32 getPrimaryUsage() override { return state_.usage(); }
    IOHIDEvent *copyMatchingEvent(OSDictionary *) override { return state_.matching(); }
public:
    bool configure(const sm8750_hid::Sensor *sensor, sm8750_hid::ReadFn read, void *context) { return init() && state_.configure(sensor, read, context); }
    IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *, IOOptionBits) override { return state_.event(type); }
};
OSDefineMetaClassAndStructors(ErhaiPowerHidService, IOHIDEventService)
