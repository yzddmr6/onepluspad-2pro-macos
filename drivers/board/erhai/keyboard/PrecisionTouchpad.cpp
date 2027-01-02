// SPDX-License-Identifier: GPL-2.0-only
// Bluetooth keyboards with a Windows Precision Touchpad. macOS has no driver for these:
// the pad stays a mouse. Take the interface that carries it, ask for touchpad mode, show
// the contacts as a Magic Trackpad 2, and hand the other collections on unchanged.
// Independent of the cover: both can be in use. Anything else keeps the system's driver.
#include "PrecisionInput.h"
#include "PrecisionContacts.h"
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDInterface.h>
#include <kern/thread.h>

using erhaiwire::Contacts;

class ErhaiPrecisionTouchpad;

// One of the two devices macOS sees in place of the interface.
class ErhaiPrecisionHID : public IOHIDDevice {
    OSDeclareDefaultStructors(ErhaiPrecisionHID);
public:
    bool trackpad = false, closed = false;
    ErhaiPrecisionTouchpad *controller = nullptr;
    OSData *descriptor = nullptr;
    OSString *product = nullptr, *manufacturer = nullptr;
    uint32_t location = 0;
    erhaimt::Surface surface{};
    erhaimt::Trackpad pad{};     // features under the lock, contacts by the worker alone
    erhaiptp::Device physical{};
    bool replaceOnDetach = false;
    // IOHIDDevice retains the client until handleClose. The controller
    // lock protects both pointers while the worker selects a ready queue.
    IOService *eventClient = nullptr;
    IOHIDInterface *eventLink = nullptr;
    IONotifier *observer = nullptr;
    bool handleOpen(IOService *, IOOptionBits, void *) override;
    void handleClose(IOService *, IOOptionBits) override;
    bool eventsReady = false, lostClient = false;
    bool accepting() {
        if (!eventClient || eventClient->isInactive()) return false;
        if (!eventsReady && !getBusyState() && (eventLink->getState() & kIOServiceMatchedState))
            eventsReady = true;
        return eventsReady;
    }
    void notifyMode(bool enabled);
    void detach(IOService *provider) override;
    IOLock *lock = nullptr;
    void releaseController();

    void free() override {
        if (controller) releaseController();
        OSSafeReleaseNULL(descriptor);
        OSSafeReleaseNULL(product);
        OSSafeReleaseNULL(manufacturer);
        if (lock) IOLockFree(lock);
        IOHIDDevice::free();
    }
    void close(bool replace) {
        IOLockLock(lock);
        closed = true;
        replaceOnDetach = replace;
        IOLockUnlock(lock);
        if (observer) { observer->remove(); observer = nullptr; }
        // No callbacks can install a new event client after close.
        eventClient = nullptr;
        OSSafeReleaseNULL(eventLink);
    }
    IOReturn feature(IOMemoryDescriptor *report, IOOptionBits options, bool write) {
        if (!report) return kIOReturnBadArgument;
        const auto length = report->getLength();
        IOReturn result = kIOReturnUnsupported;
        IOLockLock(lock);
        if (closed) result = kIOReturnOffline;
        else if (write) {
            uint8_t bytes[2];
            const bool enabled = pad.features.enabled;
            if (!length || length > sizeof bytes || report->readBytes(0, bytes, length) != length)
                result = kIOReturnBadArgument;
            else if (pad.features.set(options, bytes, unsigned(length), surface)) {
                if (enabled != pad.features.enabled) notifyMode(pad.features.enabled);
                result = kIOReturnSuccess;
            }
        } else {
            erhaimt::FeatureReport reply;
            const auto status = pad.features.get(options, surface, length, reply);
            if (status == erhaimt::GetResult::shortBuffer) result = kIOReturnNoSpace;
            if (status == erhaimt::GetResult::success) {
                auto *buffer = OSDynamicCast(IOBufferMemoryDescriptor, report);
                if (!buffer && length != reply.length) result = kIOReturnBadArgument;
                else if (report->writeBytes(0, reply.bytes, reply.length) != reply.length) result = kIOReturnError;
                else {
                    if (buffer) buffer->setLength(reply.length);
                    result = kIOReturnSuccess;
                }
            }
        }
        IOLockUnlock(lock);
        return result;
    }
    IOReturn getReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override {
        if (trackpad && type == kIOHIDReportTypeFeature) return feature(report, options, false);
        return IOHIDDevice::getReport(report, type, options);
    }
    IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override;
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        const void *bytes = trackpad ? erhaimt::kTrackpadDescriptor : descriptor->getBytesNoCopy();
        *out = IOBufferMemoryDescriptor::withBytes(bytes, trackpad ? sizeof erhaimt::kTrackpadDescriptor
                                                                   : descriptor->getLength(), kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    // Only the MT2 endpoint needs the Apple match. Match the companion
    // event driver by parent and transport, preserving the original IDs.
    OSString *newTransportString() const override { return OSString::withCString(trackpad ? "USB" : "Virtual"); }
    OSString *newManufacturerString() const override { return manufacturer ? OSString::withString(manufacturer) : nullptr; }
    OSString *newProductString() const override {
        char name[96];
        snprintf(name, sizeof name, "%s%s", product ? product->getCStringNoCopy() : "Bluetooth Keyboard", trackpad ? " Touchpad" : "");
        return OSString::withCString(name);
    }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(trackpad ? 0x05ac : physical.vendor, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(trackpad ? 0x0265 : physical.product, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(location, 32); }
};
OSDefineMetaClassAndStructors(ErhaiPrecisionHID, IOHIDDevice)

namespace {
struct State {
    erhaiptp::Layout layout;
    erhaiptp::Stream stream;
    erhaiptp::Inbox queue;
    bool held[256];
};
uint32_t instances;
uint64_t nanos() {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}
}

class ErhaiPrecisionTouchpad : public IOService {
    OSDeclareDefaultStructors(ErhaiPrecisionTouchpad);
    State *s = nullptr;
    OSData *rest = nullptr;
    IOLock *lock = nullptr;
    IOHIDInterface *opened = nullptr;
    IOHIDDevice *peer = nullptr;
    ErhaiPrecisionHID *keys = nullptr, *touch = nullptr; // the worker's once it runs
    bool powerRegistered = false, powerSeenOn = false;
    IOWorkLoop *interfaceLoop = nullptr;
    IOCommandGate *closeGate = nullptr;
    bool gateAdded = false, startedWorker = false, ready = false;
    uint32_t location = 0;
    friend class ErhaiPrecisionHID;
    IOBufferMemoryDescriptor *reportBuffer = nullptr;

    void finishWrite() {
        IOLockLock(lock);
        --s->queue.writes;
        IOLockWakeup(lock, &s->queue, true);
        IOLockWakeup(lock, this, true);
        IOLockUnlock(lock);
    }

    static bool is(OSObject *o, const char *text) {
        auto *string = OSDynamicCast(OSString, o);
        return string && string->isEqualTo(text);
    }
    static uint32_t number(OSObject *o) {
        auto *n = OSDynamicCast(OSNumber, o);
        return n ? n->unsigned32BitValue() : 0;
    }

    static erhaiptp::Device identity(IORegistryEntry *entry) {
        return {number(entry->getProperty(kIOHIDVendorIDKey)), number(entry->getProperty(kIOHIDProductIDKey))};
    }

    static void input(OSObject *target, AbsoluteTime, IOMemoryDescriptor *data, IOHIDReportType type, UInt32 id, void *) {
        auto *self = static_cast<ErhaiPrecisionTouchpad *>(target);
        if (type != kIOHIDReportTypeInput || !data) return;
        const auto size = data->getLength();
        IOLockLock(self->lock);
        auto &s = *self->s;
        // Keep a strict arrival order for equal clock ticks across queues.
        const auto now = nanos();
        self->lastStamp = now > self->lastStamp ? now : self->lastStamp + 1;
        s.queue.push(s.layout, id, size, self->lastStamp, [&](uint8_t *dst) {
            return data->readBytes(0, dst, size) == size;
        });
        IOLockWakeup(self->lock, self, true);
        IOLockUnlock(self->lock);
    }

    // Input Mode 0 returns a live peer to mouse reporting (Microsoft
    // Precision Touchpad Configuration Collection). The caller owns the
    // mode request or the final handoff, so the interface is still open.
    bool restoreMouse() {
        if (peer->isInactive()) return false;
        const auto &l = s->layout;
        uint8_t bytes[erhaiptp::maxReport] = {l.modeId};
        auto *r = IOBufferMemoryDescriptor::withBytes(bytes, l.modeBytes, kIODirectionOut);
        const auto result = r ? peer->setReport(r, kIOHIDReportTypeFeature, l.modeId) : kIOReturnNoMemory;
        OSSafeReleaseNULL(r);
        setProperty("MouseModeResult", uint32_t(result), 32);
        return result == kIOReturnSuccess;
    }

    // A synchronous Bluetooth feature request can block. Keep it off both the input
    // callback and the worker that forwards keys and relative mouse reports.
    static void configure(void *arg, wait_result_t) {
        auto *self = static_cast<ErhaiPrecisionTouchpad *>(arg);
        const auto &layout = self->s->layout;
        auto &q = self->s->queue;
        IOLockLock(self->lock);
        bool switched = false, queried = false;
        while (!q.closed) {
            if (!q.request) {
                IOLockSleep(self->lock, &q, THREAD_UNINT);
                continue;
            }
            q.request = false;
            const auto token = q.epoch;
            IOLockUnlock(self->lock);
            self->removeProperty("TouchModeResult");
            self->removeProperty("SelectiveReportingResult");
            // Some pads enable touch reports only after the host requests the
            // certification status (hid-multitouch.c:601). Discard the response.
            if (layout.certificationId && !queried) {
                const auto id = layout.certificationId;
                constexpr unsigned n = erhaiptp::Layout::certificationBytes;
                IOLockLock(self->lock);
                const bool current = q.reserve(token);
                IOLockUnlock(self->lock);
                if (current) {
                    queried = true;
                    auto *r = IOBufferMemoryDescriptor::withCapacity(n, kIODirectionInOut);
                    IOReturn result = r ? kIOReturnOffline : kIOReturnNoMemory;
                    if (r) {
                        r->setLength(n);
                        auto *bytes = static_cast<uint8_t *>(r->getBytesNoCopy());
                        memset(bytes, 0, n);
                        bytes[0] = id;
                        if (!self->peer->isInactive()) {
                            result = self->peer->getReport(r, kIOHIDReportTypeFeature, id);
                            // A successful Bluetooth read can be short. Keep transport
                            // status separate from validation and never consume the data.
                            if (result == kIOReturnSuccess) {
                                self->setProperty("CertificationBytes", uint32_t(r->getLength()), 32);
                                const bool numbered = r->getLength() && bytes[0] == id;
                                self->setProperty("CertificationIDMatches", numbered);
                                self->setProperty("CertificationValid", r->getLength() == n && numbered);
                            }
                        }
                        r->release();
                    }
                    self->setProperty("CertificationResult", uint32_t(result), 32);
                    self->finishWrite();
                }
            }
            // hid-multitouch.c:1875-1921. Enable both sources when present.
            // The device may stop its mouse as soon as it accepts Input Mode.
            for (unsigned i = layout.selectId ? 0 : 1; i < 2; ++i) {
                const uint8_t id = i ? layout.modeId : layout.selectId;
                const uint8_t size = i ? layout.modeBytes : layout.selectBytes;
                uint8_t bytes[erhaiptp::maxReport] = {id, i ? erhaiptp::Layout::touchMode : layout.switches};
                auto *r = IOBufferMemoryDescriptor::withBytes(bytes, size, kIODirectionOut);
                IOLockLock(self->lock);
                const bool current = q.reserve(token);
                IOLockUnlock(self->lock);
                IOReturn result = kIOReturnNoMemory;
                if (current) {
                    if (!self->peer->isInactive()) {
                        if (r) {
                            result = self->peer->setReport(r, kIOHIDReportTypeFeature, id);
                            // Failure may arrive after the peer acted on the write.
                            if (i) {
                                switched = true;
                                if (result != kIOReturnSuccess) {
                                    IOLockLock(self->lock);
                                    const bool recover = q.reserve(token);
                                    IOLockUnlock(self->lock);
                                    if (recover) {
                                        switched = !self->restoreMouse();
                                        self->finishWrite();
                                    }
                                }
                            }
                        }
                        self->setProperty(i ? "TouchModeResult" : "SelectiveReportingResult", uint32_t(result), 32);
                    }
                    self->finishWrite();
                }
                OSSafeReleaseNULL(r);
                if (!current || result != kIOReturnSuccess) break;
            }
            IOLockLock(self->lock);
        }
        while (!q.handoffReady()) IOLockSleep(self->lock, &q, THREAD_UNINT);
        // No retries on silence: a touchpad at rest produces no frames.
        // No new reservations are possible after close. Keep configuring
        // set until the final synchronous request has returned.
        if (switched && !q.asleep && self->opened) {
            IOLockUnlock(self->lock);
            self->restoreMouse();
            IOLockLock(self->lock);
        }
        q.configuring = false;
        IOLockWakeup(self->lock, self, true);
        IOLockUnlock(self->lock);
        self->release();
        thread_terminate(current_thread());
    }

    // The worker owns delivery. Releases must still pass after sleep or detach.
    bool active = false, seen = false;
    unsigned deliveryEpoch = 0, touchEpoch = 0, keyEpoch = 0;
    bool releasing = false;
    bool send(ErhaiPrecisionHID *to, const uint8_t *bytes, unsigned size) {
        // Single writer. In particular, a lift during sleep needs no allocation.
        auto *r = reportBuffer;
        if (size > r->getCapacity()) return false;
        r->setLength(size);
        memcpy(r->getBytesNoCopy(), bytes, size);
        IOLockLock(lock);
        const auto &q = s->queue;
        const bool current = to->accepting() && (releasing || (!q.lift && q.current(deliveryEpoch) &&
            (to == touch ? q.mayDeliverTouch(touchEpoch) : keyEpoch == q.keyEpoch && !q.keyLift)));
        IOLockUnlock(lock);
        if (!current || to->handleReport(r) != kIOReturnSuccess) return false;
        // handleReport can succeed even when the interface callback has
        // disappeared (IOHIDDevice.cpp:2396, IOHIDInterface.cpp:483).
        IOLockLock(lock);
        const bool sameClient = to->accepting();
        IOLockUnlock(lock);
        return sameClient;
    }
    bool deliver(const Contacts &last, const Contacts &now) {
        erhaimt::InputReport r;
        r.encode(last, now, touch->surface, s->stream.clock.next());
        const bool sent = send(touch, r.bytes, r.length);
        if (sent && !active && !releasing) {
            for (const auto &slot : now.slots)
                if (slot.down() && !slot.palm()) {
                    active = true;
                    setProperty("TouchModeActive", true);
                    break;
                }
        }
        return sent;
    }
    bool liftKey(unsigned id) {
        if (!s->held[id]) return true;
        uint8_t bytes[erhaiptp::maxReport] = {uint8_t(id)};
        if (!send(keys, bytes, s->layout.input[id])) return false;
        s->held[id] = false;
        return true;
    }
    void isolate(ErhaiPrecisionHID *&child, bool replace) {
        IOLockLock(lock);
        s->queue.isolate(child->trackpad);
        IOLockUnlock(lock);
        if (child->trackpad) clearTouchStatus();
        else memset(s->held, 0, sizeof s->held);
        withdraw(child, replace);
        IOLog("Precision touchpad: isolated a virtual device after input release failed\n");
    }
    void clearTouchStatus() {
        if (seen) { seen = false; setProperty("TouchReportSeen", false); }
        if (active) { active = false; setProperty("TouchModeActive", false); }
    }
    // Only this worker owns the child pointers. A rejected final lift
    // must never rely on another input arriving to clear the old state.
    erhaiptp::Release releaseInputs(bool liftTouch, bool liftKeys, bool last) {
        using namespace erhaiptp;
        releasing = true;
        Release result = Release::neutral;
        if (liftTouch && touch) {
            clearTouchStatus();
            result = settle([&] {
                s->stream.release(touch->pad, [this](const Contacts &a, const Contacts &b) { return deliver(a,b); });
                return !touch->pad.delivered.occupied();
            }, [&] { isolate(touch, !last); });
        }
        if (liftKeys && keys) {
            const auto keyResult = settle([&] {
                bool ok = true;
                for (unsigned id = 1; id < 256; ++id)
                    if (!liftKey(id)) ok = false;
                return ok;
            }, [&] { isolate(keys, !last); });
            if (keyResult == Release::isolated) result = keyResult;
        }
        releasing = false;
        return result;
    }
    static void worker(void *arg, wait_result_t) {
        auto *self = static_cast<ErhaiPrecisionTouchpad *>(arg);
        self->run();
        self->release();
        thread_terminate(current_thread());
    }
    // IOHIDInterface.cpp:318-340 installs its action after opening the
    // parent. XNU IOService.cpp:5694-5699 wakes us when matching finishes.
    static IOReturn matchingChanged(void *target, void *, UInt32, IOService *, void *, vm_size_t) {
        auto *self = static_cast<ErhaiPrecisionTouchpad *>(target);
        IOLockLock(self->lock);
        IOLockWakeup(self->lock, self, true);
        IOLockUnlock(self->lock);
        return kIOReturnSuccess;
    }
    void run() {
        auto &q = s->queue;
        for (;;) {
            erhaiptp::Packet e;
            IOLockLock(lock);
            // A matched interface can reopen before its callback is installed.
            // Bind a fresh child instead of reusing that stale matched state.
            if ((touch && touch->lostClient) || (keys && keys->lostClient)) {
                const bool pad = touch && touch->lostClient, replace = !q.closed;
                IOLockUnlock(lock);
                if (pad) {
                    s->stream.clear();
                    clearTouchStatus();
                } else memset(s->held, 0, sizeof s->held);
                withdraw(pad ? touch : keys, replace);
                continue;
            }
            if (q.lift || q.touchLift || q.keyLift) {
                const bool both = q.lift, last = q.closed;
                const bool liftTouch = both || q.touchLift, liftKeys = both || q.keyLift;
                q.touchLift = q.keyLift = q.lift = false;
                IOLockUnlock(lock);
                const auto result = releaseInputs(liftTouch, liftKeys, last);
                IOLockLock(lock);
                if (both && !q.lift)
                    q.release = q.keysMissing || q.touchMissing ? erhaiptp::Release::isolated : result;
                IOLockWakeup(lock, &q, true);
                IOLockUnlock(lock);
                continue;
            }
            // Acknowledgement means no consumer is still being fed with
            // outstanding state. Isolation does not imply a successful lift.
            if (q.takeAck()) {
                IOLockUnlock(lock);
                acknowledgeSetPowerState();
                continue;
            }
            if (q.handoffReady() && !q.configuring) {
                IOLockUnlock(lock);
                closeInterface();
                break;
            }
            if (!ready && !q.closed) {
                IOLockSleep(lock, this, THREAD_UNINT);
                IOLockUnlock(lock);
                continue;
            }
            if (q.canRestore()) {
                const bool pad = q.restoringTouch;
                (pad ? q.restoringTouch : q.restoringKeys) = false;
                const bool enabled = !q.disabled;
                IOLockUnlock(lock);
                auto *child = publish(pad, location, enabled);
                (pad ? touch : keys) = child;
                if (child) {
                    IOLockLock(lock);
                    // Matching can open and close the client inside start().
                    // Never undo handleClose's isolation of that binding.
                    if (!child->lostClient) (pad ? q.touchMissing : q.keysMissing) = false;
                    IOLockUnlock(lock);
                } else IOLog("Precision touchpad: failed to replace virtual input device\n");
                continue;
            }
            deliveryEpoch = q.epoch;
            touchEpoch = q.touchEpoch;
            keyEpoch = q.keyEpoch;
            const bool keysReady = q.keys.used && keys && keys->accepting();
            const bool touchReady = q.contacts.used && touch && touch->accepting();
            if (!q.pop(e, keysReady, touchReady)) {
                // A rejected record requests a lift on this worker.
                if (!q.lift && !q.keyLift && !q.touchLift) IOLockSleep(lock, this, THREAD_UNINT);
                IOLockUnlock(lock);
                continue;
            }
            IOLockUnlock(lock);
            const auto id = e.bytes[0];
            if (id != s->layout.touchId) {
                if (erhaiptp::forward(s->layout, e, [this](const uint8_t *bytes, unsigned size) {
                    return send(keys, bytes, size);
                })) {
                    bool held = false;
                    for (unsigned i = 1; i < e.size; ++i) held |= e.bytes[i] != 0;
                    s->held[id] = held;
                } else if (s->held[id]) {
                    IOLockLock(lock);
                    const bool current = q.current(deliveryEpoch) && !q.lift && keyEpoch == q.keyEpoch;
                    IOLockUnlock(lock);
                    if (!current) continue; // the worker already owes a release
                    isolate(keys, true);
                }
                continue;
            }
            if (!touch) continue;
            if (!seen) { seen = true; setProperty("TouchReportSeen", true); }
            auto emit = [this](const Contacts &a, const Contacts &b) { return deliver(a, b); };
            s->stream.receive(s->layout, e.bytes, e.size, e.stamp / 1000000 - epoch, touch->pad, emit);
            if (touch->pad.resync && touch->pad.delivered.occupied()) {
                releasing = true;
                s->stream.release(touch->pad, emit);
                if (touch->pad.delivered.occupied()) isolate(touch, true);
                releasing = false;
            }
        }
        retire();
    }
    uint64_t epoch = 0, lastStamp = 0;

    ErhaiPrecisionHID *publish(bool trackpad, uint32_t location, bool enabled = true) {
        // The HID children outlive a detached Bluetooth interface. IOResources
        // is independent of cover GPIO setup (IOService.cpp:1581).
        IOService *parent = IOService::getResourceService();
        if (!parent) return nullptr;
        auto *h = new ErhaiPrecisionHID;
        if (!h || !h->init()) { OSSafeReleaseNULL(h); return nullptr; }
        h->trackpad = trackpad;
        h->pad.features.enabled = enabled;
        h->location = location + trackpad;
        h->surface = erhaiptp::surface(s->layout);
        h->physical = identity(peer);
        h->controller = this;
        retain();
        h->lock = IOLockAlloc();
        if (rest) { h->descriptor = rest; rest->retain(); }
        if ((h->product = OSDynamicCast(OSString, peer->getProperty(kIOHIDProductKey)))) h->product->retain();
        if ((h->manufacturer = OSDynamicCast(OSString, peer->getProperty(kIOHIDManufacturerKey)))) h->manufacturer->retain();
        h->setProperty("Built-In", kOSBooleanFalse);
        if (!h->lock || !h->attach(parent)) { h->release(); return nullptr; }
        h->observer = h->registerInterest(gIOBusyInterest, matchingChanged, this);
        if (!h->observer || !h->start(parent)) {
            h->close(false);
            h->detach(parent);
            h->release();
            return nullptr;
        }
        return h;
    }
    void withdraw(ErhaiPrecisionHID *&child, bool replace) {
        if (!child) return;
        child->close(replace);
        // kIOServiceRequired starts termination even with a client open.
        // Do not wait for finalization from the termination/PM path.
        child->terminate(kIOServiceRequired);
        if (!child->isInactive()) {
            // XNU terminatePhase1 can fail before marking a service
            // inactive. Leave it offline without retaining the controller.
            child->close(false);
            child->releaseController();
            IOLog("Precision touchpad: unable to remove offline virtual device\n");
        }
        OSSafeReleaseNULL(child);
    }
    void retire() {
        withdraw(keys, false);
        withdraw(touch, false);
    }
    // XNU IOService.cpp:3158-3162,3379 runs stop on the provider loop.
    // Serialize both close paths there, releasing the gate before waiting.
    void closeInterface() {
        interfaceLoop->runAction([](OSObject *target, void *, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<ErhaiPrecisionTouchpad *>(target);
            IOLockLock(self->lock);
            auto *link = self->opened;
            self->opened = nullptr;
            IOLockUnlock(self->lock);
            if (link) link->close(self);
            self->closeGate->commandWakeup(&self->opened);
            return kIOReturnSuccess;
        }, this);
    }
    void disconnect(bool immediate) {
        if (!lock || !interfaceLoop) return;
        IOLockLock(lock);
        const bool running = startedWorker;
        s->queue.close();
        IOLockWakeup(lock, &s->queue, false);
        IOLockWakeup(lock, this, false);
        IOLockUnlock(lock);
        if (!immediate || !gateAdded) return;
        if (!running) { closeInterface(); return; }
        // XNU closes an open provider on return from stop. Drop its recursive
        // gate atomically while the workers finish I/O and close it themselves.
        interfaceLoop->runAction([](OSObject *target, void *, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<ErhaiPrecisionTouchpad *>(target);
            while (self->opened) self->closeGate->commandSleep(&self->opened, THREAD_UNINT);
            return kIOReturnSuccess;
        }, this);
    }

public:
    // Decline here and the system's own driver gets the interface.
    IOService *probe(IOService *provider, SInt32 *score) override {
        if (!IOService::probe(provider, score)) return nullptr;
        // bluetoothd writes the first spelling, IOHIDKeys.h documents the second.
        OSObject *transport = provider->getProperty(kIOHIDTransportKey);
        const bool bluetooth = is(transport, "Bluetooth Low Energy") ||
            is(transport, kIOHIDTransportBluetoothLowEnergyValue) || is(transport, kIOHIDTransportBluetoothValue);
        if (!bluetooth) return nullptr;
        IORegistryEntry *parent = provider->copyParentEntry(gIOServicePlane);
        if (!parent) return nullptr;
        const bool split = parent->getProperty("MultipleInterfaceEnabled") == kOSBooleanTrue;
        if (!erhaiptp::accepts(bluetooth, identity(provider), identity(parent), split,
                              number(provider->getProperty(kIOHIDPrimaryUsagePageKey)),
                              number(provider->getProperty(kIOHIDPrimaryUsageKey)))) {
            parent->release();
            return nullptr;
        }
        auto *descriptor = OSDynamicCast(OSData, parent->getProperty(kIOHIDReportDescriptorKey));
        const unsigned size = descriptor ? descriptor->getLength() : 0;
        bool ok = false;
        if (size && size <= erhaiptp::maxDescriptor) {
            auto *parser = IOMallocType(erhaiptp::Parser);
            auto *kept = static_cast<uint8_t *>(IOMallocData(size));
            unsigned keptSize = 0;
            s = IOMallocType(State);
            ok = parser && kept && s && parser->parse(static_cast<const uint8_t *>(descriptor->getBytesNoCopy()),
                                                      size, s->layout, kept, keptSize, split);
            if (ok && keptSize) ok = (rest = OSData::withBytes(kept, keptSize)) != nullptr;
            if (kept) IOFreeData(kept, size);
            if (parser) IOFreeType(parser, erhaiptp::Parser);
        }
        OSSafeReleaseNULL(parent);
        return ok ? this : nullptr;
    }
    bool start(IOService *provider) override {
        auto *link = OSDynamicCast(IOHIDInterface, provider);
        if (!s || !link || !IOService::start(provider)) return false;
        IORegistryEntry *parent = link->copyParentEntry(gIOServicePlane);
        peer = OSDynamicCast(IOHIDDevice, parent);
        if (!peer) { OSSafeReleaseNULL(parent); return false; }
        interfaceLoop = link->getWorkLoop();
        if (!interfaceLoop) return false;
        interfaceLoop->retain();
        closeGate = IOCommandGate::commandGate(this);
        if (!closeGate || interfaceLoop->addEventSource(closeGate) != kIOReturnSuccess) return false;
        gateAdded = true;
        lock = IOLockAlloc();
        epoch = nanos() / 1000000;
        reportBuffer = IOBufferMemoryDescriptor::withCapacity(erhaiptp::maxReport, kIODirectionNone);
        if (!lock || !reportBuffer || !link->open(this, 0, input, nullptr)) {
            // An IOHIDDevice records a client even when the interface's open fails.
            if (peer->isOpen(this)) peer->close(this);
            return false;
        }
        opened = link;
        // Allocate adjacent locations for the two HID children.
        location = 2 * __atomic_add_fetch(&instances, 1u, __ATOMIC_RELAXED);
        touch = publish(true, location);
        if (touch && rest) keys = publish(false, location);
        thread_t thread = THREAD_NULL;
        IOLockLock(lock);
        s->queue.configuring = true;
        IOLockUnlock(lock);
        retain();
        if (!touch || (rest && !keys) || kernel_thread_start(worker, this, &thread) != KERN_SUCCESS) {
            release();
            disconnect(true);
            retire();
            return false;
        }
        IOLockLock(lock);
        startedWorker = true;
        IOLockUnlock(lock);
        thread_deallocate(thread);
        retain();
        if (kernel_thread_start(configure, this, &thread) != KERN_SUCCESS) {
            IOLockLock(lock);
            s->queue.configuring = false;
            IOLockUnlock(lock);
            release();
            disconnect(true);
            return false;
        }
        thread_deallocate(thread);
        // As for ErhaiKeyboard, the first power-on is not a wake.
        static IOPMPowerState states[2] = {
            {kIOPMPowerStateVersion1,0,0,0,0,0,0,0,0,0,0,0},
            {kIOPMPowerStateVersion1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}
        };
        PMinit();
        provider->joinPMtree(this);
        if (registerPowerDriver(this, states, 2) != kIOReturnSuccess) {
            PMstop();
            disconnect(true);
            return false;
        }
        powerRegistered = true;
        changePowerStateTo(1);
        setProperty("TouchReportID", s->layout.touchId, 32);
        IOLockLock(lock);
        ready = true;
        IOLockWakeup(lock, this, true);
        if (!s->queue.closed && !s->queue.asleep) s->queue.request = true;
        IOLockWakeup(lock, &s->queue, true);
        IOLockUnlock(lock);
        return true;
    }
    IOReturn setPowerState(unsigned long state, IOService *) override {
        // hid-multitouch.c:2227-2244 restores the mode after resume.
        IOLockLock(lock);
        if (powerSeenOn) s->queue.power(state != 0);
        if (state) powerSeenOn = true;
        IOLockWakeup(lock, this, true);
        IOLockWakeup(lock, &s->queue, true);
        const bool pending = s->queue.sleepAck;
        IOLockUnlock(lock);
        // XNU IOServicePM.cpp:196,3913-3915, minimum asynchronous acknowledgement budget.
        return pending ? 10 * 1000000 : kIOPMAckImplied;
    }
    IOReturn message(UInt32 type, IOService *provider, void *arg) override {
        if (type != kIOMessageServiceIsRequestingClose || !lock) return IOService::message(type, provider, arg);
        IOLockLock(lock);
        if (!s->queue.closed) s->queue.clear();
        IOLockWakeup(lock, this, true);
        IOLockUnlock(lock);
        return kIOReturnSuccess;
    }
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override {
        disconnect(false);
        return IOService::didTerminate(provider, options, defer);
    }
    void stop(IOService *provider) override {
        disconnect(true);
        if (powerRegistered) PMstop();
        IOService::stop(provider);
    }
    void free() override {
        OSSafeReleaseNULL(peer);
        if (gateAdded) interfaceLoop->removeEventSource(closeGate);
        OSSafeReleaseNULL(closeGate);
        OSSafeReleaseNULL(interfaceLoop);
        OSSafeReleaseNULL(reportBuffer);
        OSSafeReleaseNULL(rest);
        if (s) IOFreeType(s, State);
        if (lock) IOLockFree(lock);
        IOService::free();
    }
};
OSDefineMetaClassAndStructors(ErhaiPrecisionTouchpad, IOService)

// Lock order is child then controller. The worker drops its lock before
// publication, delivery and removal. Readiness only reads state flags.
bool ErhaiPrecisionHID::handleOpen(IOService *client, IOOptionBits options, void *arg) {
    if (!IOHIDDevice::handleOpen(client, options, arg)) return false;
    // Like ErhaiCoverHID, wait for the actual event driver on this interface.
    if (!client || !client->metaCast(trackpad ? "AppleMultitouchTrackpadHIDEventDriver" : "IOHIDEventDriver"))
        return true;
    auto *entry = client->copyParentEntry(gIOServicePlane);
    auto *link = OSDynamicCast(IOHIDInterface, entry);
    IOLockLock(lock);
    if (!closed && !lostClient && link && !eventClient) {
        IOLockLock(controller->lock);
        eventClient = client;
        eventsReady = false;
        eventLink = link;
        entry = nullptr;
        IOLockWakeup(controller->lock, controller, true);
        IOLockUnlock(controller->lock);
    }
    IOLockUnlock(lock);
    OSSafeReleaseNULL(entry);
    return true;
}
void ErhaiPrecisionHID::handleClose(IOService *client, IOOptionBits options) {
    IOHIDInterface *link = nullptr;
    IOLockLock(lock);
    if (!closed && client && client == eventClient) {
        IOLockLock(controller->lock);
        eventClient = nullptr;
        link = eventLink;
        eventLink = nullptr;
        auto &q = controller->s->queue;
        // During initial probing a client can fail before matching. Once
        // matched, this binding ends with its first close, even across wake.
        if (eventsReady || (link->getState() & kIOServiceMatchedState)) {
            lostClient = true;
            q.isolate(trackpad);
        } else q.invalidate(trackpad);
        IOLockWakeup(controller->lock, controller, true);
        IOLockUnlock(controller->lock);
    }
    IOLockUnlock(lock);
    OSSafeReleaseNULL(link);
    IOHIDDevice::handleClose(client, options);
}
void ErhaiPrecisionHID::notifyMode(bool enabled) {
    IOLockLock(controller->lock);
    controller->s->queue.setTouch(enabled);
    IOLockWakeup(controller->lock, controller, true);
    IOLockUnlock(controller->lock);
}
void ErhaiPrecisionHID::detach(IOService *provider) {
    IOHIDDevice::detach(provider);
    IOLockLock(lock);
    if (replaceOnDetach) {
        replaceOnDetach = false;
        IOLockLock(controller->lock);
        auto &q = controller->s->queue;
        if (!q.closed) {
            (trackpad ? q.restoringTouch : q.restoringKeys) = true;
            IOLockWakeup(controller->lock, controller, true);
        }
        IOLockUnlock(controller->lock);
    }
    IOLockUnlock(lock);
}
void ErhaiPrecisionHID::releaseController() { OSSafeReleaseNULL(controller); }

IOReturn ErhaiPrecisionHID::setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) {
    if (trackpad) return type == kIOHIDReportTypeFeature ? feature(report, options, true) : kIOReturnUnsupported;
    if (type != kIOHIDReportTypeOutput || !report) return kIOReturnUnsupported;
    uint8_t bytes[erhaiptp::maxReport];
    const auto length = report->getLength();
    if (!length || length > sizeof bytes || report->readBytes(0, bytes, length) != length)
        return kIOReturnBadArgument;
    IOLockLock(lock);
    if (closed) { IOLockUnlock(lock); return kIOReturnOffline; }
    auto *self = controller;
    if (!bytes[0] || self->s->layout.output[bytes[0]] != length || uint8_t(options) != bytes[0]) {
        IOLockUnlock(lock);
        return kIOReturnBadArgument;
    }
    auto &q = self->s->queue;
    IOLockLock(self->lock);
    const bool current = self->ready && q.reserve(q.epoch);
    if (current) self->retain();
    IOLockUnlock(self->lock);
    IOLockUnlock(lock);
    if (!current) return kIOReturnOffline;
    auto *r = IOBufferMemoryDescriptor::withBytes(bytes, length, kIODirectionOut);
    IOReturn result = kIOReturnNoMemory;
    if (r) {
        result = self->peer->isInactive() ? kIOReturnOffline : self->peer->setReport(r, kIOHIDReportTypeOutput, options);
        r->release();
    }
    self->finishWrite();
    self->release();
    return result;
}
