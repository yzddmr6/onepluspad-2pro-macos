// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Sm8750HidSensor.h>
namespace sm8750thermal {
inline constexpr const char *kCpuTempKeys[2] = {"cpu0-temp-deci-c", "cpu1-temp-deci-c"};
inline constexpr const char *kGpuTempKey = "gpu-temp-deci-c";
inline bool readHid(void *context, const sm8750_hid::Sensor &sensor, int32_t *raw) { return sm8750_hid::readProperty(static_cast<IOService *>(context), sensor.key, raw); }
inline constexpr sm8750_hid::Sensor kThermalHidSensors[] = {
    {"eACC MTR Temp Sensor0", kCpuTempKeys[0], sm8750_hid::Quantity::Temperature, 10},
    {"pACC MTR Temp Sensor0", kCpuTempKeys[1], sm8750_hid::Quantity::Temperature, 10},
    {"GPU MTR Temp Sensor0", kGpuTempKey, sm8750_hid::Quantity::Temperature, 10},
};
}
class Sm8750ThermalHidService : public IOHIDEventService {
    OSDeclareDefaultStructors(Sm8750ThermalHidService)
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
OSDefineMetaClassAndStructors(Sm8750ThermalHidService, IOHIDEventService)
