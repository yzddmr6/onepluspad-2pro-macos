// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host fixture for Sm8750HidSensor.h, Sm8750ThermalHid.h and ErhaiPowerHid.h.
#pragma once
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

using UInt32 = uint32_t;
using UInt8 = uint8_t;
typedef uint32_t IOHIDEventType;
using UInt64 = uint64_t;
using SInt32 = int32_t;
using IOFixed = SInt32;
using AbsoluteTime = UInt64;
typedef uint32_t IOOptionBits;
typedef uint32_t IOReturn;
enum { kIOServiceRequired = 1, kIOServiceSynchronous = 2, kIOServiceAsynchronous = 8 };

namespace host_hid {
inline int liveObjects = 0, attachCalls = 0, startCalls = 0, stopCalls = 0, terminateCalls = 0, registered = 0, timerLeaks = 0;
inline int attachFailAt = 0, startFailAt = 0;
inline bool terminateResult = true;
inline IOOptionBits lastTerminate = 0, lastRegister = 0;
inline int32_t batteryValues[3] = {0, 0, 0};
}

class OSObject {
public:
    OSObject() { ++host_hid::liveObjects; }
    virtual ~OSObject() { --host_hid::liveObjects; }
    void retain() { ++refs_; }
    void release() { assert(refs_ > 0); if (--refs_ == 0) { freeObject(); delete this; } }
    int retainCount() const { return refs_; }
    virtual void freeObject() {}
private:
    int refs_ = 1;
};

#define OSDeclareDefaultStructors(name) public: name() = default;
#define OSDefineMetaClassAndStructors(name, base)
#define OSDynamicCast(type, value) dynamic_cast<type *>(value)
#define OSSafeReleaseNULL(value) do { if ((value) != nullptr) { (value)->release(); (value) = nullptr; } } while (0)

class OSBoolean : public OSObject {
    bool value_;
public:
    explicit OSBoolean(bool value) : value_(value) {}
    bool isTrue() const { return value_; }
};
inline OSBoolean kTrueStorage(true), kFalseStorage(false);
inline OSBoolean *const kOSBooleanTrue = &kTrueStorage;
inline OSBoolean *const kOSBooleanFalse = &kFalseStorage;

class OSNumber : public OSObject {
    uint64_t value_;
    unsigned bits_;
public:
    OSNumber(uint64_t value, unsigned bits) : value_(value), bits_(bits) {}
    static OSNumber *withNumber(uint64_t value, unsigned bits) { return new OSNumber(value, bits); }
    unsigned numberOfBits() const { return bits_; }
    uint64_t unsigned64BitValue() const { return value_; }
    uint32_t unsigned32BitValue() const { return uint32_t(value_); }
};

class OSString : public OSObject {
    std::string value_;
public:
    explicit OSString(const char *value) : value_(value ? value : "") {}
    static OSString *withCString(const char *value) { return new OSString(value); }
    const char *getCStringNoCopy() const { return value_.c_str(); }
};

class OSSymbol : public OSString {
public:
    explicit OSSymbol(const char *value) : OSString(value) {}
    static OSSymbol *withCString(const char *value) { return new OSSymbol(value); }
    bool isEqualTo(const char *s) const { return strcmp(getCStringNoCopy(), s ? s : "") == 0; }
};

class OSDictionary : public OSObject {
    std::map<std::string, OSObject *> items_;
public:
    static OSDictionary *withCapacity(unsigned) { return new OSDictionary(); }
    bool setObject(const char *key, OSObject *value) {
        if (!key || !value) return false;
        auto it = items_.find(key);
        if (it != items_.end()) it->second->release();
        value->retain();
        items_[key] = value;
        return true;
    }
    bool setObject(const OSSymbol *key, OSObject *value) { return key && setObject(key->getCStringNoCopy(), value); }
    OSObject *getObject(const char *key) const {
        auto it = items_.find(key ? key : "");
        return it == items_.end() ? nullptr : it->second;
    }
    OSObject *getObject(const OSSymbol *key) const { return key ? getObject(key->getCStringNoCopy()) : nullptr; }
    void removeObject(const OSSymbol *key) { if (key) removeObject(key->getCStringNoCopy()); }
    void removeObject(const char *key) {
        auto it = items_.find(key ? key : "");
        if (it != items_.end()) { it->second->release(); items_.erase(it); }
    }
    ~OSDictionary() override { for (auto &it : items_) it.second->release(); }
};

class OSArray : public OSObject {
    std::vector<OSObject *> items_;
public:
    ~OSArray() override { for (OSObject *o : items_) o->release(); }
    static OSArray *withObjects(const OSObject *const *objects, unsigned count, unsigned = 0) {
        OSArray *a = new OSArray();
        for (unsigned i = 0; i < count; ++i) {
            OSObject *o = const_cast<OSObject *>(objects[i]);
            o->retain();
            a->items_.push_back(o);
        }
        return a;
    }
    unsigned getCount() const { return unsigned(items_.size()); }
    OSObject *getObject(unsigned i) const { return i < items_.size() ? items_[i] : nullptr; }
};

class IOService : public OSObject {
    IOService *provider_ = nullptr;
    std::map<std::string, OSObject *> props_;
public:
    virtual bool init() { return true; }
    virtual void free() {}
    void freeObject() override { free(); }
    virtual bool attach(IOService *provider) {
        ++host_hid::attachCalls;
        if (host_hid::attachFailAt == host_hid::attachCalls) return false;
        provider_ = provider;
        return true;
    }
    virtual void detach(IOService *) { provider_ = nullptr; }
    IOService *getProvider() const { return provider_; }
    virtual bool start(IOService *) { return true; }
    virtual void stop(IOService *) {}
    virtual bool terminate(IOOptionBits options = 0) {
        ++host_hid::terminateCalls;
        host_hid::lastTerminate = options;
        return host_hid::terminateResult;
    }
    virtual void registerService(IOOptionBits options = 0) {
        ++host_hid::registered;
        host_hid::lastRegister = options;
    }
    bool setProperty(const char *key, OSObject *value) {
        if (!key || !value) return false;
        auto it = props_.find(key);
        if (it != props_.end()) it->second->release();
        value->retain();
        props_[key] = value;
        return true;
    }
    OSObject *getProperty(const char *key) const {
        auto it = props_.find(key ? key : "");
        return it == props_.end() ? nullptr : it->second;
    }
    OSObject *copyProperty(const char *key) const {
        OSObject *o = getProperty(key);
        if (o) o->retain();
        return o;
    }
    bool removeProperty(const char *key) {
        auto it = props_.find(key ? key : "");
        if (it == props_.end()) return false;
        it->second->release();
        props_.erase(it);
        return true;
    }
    ~IOService() override { for (auto &it : props_) it.second->release(); }
};

class IOHIDEvent;

class IOHIDEventService : public IOService {
    bool timer_ = false;
public:
    bool start(IOService *provider) override {
        ++host_hid::startCalls;
        if (host_hid::startFailAt == host_hid::startCalls) { timer_ = true; return false; }
        if (!handleStart(provider)) return false;
        OSString *product = getProduct();
        if (product) setProperty("Product", product);
        OSNumber *page = OSNumber::withNumber(getPrimaryUsagePage(), 32);
        OSNumber *usage = OSNumber::withNumber(getPrimaryUsage(), 32);
        if (page) { setProperty("PrimaryUsagePage", page); page->release(); }
        if (usage) { setProperty("PrimaryUsage", usage); usage->release(); }
        OSDictionary *pair = OSDictionary::withCapacity(2);
        OSNumber *p = OSNumber::withNumber(getPrimaryUsagePage(), 32), *u = OSNumber::withNumber(getPrimaryUsage(), 32);
        if (pair && p && u && pair->setObject("DeviceUsagePage", p) && pair->setObject("DeviceUsage", u)) {
            const OSObject *entry = pair;
            OSArray *pairs = OSArray::withObjects(&entry, 1);
            if (pairs) { setProperty("DeviceUsagePairs", pairs); pairs->release(); }
        }
        OSSafeReleaseNULL(u); OSSafeReleaseNULL(p); OSSafeReleaseNULL(pair);
        registerService(kIOServiceAsynchronous);
        return true;
    }
    void stop(IOService *provider) override { ++host_hid::stopCalls; timer_ = false; IOService::stop(provider); }
    virtual bool handleStart(IOService *) { return true; }
    virtual void free() override { if (timer_) ++host_hid::timerLeaks; IOService::free(); }
    virtual OSString *getProduct() { return nullptr; }
    virtual UInt32 getPrimaryUsagePage() { return 0; }
    virtual UInt32 getPrimaryUsage() { return 0; }
    virtual IOHIDEvent *copyEvent(IOHIDEventType, IOHIDEvent *, IOOptionBits) { return nullptr; }
    virtual IOHIDEvent *copyMatchingEvent(OSDictionary *) { return nullptr; }
};

#define OSTypeAlloc(type) (new type())
inline uint64_t mach_absolute_time() { return 1234; }
inline void IOLog(const char *, ...) {}
