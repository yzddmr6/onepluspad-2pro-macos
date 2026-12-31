// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal host fixture for Sm8750DisplayFollow.h unit tests (IOKit publish/interest + locks).
#ifndef DISPLAY_FOLLOW_HOST_FIXTURE_H
#define DISPLAY_FOLLOW_HOST_FIXTURE_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

using IOReturn = int;
using UInt32 = uint32_t;
using vm_size_t = size_t;

// XNU IOKit/IOReturn.h (iokit_common_err(0x2c7)) and IOKit/IOMessage.h (iokit_common_msg(0x010), iokit_common_msg(0x130)).
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnUnsupported = static_cast<IOReturn>(0xe00002c7u);
constexpr UInt32 kIOMessageServiceIsTerminated = 0xe0000010u;
constexpr UInt32 kIOMessageServicePropertyChange = 0xe0000130u;

class OSSymbol {};
inline OSSymbol gIOPublishNotificationObj;
inline OSSymbol gIOFirstPublishNotificationObj;
inline OSSymbol gIOGeneralInterestObj;
inline const OSSymbol *gIOPublishNotification = &gIOPublishNotificationObj;
inline const OSSymbol *gIOFirstPublishNotification = &gIOFirstPublishNotificationObj;
inline const OSSymbol *gIOGeneralInterest = &gIOGeneralInterestObj;

struct IOLock {
	int held = 0;
	bool freed = false;
};

namespace host_iokit {
inline int liveLocks = 0;
inline int liveObjects = 0;
inline int liveNotifiers = 0;
inline bool failMatching = false;
inline bool failInterest = false;
inline void (*onInterestRemove)() = nullptr;
inline void (*onPowerCopy)() = nullptr;
}

inline IOLock *
IOLockAlloc()
{
	++host_iokit::liveLocks;
	return new IOLock{};
}

inline void
IOLockFree(IOLock *lock)
{
	assert(lock != nullptr && !lock->freed && lock->held == 0);
	lock->freed = true;
	--host_iokit::liveLocks;
	delete lock;
}

inline void
IOLockLock(IOLock *lock)
{
	assert(lock != nullptr && !lock->freed && lock->held == 0);
	lock->held = 1;
}

inline void
IOLockUnlock(IOLock *lock)
{
	assert(lock != nullptr && !lock->freed && lock->held == 1);
	lock->held = 0;
}

class OSObject {
public:
	OSObject() { ++host_iokit::liveObjects; }
	virtual ~OSObject() { --host_iokit::liveObjects; }
	void retain() { ++refs_; }
	void release()
	{
		assert(refs_ > 0);
		if (--refs_ == 0) {
			delete this;
		}
	}
	int retainCount() const { return refs_; }

private:
	int refs_ = 1;
};

#define OSDynamicCast(type, inst) dynamic_cast<type *>(inst)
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
	explicit OSNumber(uint32_t v) : value_(v) {}
	static OSNumber *withNumber(uint64_t v, unsigned) { return new OSNumber(uint32_t(v)); }
	uint32_t unsigned32BitValue() const { return value_; }

private:
	uint32_t value_;
};

class OSString : public OSObject {
public:
	explicit OSString(const char *s) : value_(s ? s : "") {}
	static OSString *withCString(const char *s) { return new OSString(s); }
	const char *getCStringNoCopy() const { return value_.c_str(); }

private:
	std::string value_;
};

class OSDictionary : public OSObject {
public:
	explicit OSDictionary(std::string cls) : cls_(std::move(cls)) {}
	const std::string &matchedClass() const { return cls_; }
	OSObject *getObject(const char *) const { return nullptr; }

private:
	std::string cls_;
};

class IOService;
class IONotifier;

using MatchingFn = bool (*)(void *target, void *refCon, IOService *newService, IONotifier *notifier);
using InterestFn = IOReturn (*)(void *target, void *refCon, UInt32 messageType, IOService *provider,
                                void *messageArgument, vm_size_t argSize);

class IONotifier {
public:
	IONotifier() { ++host_iokit::liveNotifiers; }
	virtual ~IONotifier() { --host_iokit::liveNotifiers; }
	virtual void remove() = 0;
};

namespace host_iokit {

struct MatchReg : public IONotifier {
	std::string cls;
	MatchingFn fn = nullptr;
	void *target = nullptr;
	void *ref = nullptr;
	bool active = true;
	void remove() override;
};

struct InterestReg : public IONotifier {
	IOService *service = nullptr;
	InterestFn fn = nullptr;
	void *target = nullptr;
	void *ref = nullptr;
	bool active = true;
	void remove() override;
};

inline std::vector<IOService *> publishedServices;
inline std::vector<MatchReg *> matchRegs;

inline void
reset()
{
	publishedServices.clear();
	matchRegs.clear();
	failMatching = false;
	failInterest = false;
	onInterestRemove = nullptr;
	onPowerCopy = nullptr;
}

} // namespace host_iokit

class IOService : public OSObject {
public:
	explicit IOService(std::string cls) : cls_(std::move(cls)) {}
	~IOService() override
	{
		for (auto &kv : props_) {
			kv.second->release();
		}
	}

	const std::string &className() const { return cls_; }

	struct MetaClass {
		const char *name;
		const char *getClassName() const { return name; }
	};
	const MetaClass *getMetaClass() const
	{
		meta_.name = cls_.c_str();
		return &meta_;
	}

	IOService *getProvider() const { return provider_; }
	void setProvider(IOService *provider) { provider_ = provider; }

	void setProp(const char *key, OSObject *obj)
	{
		auto it = props_.find(key);
		if (it != props_.end()) {
			it->second->release();
			props_.erase(it);
		}
		if (obj != nullptr) {
			props_[key] = obj;
		}
	}

	bool setProperty(const char *key, const char *value)
	{
		setProp(key, new OSString(value));
		return true;
	}

	bool setProperty(const char *key, bool value)
	{
		setProp(key, new OSBoolean(value));
		return true;
	}

	bool setProperty(const char *key, OSObject *obj)
	{
		if (obj != nullptr) {
			obj->retain();
		}
		setProp(key, obj);
		return true;
	}

	OSObject *getProperty(const char *key) const
	{
		auto it = props_.find(key);
		return it == props_.end() ? nullptr : it->second;
	}

	OSObject *copyProperty(const char *key) const
	{
		if (key != nullptr && strcmp(key, "sm8750-display-power") == 0 && host_iokit::onPowerCopy != nullptr) {
			void (*hook)() = host_iokit::onPowerCopy;
			host_iokit::onPowerCopy = nullptr;
			hook();
		}
		auto it = props_.find(key);
		if (it == props_.end()) {
			return nullptr;
		}
		it->second->retain();
		return it->second;
	}

	IONotifier *registerInterest(const OSSymbol *type, InterestFn fn, void *target, void *ref)
	{
		assert(type == gIOGeneralInterest);
		if (host_iokit::failInterest) {
			return nullptr;
		}
		auto *reg = new host_iokit::InterestReg{};
		reg->service = this;
		reg->fn = fn;
		reg->target = target;
		reg->ref = ref;
		interests_.push_back(reg);
		return reg;
	}

	void removeInterest(host_iokit::InterestReg *reg)
	{
		for (auto it = interests_.begin(); it != interests_.end(); ++it) {
			if (*it == reg) {
				interests_.erase(it);
				break;
			}
		}
	}

	IOReturn message(UInt32 type, const char *key)
	{
		if (type == kIOMessageServiceIsTerminated) inactive_ = true;
		IOReturn last = kIOReturnSuccess;
		auto copy = interests_;
		for (auto *reg : copy) {
			if (reg->active) {
				last = reg->fn(reg->target, reg->ref, type, this, const_cast<char *>(key), 0);
			}
		}
		return last;
	}

	void messagePropertyChange(const char *key) { (void)message(kIOMessageServicePropertyChange, key); }

	size_t interestCount() const { return interests_.size(); }
	bool isInactive() const { return inactive_; }

	static OSDictionary *serviceMatching(const char *name) { return new OSDictionary(name); }
	static OSDictionary *nameMatching(const char *name) { return new OSDictionary(name); }

	static IONotifier *addMatchingNotification(const OSSymbol *type, OSDictionary *matching,
	                                           MatchingFn fn, void *target, void *ref)
	{
		assert(type == gIOPublishNotification || type == gIOFirstPublishNotification);
		if (host_iokit::failMatching) {
			return nullptr;
		}
		auto *reg = new host_iokit::MatchReg{};
		reg->cls = matching->matchedClass();
		reg->fn = fn;
		reg->target = target;
		reg->ref = ref;
		host_iokit::matchRegs.push_back(reg);
		for (IOService *svc : host_iokit::publishedServices) {
			if (svc->className() == reg->cls && reg->active) {
				reg->fn(reg->target, reg->ref, svc, reg);
			}
		}
		return reg;
	}

private:
	std::string cls_;
	mutable MetaClass meta_{};
	IOService *provider_ = nullptr;
	std::map<std::string, OSObject *> props_;
	std::vector<host_iokit::InterestReg *> interests_;
	bool inactive_ = false;
};

namespace host_iokit {

inline void
MatchReg::remove()
{
	active = false;
	for (auto it = matchRegs.begin(); it != matchRegs.end(); ++it) {
		if (*it == this) {
			matchRegs.erase(it);
			break;
		}
	}
	delete this;
}

inline void
InterestReg::remove()
{
	active = false;
	if (service != nullptr) {
		service->removeInterest(this);
	}
	void (*hook)() = onInterestRemove;
	onInterestRemove = nullptr;
	if (hook != nullptr) {
		hook();
	}
	delete this;
}

inline void
publishService(IOService *svc)
{
	publishedServices.push_back(svc);
	auto copy = matchRegs;
	for (auto *reg : copy) {
		if (reg->active && svc->className() == reg->cls) {
			reg->fn(reg->target, reg->ref, svc, reg);
		}
	}
}

} // namespace host_iokit

#endif
