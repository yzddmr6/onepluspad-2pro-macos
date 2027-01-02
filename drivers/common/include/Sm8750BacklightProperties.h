// SPDX-License-Identifier: BSD-2-Clause-Patent
// The registry properties by which CoreBrightness and WindowServer take a service for the built-in display's backlight.
// CoreBrightness interface adapted from Leo Zhang's ErhaiBacklight, lenzhang/UniXNU-xiaomipad8pro
// 3365412ecd7bfe63fd7a7c83e309a25c8bec6119.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>

namespace sm8750backlight {

// The least and greatest level, and the nits (16.16) of the least, the middle and the greatest.
struct Range {
  uint32_t level[2], nits[3];
};

class NativeProperties {
 public:
  explicit NativeProperties(IOService &service) : service_(service), fields_(OSDictionary::withCapacity(6)) {}
  ~NativeProperties() { OSSafeReleaseNULL(fields_); }

  bool range(const char *key, uint32_t min, uint32_t max, uint32_t value)
  {
    OSDictionary *range = OSDictionary::withCapacity(3);
    const bool ok = fields_ && range && put(range, "min", min) && put(range, "max", max)
        && put(range, "value", value) && fields_->setObject(key, range);
    OSSafeReleaseNULL(range);
    return ok;
  }
  bool number(const char *key, uint32_t value) { return put(fields_, key, value); }
  bool data(const char *key, const void *bytes, unsigned size)
  {
    OSData *data = OSData::withBytes(bytes, size);
    const bool ok = data && service_.setProperty(key, data);
    OSSafeReleaseNULL(data);
    return ok;
  }
  bool commit(const char *key) { return fields_ && service_.setProperty(key, fields_); }

 private:
  static bool put(OSDictionary *dict, const char *key, uint32_t value)
  {
    OSNumber *number = OSNumber::withNumber(uint64_t(value), 32);
    const bool ok = dict && number && dict->setObject(key, number);
    OSSafeReleaseNULL(number);
    return ok;
  }
  IOService &service_;
  OSDictionary *fields_;
};

inline uint32_t milli(uint32_t fixed) { return (uint64_t(fixed) * 1000 + 32768) >> 16; }

// The brightness now: 0 while the light is off.
inline bool publish(IOService &service, const Range &r, uint32_t level, uint32_t nits)
{
  NativeProperties params(service);
  return params.range("brightness", r.level[0], r.level[1], level) &&
         params.range("BrightnessMilliNits", milli(r.nits[0]), milli(r.nits[2]), milli(nits)) && params.commit("IODisplayParameters");
}
// No force-brightness-control, as on the Apple silicon backlight nodes: brightness arrives with the swap (ErhaiBacklightNits), and
// WindowServer's sandbox allows brightness-nits only on AppleARMBacklight.
// CoreBrightness reads LminProduct, LmidProduct, LmaxProduct and EDRPotentialHeadroom as 4-byte 16.16 fixed-point OSData, matching
// Apple silicon built-in backlight nodes (EDRPotentialHeadroom = 16.0x; CoreBrightness bounds live headroom by PanelMax / sdrNits).
inline bool publishCalibration(IOService &service, const Range &r)
{
  NativeProperties props(service);
  constexpr uint32_t kEdrPotentialHeadroom = 16u << 16;
  return props.number("lMinProduct", r.nits[0]) && props.number("lMidProduct", r.nits[1]) && props.number("lMaxProduct", r.nits[2]) &&
         props.number("lMinPanel", r.nits[0]) && props.number("lMidPanel", r.nits[1]) && props.number("lMaxPanel", r.nits[2]) &&
         props.commit("backlight-calibration-parameters") && props.data("backlight-marketing-table", r.nits, sizeof r.nits) &&
         props.data("LmaxProduct", &r.nits[2], sizeof r.nits[2]) && props.data("LminProduct", &r.nits[0], sizeof r.nits[0]) &&
         props.data("LmidProduct", &r.nits[1], sizeof r.nits[1]) &&
         props.data("EDRPotentialHeadroom", &kEdrPotentialHeadroom, sizeof kEdrPotentialHeadroom) &&
         service.setProperty("backlight-control", true);
}

}  // namespace sm8750backlight
