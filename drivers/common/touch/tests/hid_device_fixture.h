// SPDX-License-Identifier: BSD-2-Clause-Patent
// What TouchScreen.cpp takes from IOKit beyond display_follow_fixture.h: an IOHIDDevice that keeps the reports it is given.
#ifndef HID_DEVICE_HOST_FIXTURE_H
#define HID_DEVICE_HOST_FIXTURE_H

#include "display_follow_fixture.h"

constexpr IOReturn kIOReturnNoMemory = static_cast<IOReturn>(0xe00002bdu);
constexpr IOReturn kIOReturnOffline = static_cast<IOReturn>(0xe00002d7u);
enum { kIODirectionNone = 0, kIOServiceSynchronous = 2 };
using IOServiceMatchingNotificationHandler = MatchingFn;

inline int IOLog(const char *, ...) { return 0; }

inline OSBoolean *kOSBooleanTrue = new OSBoolean(true), *kOSBooleanFalse = new OSBoolean(false);

class IOMemoryDescriptor : public OSObject {};
class IOBufferMemoryDescriptor : public IOMemoryDescriptor {
public:
	static IOBufferMemoryDescriptor *withCapacity(size_t n, int)
	{
		auto *d = new IOBufferMemoryDescriptor;
		d->bytes.resize(n);
		return d;
	}
	static IOBufferMemoryDescriptor *withBytes(const void *p, size_t n, int direction)
	{
		auto *d = withCapacity(n, direction);
		memcpy(d->bytes.data(), p, n);
		return d;
	}
	void *getBytesNoCopy() { return bytes.data(); }
	void setLength(size_t n) { bytes.resize(n); }
	std::vector<uint8_t> bytes;
};

namespace host_hid {
inline bool failStart = false;
inline IOReturn result = kIOReturnSuccess;
inline std::vector<std::vector<uint8_t>> reports;
inline std::vector<uint64_t> reportTimes;
inline int attached = 0, registered = 0, terminated = 0;
inline size_t reportsAtTerminate = 0;
}

#define OSDeclareDefaultStructors(cls)
#define OSDefineMetaClassAndStructors(cls, super)

class IOHIDDevice : public IOService {
public:
	IOHIDDevice() : IOService("IOHIDDevice") {}
	bool init() { return true; }
	bool attach(IOService *provider)
	{
		setProvider(provider);
		++host_hid::attached;
		return true;
	}
	void detach(IOService *)
	{
		setProvider(nullptr);
		--host_hid::attached;
	}
	bool start(IOService *) { return !host_hid::failStart; }
	void registerService() { ++host_hid::registered; }
	bool terminate(int)
	{
		++host_hid::terminated;
		host_hid::reportsAtTerminate = host_hid::reports.size();
		return true;
	}
	IOReturn handleReport(IOMemoryDescriptor *report)
	{
		host_hid::reports.push_back(static_cast<IOBufferMemoryDescriptor *>(report)->bytes);
		host_hid::reportTimes.push_back(0);
		return host_hid::result;
	}
	IOReturn handleReportWithTime(uint64_t timeStamp, IOMemoryDescriptor *report)
	{
		host_hid::reports.push_back(static_cast<IOBufferMemoryDescriptor *>(report)->bytes);
		host_hid::reportTimes.push_back(timeStamp);
		return host_hid::result;
	}
	virtual IOReturn newReportDescriptor(IOMemoryDescriptor **) const = 0;
	virtual OSString *newTransportString() const = 0;
	virtual OSString *newManufacturerString() const = 0;
	virtual OSString *newProductString() const = 0;
	virtual OSString *newSerialNumberString() const = 0;
	virtual OSNumber *newVendorIDNumber() const = 0;
	virtual OSNumber *newProductIDNumber() const = 0;
	virtual OSNumber *newLocationIDNumber() const = 0;
	virtual OSNumber *newPrimaryUsagePageNumber() const = 0;
	virtual OSNumber *newPrimaryUsageNumber() const = 0;
};

#endif
