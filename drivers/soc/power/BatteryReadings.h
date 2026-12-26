// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
namespace erhaipower {
enum ReadingField : uint8_t { ReadingTemperature, ReadingCurrent, ReadingVoltage };
inline constexpr const char *kBatteryTemperatureKey = "Temperature";
inline constexpr const char *kBatteryCurrentKey = "InstantAmperage";
inline constexpr const char *kBatteryVoltageKey = "Voltage";
inline constexpr const char *kBatteryAmperageKey = "Amperage";
inline constexpr const char *kBatteryAverageCurrentKey = "AverageCurrent";
inline constexpr const char *kBatteryVirtualTemperatureKey = "VirtualTemperature";
inline constexpr const char *batteryReadingKey(ReadingField field) { return field == ReadingTemperature ? kBatteryTemperatureKey : field == ReadingCurrent ? kBatteryCurrentKey : kBatteryVoltageKey; }
bool batteryReading(ReadingField field, int32_t *value);
}
