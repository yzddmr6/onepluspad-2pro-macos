// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for Sm8750BacklightProperties.h CoreBrightness registry contract.

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace backlight_host_fixture {
inline int liveObjects = 0;
}

class OSObject {
 public:
  OSObject() { ++backlight_host_fixture::liveObjects; }
  virtual ~OSObject() { --backlight_host_fixture::liveObjects; }
  void retain() { ++refs_; }
  void release()
  {
    assert(refs_ > 0);
    if (--refs_ == 0) delete this;
  }

 private:
  int refs_ = 1;
};

#define OSSafeReleaseNULL(inst) \
  do { \
    if ((inst) != nullptr) { \
      (inst)->release(); \
      (inst) = nullptr; \
    } \
  } while (0)

class OSBoolean : public OSObject {
 public:
  explicit OSBoolean(bool v) : value_(v) {}
  bool isTrue() const { return value_; }

 private:
  bool value_;
};

class OSNumber : public OSObject {
 public:
  explicit OSNumber(uint64_t v) : value_(v) {}
  static OSNumber *withNumber(uint64_t v, unsigned) { return new OSNumber(v); }
  uint32_t unsigned32BitValue() const { return uint32_t(value_); }

 private:
  uint64_t value_;
};

class OSData : public OSObject {
 public:
  OSData(const void *bytes, unsigned size)
      : bytes_(static_cast<const uint8_t *>(bytes), static_cast<const uint8_t *>(bytes) + size)
  {
  }
  static OSData *withBytes(const void *bytes, unsigned size) { return new OSData(bytes, size); }
  unsigned getLength() const { return unsigned(bytes_.size()); }
  const void *getBytesNoCopy() const { return bytes_.data(); }

 private:
  std::vector<uint8_t> bytes_;
};

class OSDictionary : public OSObject {
 public:
  static OSDictionary *withCapacity(unsigned) { return new OSDictionary(); }
  ~OSDictionary() override
  {
    for (auto &kv : entries_) kv.second->release();
  }
  bool setObject(const char *key, OSObject *obj)
  {
    auto it = entries_.find(key);
    if (it != entries_.end()) {
      it->second->release();
      entries_.erase(it);
    }
    if (obj) {
      obj->retain();
      entries_[key] = obj;
    }
    return true;
  }
  OSObject *getObject(const char *key) const
  {
    auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : it->second;
  }

 private:
  std::map<std::string, OSObject *> entries_;
};

class IOService : public OSObject {
 public:
  ~IOService() override
  {
    for (auto &kv : props_) kv.second->release();
  }
  bool setProperty(const char *key, OSObject *obj)
  {
    auto it = props_.find(key);
    if (it != props_.end()) {
      it->second->release();
      props_.erase(it);
    }
    if (obj) {
      obj->retain();
      props_[key] = obj;
    }
    return true;
  }
  bool setProperty(const char *key, bool value)
  {
    OSBoolean *b = new OSBoolean(value);
    const bool ok = setProperty(key, b);
    b->release();
    return ok;
  }
  bool setProperty(const char *key, uint64_t value, unsigned bits)
  {
    OSNumber *n = OSNumber::withNumber(value, bits);
    const bool ok = setProperty(key, n);
    n->release();
    return ok;
  }
  OSObject *getProperty(const char *key) const
  {
    auto it = props_.find(key);
    return it == props_.end() ? nullptr : it->second;
  }

 private:
  std::map<std::string, OSObject *> props_;
};

#include "Sm8750BacklightProperties.h"

namespace {

uint32_t expectU32Data(const IOService &svc, const char *key)
{
  auto *data = dynamic_cast<OSData *>(svc.getProperty(key));
  assert(data != nullptr && "expected 4-byte 16.16 OSData property");
  assert(data->getLength() == sizeof(uint32_t));
  uint32_t v = 0;
  std::memcpy(&v, data->getBytesNoCopy(), sizeof v);
  return v;
}

uint32_t expectDictU32(const OSDictionary &dict, const char *key)
{
  auto *num = dynamic_cast<OSNumber *>(dict.getObject(key));
  assert(num != nullptr);
  return num->unsigned32BitValue();
}

void testPublishCalibrationFixedPointContract()
{
  // Erhai panel calibration (display_brightness_config_P_D.xml): 2.19, 195.52, 930.00 nits in 16.16.
  const sm8750backlight::Range erhai{{99u, 2047u}, {143524u, 12813599u, 60948480u}};
  {
    IOService svc;
    assert(sm8750backlight::publishCalibration(svc, erhai));

    // CoreBrightness parses LminProduct, LmidProduct, LmaxProduct and EDRPotentialHeadroom
    // as 4-byte little-endian 16.16 fixed-point OSData (matching Apple silicon backlight nodes).
    assert(expectU32Data(svc, "LminProduct") == erhai.nits[0]);
    assert(expectU32Data(svc, "LmidProduct") == erhai.nits[1]);
    assert(expectU32Data(svc, "LmaxProduct") == erhai.nits[2]);
    assert(expectU32Data(svc, "EDRPotentialHeadroom") == (16u << 16));

    auto *table = dynamic_cast<OSData *>(svc.getProperty("backlight-marketing-table"));
    assert(table != nullptr && table->getLength() == sizeof erhai.nits);
    assert(std::memcmp(table->getBytesNoCopy(), erhai.nits, sizeof erhai.nits) == 0);

    auto *cal = dynamic_cast<OSDictionary *>(svc.getProperty("backlight-calibration-parameters"));
    assert(cal != nullptr);
    assert(expectDictU32(*cal, "lMinProduct") == erhai.nits[0]);
    assert(expectDictU32(*cal, "lMidProduct") == erhai.nits[1]);
    assert(expectDictU32(*cal, "lMaxProduct") == erhai.nits[2]);
    assert(expectDictU32(*cal, "lMinPanel") == erhai.nits[0]);
    assert(expectDictU32(*cal, "lMidPanel") == erhai.nits[1]);
    assert(expectDictU32(*cal, "lMaxPanel") == erhai.nits[2]);

    auto *ctl = dynamic_cast<OSBoolean *>(svc.getProperty("backlight-control"));
    assert(ctl != nullptr && ctl->isTrue());

    assert(sm8750backlight::publish(svc, erhai, 1024u, erhai.nits[1]));
    auto *params = dynamic_cast<OSDictionary *>(svc.getProperty("IODisplayParameters"));
    assert(params != nullptr);
    auto *br = dynamic_cast<OSDictionary *>(params->getObject("brightness"));
    auto *mn = dynamic_cast<OSDictionary *>(params->getObject("BrightnessMilliNits"));
    assert(br != nullptr && mn != nullptr);
    assert(expectDictU32(*br, "min") == 99u && expectDictU32(*br, "max") == 2047u && expectDictU32(*br, "value") == 1024u);
    assert(expectDictU32(*mn, "min") == 2190u && expectDictU32(*mn, "max") == 930000u && expectDictU32(*mn, "value") == 195520u);
  }
  assert(backlight_host_fixture::liveObjects == 0);
}

}  // namespace

int main()
{
  testPublishCalibrationFixedPointContract();
  std::printf("backlight-properties: ok\n");
  return 0;
}
