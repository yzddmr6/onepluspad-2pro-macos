// SPDX-License-Identifier: GPL-2.0-only
// Pogo attach, echo/reply, version, LEDs and report formats follow the Erhai
// Linux keyboard driver at 658c139dd9f3f51acd019545febb65f7a7956be2.
// The standard IOHIDDevice publication/report pattern follows PianoKeyboard
// (UniXNU-xiaomipad8pro 3365412ecd7bfe63fd7a7c83e309a25c8bec6119).
#include "KeyState.h"
#include "CoverAttach.h"
#include "CoverPower.h"
#include "HallSwitch.h"
#include "TrackpadFeatures.h"
#include "KeyboardBoard.h"
#include <IOKit/IOLocks.h>
#include "HidReports.h"
#include "KeyboardUart.h"
#include "ChargerService.h"
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

namespace {
using erhaiwire::little16;
struct Pending {
    uint8_t command,sub,payload[255]; unsigned length; uint16_t crc;
    bool echo,reply;
    uint8_t wire[32],failure[32];
    unsigned size,matched,longest;
    void observe(uint8_t byte) {
        if(!size)return;
        while(matched && wire[matched]!=byte)matched=failure[matched-1];
        if(wire[matched]==byte)++matched;
        if(matched>longest)longest=matched;
        if(matched==size)matched=failure[matched-1];
    }
};
struct ControlReceipt {
    unsigned powerCycle, powerMs, txId, txMs;
    unsigned command, length, lastCommand, waiting, matched;
    int sub, state, result;
};
struct CapsTransfer {
    unsigned tx;
    uint64_t generation;
    unsigned heartbeat;
    bool target,output;
    int previous;
};
struct CapsReceipt {
    unsigned tx;
    uint64_t generation;
    unsigned heartbeat;
    bool value;
};
struct Session {
    IOService *owner;
    erhaiwire::Parser parser;
    erhaiwire::KeyState keys;
    bool hallClosed;
    uint64_t touchEpoch;
    unsigned featureGets, featureSets, featureFailures;
    uint8_t lastKeys[9],lastMedia[5];
    Pending pending;
    bool synced,heartbeat,restarted,online,capsSeen;
    unsigned frames,syncs,heartbeats,keyPackets,touchPackets,reports,echoes,replies,attachments;
    unsigned rxBytes,failedReports,ledEchoes,ledFailures,powerCycles;
    unsigned touchOffline,touchRejected,touchDelivered,touchFailures;
    uint8_t rejectedTouch[255]; unsigned rejectedTouchLength;
    unsigned hostFrames,unmatchedHost,passthroughFrames,versionFrames,generalFrames,awakeFrames,otherFrames,txAttempts,txCompleted;
    ControlReceipt control[6];
    unsigned receipts, publishedReceipts, lastCommand;
    uint64_t powerOn, txStarted;
    bool traceTransfers,versionObserved,ledObserved;
    bool knownVersion,knownAwake,businessEcho;
    unsigned controlTxFailures,controlEchoTimeouts,controlReplyTimeouts;
    erhaicharger::State charger;
    CapsTransfer sent,echoed;
    CapsReceipt fresh,changed;
    bool awaitHeartbeat,awaitChange;
    uint64_t lastRx;
    // The cover's touchpad switch: last reported byte, the byte in this power
    // cycle's sync, -1 while unknown; changes and 0x3b/0x0c reports seen.
    int touchpadState,touchpadAtSync;
    unsigned touchpadChanges,touchpadReports,heartbeatLength;
    bool touchpadOnSent;
    erhaiwire::AttachState attach;
};
Session session;
Session &coverSession() { return session; }
extern "C" bool piano_sleep_enabled(void);
extern "C" bool piano_s2idle_hold(void);
extern "C" void piano_s2idle_release(void);
extern "C" bool piano_s2idle_veto_held(const char *, const char *);
extern "C" void piano_s2idle_hall_changed(bool, uint32_t debounceMs);
static IOLock *powerLock;
static erhaiwire::CoverPower coverPower;

// Cover pin and UART operations share one worker. Its hold starts before
// its first access and ends only after the worker confirms DMA quiescence.
static bool enterWorker() {
    IOLockLock(powerLock);
    bool run = coverPower.enter([] { return !piano_sleep_enabled() || piano_s2idle_hold(); });
    IOLockUnlock(powerLock);
    return run;
}

static void parkWorker(bool stopped) {
    IOLockLock(powerLock);
    coverPower.parked(stopped, [] { if (piano_sleep_enabled()) piano_s2idle_release(); });
    IOLockWakeup(powerLock, &coverPower.owned, false);
    IOLockUnlock(powerLock);
}
static volatile int32_t attachSim = -1;
static struct sysctl_oid gOidAttachSim{}, gOidInject{};
static bool gAttachSimRegistered = false;
struct InjectFrame { uint8_t cmd, data[8]; };
static IOLock *gInjectLock = nullptr;
static InjectFrame gInjectRing[8]{};
static unsigned gInjectHead = 0, gInjectTail = 0, gInjected = 0;
static uint8_t gInjectKeys[9]{}, gInjectMedia[5]{};
static volatile bool gHidOnline = false;

int sysctlAttachSim(struct sysctl_oid *, void *, int, struct sysctl_req *req) {
    int32_t value = __atomic_load_n(&attachSim, __ATOMIC_ACQUIRE);
    int err = sysctl_handle_int(nullptr, &value, 0, req);
    if (err || !req->newptr) return err;
    if (value < -1 || value > 1) return EINVAL;
    __atomic_store_n(&attachSim, value, __ATOMIC_RELEASE);
    erhaiuart::notify();
    return 0;
}

int sysctlKeyboardInject(struct sysctl_oid *, void *, int, struct sysctl_req *req) {
    if (!gInjectLock) return ENODEV;
    unsigned injected = 0;
    uint8_t k[9], m[5];
    IOLockLock(gInjectLock);
    injected = gInjected;
    memcpy(k, gInjectKeys, sizeof(k));
    memcpy(m, gInjectMedia, sizeof(m));
    IOLockUnlock(gInjectLock);
    const bool online = __atomic_load_n(&gHidOnline, __ATOMIC_ACQUIRE);
    char out[96];
    snprintf(out, sizeof(out),
             "online=%u injected=%u keys=%02x%02x%02x%02x%02x%02x%02x%02x%02x media=%02x%02x%02x%02x%02x",
             unsigned(online), injected,
             k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7], k[8],
             m[0], m[1], m[2], m[3], m[4]);
    int err = SYSCTL_OUT(req, out, strlen(out) + 1);
    if (err || !req->newptr) return err;
    if (!online) return ENODEV;
    if (req->newlen == 0 || req->newlen > 64) return EINVAL;
    char buf[65]{};
    err = SYSCTL_IN(req, buf, req->newlen);
    if (err) return err;
    size_t len = req->newlen;
    while (len && buf[len - 1] == '\0') --len;
    InjectFrame item{};
    if (!erhaiwire::parseInjectReport(buf, len, item.cmd, item.data)) return EINVAL;
    IOLockLock(gInjectLock);
    if (gInjectTail - gInjectHead >= 8) { IOLockUnlock(gInjectLock); return EAGAIN; }
    gInjectRing[gInjectTail++ % 8] = item;
    IOLockUnlock(gInjectLock);
    erhaiuart::notify();
    return 0;
}

void registerAttachSimSysctl() {
    if (gAttachSimRegistered) return;
    gOidAttachSim = {};
    gOidAttachSim.oid_parent = &sysctl__machdep_children;
    gOidAttachSim.oid_number = OID_AUTO;
    gOidAttachSim.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    gOidAttachSim.oid_name = "erhai_keyboard_attach_sim";
    gOidAttachSim.oid_handler = sysctlAttachSim;
    gOidAttachSim.oid_fmt = "I";
    gOidAttachSim.oid_descr = "DEV ONLY (erhai-keyboard-sim=1): cover attach override (-1 hardware, 0 detached, 1 attached)";
    gOidAttachSim.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gOidAttachSim);
    gInjectLock = IOLockAlloc();
    if (gInjectLock) {
        gOidInject = {};
        gOidInject.oid_parent = &sysctl__machdep_children;
        gOidInject.oid_number = OID_AUTO;
        gOidInject.oid_kind = int(CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
        gOidInject.oid_name = "erhai_keyboard_inject";
        gOidInject.oid_handler = sysctlKeyboardInject;
        gOidInject.oid_fmt = "A";
        gOidInject.oid_descr = "DEV ONLY (erhai-keyboard-sim=1): inject raw cover report hex (<cmd> <bytes>)";
        gOidInject.oid_version = SYSCTL_OID_VERSION;
        sysctl_register_oid(&gOidInject);
    }
    gAttachSimRegistered = true;
}
using erhaimt::surface;
// Publish the output generation and its bit together, including concurrent HID callers.
uint64_t requestedCaps;
uint64_t capsRequest(){return __atomic_load_n(&requestedCaps,__ATOMIC_ACQUIRE);}
void ledOutput(unsigned value) {
    uint64_t old=capsRequest(),next;
    do {next=((old>>1)+1)*2+((value>>1)&1);}
    while(!__atomic_compare_exchange_n(&requestedCaps,&old,next,false,__ATOMIC_RELEASE,__ATOMIC_RELAXED));
    erhaiuart::notify();
}
}
class ErhaiCoverHID : public IOHIDDevice {
    OSDeclareDefaultStructors(ErhaiCoverHID);
public:
    bool trackpad;
    IOLock *featureLock = nullptr;
    IOBufferMemoryDescriptor *input = nullptr;
    erhaimt::Trackpad pad{};
    bool closed = false;
    unsigned modeGeneration = 0, observedGeneration = 0;

    void free() override {
        if (featureLock) IOLockFree(featureLock);
        if (input) input->release();
        IOHIDDevice::free();
    }
    IOReturn feature(IOMemoryDescriptor *report, IOOptionBits options, bool write) {
        __atomic_add_fetch(write ? &coverSession().featureSets : &coverSession().featureGets, 1u, __ATOMIC_RELAXED);
        IOReturn result = kIOReturnUnsupported;
        IOLockLock(featureLock);
        if (closed) result = kIOReturnOffline;
        else if (!report) result = kIOReturnBadArgument;
        else {
            const auto length = report->getLength();
            if (write) {
                uint8_t bytes[2];
                bool enabled = pad.features.enabled;
                if (length == 0 || length > sizeof(bytes) ||
                    report->readBytes(0, bytes, length) != length)
                    result = kIOReturnBadArgument;
                else if (pad.features.set(options, bytes, length, surface)) {
                    if (enabled != pad.features.enabled) {
                        ++modeGeneration;
                        erhaiuart::notify();
                    }
                    result = kIOReturnSuccess;
                }
            } else {
                erhaimt::FeatureReport reply;
                auto status = pad.features.get(options, surface, length, reply);
                if (status == erhaimt::GetResult::shortBuffer) result = kIOReturnNoSpace;
                if (status == erhaimt::GetResult::success) {
                    auto *buffer = OSDynamicCast(IOBufferMemoryDescriptor, report);
                    if (!buffer && length != reply.length) result = kIOReturnBadArgument;
                    else if (report->writeBytes(0, reply.bytes, reply.length) != reply.length)
                        result = kIOReturnError;
                    else {
                        if (buffer) buffer->setLength(reply.length);
                        result = kIOReturnSuccess;
                    }
                }
            }
        }
        IOLockUnlock(featureLock);
        if (result != kIOReturnSuccess)
            __atomic_add_fetch(&coverSession().featureFailures, 1u, __ATOMIC_RELAXED);
        return result;
    }
    IOReturn getReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override {
        if (trackpad && type == kIOHIDReportTypeFeature) return feature(report, options, false);
        return IOHIDDevice::getReport(report, type, options);
    }
    IOReturn newReportDescriptor(IOMemoryDescriptor **desc) const override {
        using erhaikbd::kKeyboardDescriptor;
        using erhaimt::kTrackpadDescriptor;
        const uint8_t *data=trackpad?kTrackpadDescriptor:kKeyboardDescriptor;
        *desc=IOBufferMemoryDescriptor::withBytes(data,trackpad?sizeof(kTrackpadDescriptor):sizeof(kKeyboardDescriptor),kIODirectionNone);
        return *desc?kIOReturnSuccess:kIOReturnNoMemory;
    }
    // Mirror the external USB MT2 report format. The donor's TopCase 613 rule
    // matches the Apple VID, PID and mouse usage on IOHIDInterface.
    OSString *newTransportString() const override {return OSString::withCString(trackpad?"USB":"Serial");}
    OSString *newManufacturerString() const override {return OSString::withCString("OnePlus");}
    OSString *newProductString() const override {return OSString::withCString(trackpad?"OnePlus Pad 2 Pro Keyboard Touchpad":"OnePlus Pad 2 Pro Keyboard");}
    OSNumber *newVendorIDNumber() const override {return OSNumber::withNumber(trackpad?0x05ac:0x22d9,32);}
    OSNumber *newProductIDNumber() const override {return OSNumber::withNumber(trackpad?0x0265:0x3869,32);}
    OSNumber *newLocationIDNumber() const override {return OSNumber::withNumber(0x880000u+unsigned(trackpad),32);}
    OSNumber *newPrimaryUsagePageNumber() const override {return OSNumber::withNumber(1,32);}
    OSNumber *newPrimaryUsageNumber() const override {return OSNumber::withNumber(trackpad?2:6,32);}
    IOReturn setReport(IOMemoryDescriptor *report,IOHIDReportType type,IOOptionBits options) override {
        if (trackpad) {
            if (type == kIOHIDReportTypeFeature) return feature(report, options, true);
            return kIOReturnUnsupported;
        }
        if(type!=kIOHIDReportTypeOutput || !report) return kIOReturnUnsupported;
        uint8_t data[2]={};
        const auto n=report->readBytes(0,data,sizeof(data));
        if(n==2 && data[0]==5) ledOutput(data[1]);
        else if(n==1 && (options&255)==5) ledOutput(data[0]);
        else return kIOReturnUnsupported;
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(ErhaiCoverHID,IOHIDDevice)
namespace {
ErhaiCoverHID *devices[2];
void phase(const char *name) {
    session.owner->setProperty("CoverPhase",name);
}
void publishCoverAttached(bool attached) {
    session.owner->setProperty("CoverConnected",attached?kOSBooleanTrue:kOSBooleanFalse);
    session.owner->setProperty("piano-keyboard-attached",attached?kOSBooleanTrue:kOSBooleanFalse);
    session.owner->messageClients(kIOMessageServicePropertyChange,const_cast<char *>("piano-keyboard-attached"));
}
void setCoverAttached(bool attached) {
    if(session.attach.setHardware(attached)) publishCoverAttached(session.attach.published);
}
void syncAttachSim() {
    const int sim = __atomic_load_n(&attachSim, __ATOMIC_ACQUIRE);
    if (sim == session.attach.overrideState) return;
    session.attach.setOverride(sim);
    if (sim >= 0) session.owner->setProperty("CoverAttachSim", uint64_t(sim), 32);
    else session.owner->removeProperty("CoverAttachSim");
    if (session.attach.consumeChange()) publishCoverAttached(session.attach.published);
}
void count(const char *name,uint64_t v){session.owner->setProperty(name,v,64);}
void counts() {
    erhaiuart::publishDma(session.owner);
    count("CoverPowerCycles",session.powerCycles);count("RxBytes",session.rxBytes);count("ValidFrames",session.frames);count("CrcErrors",session.parser.crcErrors);
    count("TXAttempts",session.txAttempts);count("TXCompleted",session.txCompleted);
    count("HostAddressFrames",session.hostFrames);count("UnmatchedHostFrames",session.unmatchedHost);
    count("RemoteVersionFrames",session.versionFrames);count("RemoteAwakeFrames",session.awakeFrames);
    count("RemoteGeneralFrames",session.generalFrames);count("RemotePassthroughFrames",session.passthroughFrames);
    count("RemoteOtherFrames",session.otherFrames);
    count("BadTrailers",session.parser.badTail);count("SyncPackets",session.syncs);count("Heartbeats",session.heartbeats);
    count("ControlTXFailures",session.controlTxFailures);count("ControlEchoTimeouts",session.controlEchoTimeouts);
    count("ControlReplyTimeouts",session.controlReplyTimeouts);
    count("CommandEchoes",session.echoes);count("CommandReplies",session.replies);count("KeyboardReports",session.keyPackets);
    count("TouchpadHeaders",session.parser.touchHeaders);
    count("RxJunkBytes",session.parser.junk);
    if(session.parser.junk){
        uint8_t tail[16];const unsigned kept=session.parser.junk<16?session.parser.junk:16;
        for(unsigned i=0;i<kept;++i)tail[i]=session.parser.junkTail[(session.parser.junk-kept+i)%16];
        session.owner->setProperty("RxJunkTail",tail,kept);
    }
    auto state=[&](const char *name,int v){if(v>=0)count(name,unsigned(v));else session.owner->removeProperty(name);};
    state("CoverTouchpadDisabled",session.touchpadState);state("CoverTouchpadDisabledAtSync",session.touchpadAtSync);
    count("CoverTouchpadStateChanges",session.touchpadChanges);count("CoverTouchpadStatusReports",session.touchpadReports);
    count("CoverHeartbeatLength",session.heartbeatLength);
    count("TouchpadCrcErrors",session.parser.touchCrcErrors);count("TouchpadBadTrailers",session.parser.touchBadTail);
    count("TouchpadOfflineFrames",session.touchOffline);count("TouchpadRejectedFrames",session.touchRejected);
    count("TouchpadDelivered",session.touchDelivered);count("TouchpadDeliveryFailures",session.touchFailures);
    count("TouchpadFeatureGets",__atomic_load_n(&session.featureGets,__ATOMIC_RELAXED));
    count("TouchpadFeatureSets",__atomic_load_n(&session.featureSets,__ATOMIC_RELAXED));
    count("TouchpadFeatureFailures",__atomic_load_n(&session.featureFailures,__ATOMIC_RELAXED));
    if(session.touchRejected)session.owner->setProperty("TouchpadLastRejectedPayload",session.rejectedTouch,session.rejectedTouchLength);
    count("TouchpadReports",session.touchPackets);count("DeliveredHIDReports",session.reports);
    count("CapsLedEchoes",session.ledEchoes);count("CapsLedFailures",session.ledFailures);
    count("FailedHIDReports",session.failedReports);count("UARTInterrupts",erhaiuart::irqCount());
    const uint64_t request=capsRequest();
    count("CapsRequestGeneration",request>>1);count("CapsRequested",request&1);
    char caps[144];
    auto publishTransfer=[&](const char *name,const CapsTransfer &c){
        snprintf(caps,sizeof(caps),"tx=%u gen=%llu target=%u source=%s prior-heartbeat=%u prior-bit=%d",
                 c.tx,(unsigned long long)c.generation,c.target,c.output?"HID":"heartbeat",c.heartbeat,c.previous);
        if(c.tx)session.owner->setProperty(name,caps);else session.owner->removeProperty(name);
    };
    auto publishReceipt=[&](const char *name,const CapsReceipt &r){
        snprintf(caps,sizeof(caps),"tx=%u gen=%llu heartbeat=%u bit=%u",r.tx,(unsigned long long)r.generation,r.heartbeat,r.value);
        if(r.tx)session.owner->setProperty(name,caps);else session.owner->removeProperty(name);
    };
    publishTransfer("CapsSent",session.sent);publishTransfer("CapsEcho",session.echoed);
    publishReceipt("CapsHeartbeatAfterTX",session.fresh);publishReceipt("CapsHeartbeatChange",session.changed);
    if(session.heartbeat)count("CapsHeartbeatBit",session.capsSeen);
    else session.owner->removeProperty("CapsHeartbeatBit");
    const auto irq=erhaiuart::rxIrqs();
    count("RxIRQStatusBits",irq.statusBits);count("RxIRQErrorBits",irq.errorBits);
    count("RxIRQErrorReads",irq.errorReads);count("RxFIFOOverrunReads",irq.overrunReads);
    while(session.publishedReceipts<session.receipts) {
        const auto &r=session.control[session.publishedReceipts++];
        char key[32], line[224];
        snprintf(key,sizeof(key),"ControlRX%u",session.publishedReceipts);
        snprintf(line,sizeof(line),"power=%u +%ums cmd=%#x sub=%d len=%u state=%d result=%d last-tx=%u/%#x +%ums pending=%#x matched=%u",
                 r.powerCycle,r.powerMs,r.command,r.sub,r.length,r.state,r.result,
                 r.txId,r.lastCommand,r.txMs,r.waiting,r.matched);
        session.owner->setProperty(key,line);
    }
}
void deliverKey(const uint8_t *data,unsigned length) {
    if(!devices[0]) return;
    auto *r=IOBufferMemoryDescriptor::withBytes(data,length,kIODirectionNone);
    if(r && devices[0]->handleReport(r)==kIOReturnSuccess) ++session.reports;
    else ++session.failedReports;
    if(r)r->release();
}

// The UART worker owns both snapshots and the preallocated input descriptor.
// Advance the HID snapshot only when handleReport has consumed this frame.
bool deliverTouch(const erhaiwire::Contacts &last, const erhaiwire::Contacts &now) {
    auto *h = devices[1];
    if (!h) return false;
    erhaimt::InputReport r;
    r.encode(last, now, surface, erhaiuart::milliseconds() - session.touchEpoch);
    h->input->setLength(r.length);
    if (h->input->writeBytes(0, r.bytes, r.length) != r.length ||
        h->handleReport(h->input) != kIOReturnSuccess) {
        ++session.touchFailures;
        ++session.failedReports;
        return false;
    }
    ++session.touchDelivered;
    ++session.reports;
    return true;
}

void releaseTouch() {
    if (devices[1]) devices[1]->pad.release(deliverTouch);
}

void syncTouchMode() {
    auto *h = devices[1];
    if (!h) return;
    IOLockLock(h->featureLock);
    unsigned generation = h->modeGeneration;
    IOLockUnlock(h->featureLock);
    if (generation != h->observedGeneration) {
        h->observedGeneration = generation;
        releaseTouch();
    }
}

bool touchEnabled() {
    auto *h = devices[1];
    if (!h || !session.synced || session.hallClosed || session.touchpadState == 1) return false;
    IOLockLock(h->featureLock);
    bool enabled = !h->closed && h->pad.features.enabled && h->observedGeneration == h->modeGeneration;
    IOLockUnlock(h->featureLock);
    return enabled;
}
void sendKeys() {
    uint8_t k[9],m[5];session.keys.reports(k,m);
    if(memcmp(k,session.lastKeys,sizeof(k))){deliverKey(k,sizeof(k));memcpy(session.lastKeys,k,sizeof(k));}
    if(memcmp(m,session.lastMedia,sizeof(m))){deliverKey(m,sizeof(m));memcpy(session.lastMedia,m,sizeof(m));}
    if(gInjectLock){
        IOLockLock(gInjectLock);
        memcpy(gInjectKeys,k,sizeof(k));
        memcpy(gInjectMedia,m,sizeof(m));
        IOLockUnlock(gInjectLock);
    }
}
void drainInject() {
    if(!gInjectLock) return;
    for(;;) {
        InjectFrame item{};
        IOLockLock(gInjectLock);
        if(gInjectHead==gInjectTail){IOLockUnlock(gInjectLock);break;}
        item=gInjectRing[gInjectHead++%8];
        IOLockUnlock(gInjectLock);
        if(!session.online) continue;
        if(item.cmd==1){++session.keyPackets;session.keys.keyboard(item.data);sendKeys();}
        else if(item.cmd==2){++session.keyPackets;session.keys.consumer(item.data);sendKeys();}
        IOLockLock(gInjectLock);
        ++gInjected;
        IOLockUnlock(gInjectLock);
    }
}
void releaseInput() {
    session.keys={};sendKeys();
    releaseTouch();
}
void removeHids() {
    releaseInput();
    if (auto *h = devices[1]) {
        IOLockLock(h->featureLock);
        h->closed = true;
        IOLockUnlock(h->featureLock);
    }
    for(auto &h:devices) if(h){h->terminate(kIOServiceSynchronous);h->release();h=nullptr;}
    session.online=false;
    __atomic_store_n(&gHidOnline,false,__ATOMIC_RELEASE);
}
bool publishHids() {
    for(unsigned i=0;i<2;++i){
        ErhaiCoverHID *h=new ErhaiCoverHID;
        if(!h || !h->init()){if(h)h->release();removeHids();return false;}
        h->trackpad=i!=0;
        if (h->trackpad) {
            h->featureLock = IOLockAlloc();
            h->input = IOBufferMemoryDescriptor::withCapacity(sizeof(erhaimt::InputReport::bytes),kIODirectionNone);
            if (!h->featureLock || !h->input) {h->release(); removeHids(); return false;}
            session.touchEpoch = erhaiuart::milliseconds();
        }
        // The removable trackpad follows 613's TrackpadEmbedded=false and
        // DefaultMultitouchProperties["MT Built-In"]=false.
        h->setProperty("Built-In",i?kOSBooleanFalse:kOSBooleanTrue);
        if(!h->attach(session.owner)){h->release();removeHids();return false;}
        if(!h->start(session.owner)){h->detach(session.owner);h->release();removeHids();return false;}
        devices[i]=h;
    }
    session.online=true;++session.attachments;
    __atomic_store_n(&gHidOnline,true,__ATOMIC_RELEASE);
    count("CoverAttachments",session.attachments);
    phase("HID published");return true;
}
void frame(const uint8_t *f) {
    const unsigned cmd=f[3],n=f[4];const uint8_t *d=f+5;
    Pending &p=session.pending;
    if(f[1]==erhaiwire::host && f[2]==erhaiwire::cover) {
        ++session.hostFrames;
        if(p.command==cmd && p.crc==(unsigned(d[n])<<8|d[n+1])) {
            if(!p.echo)++session.echoes;
            p.echo=true;
        } else ++session.unmatchedHost;
        return;
    }
    if(f[1]!=erhaiwire::cover || f[2]!=erhaiwire::host)return;
    ++session.frames; session.lastRx=erhaiuart::milliseconds();
    const bool matches=p.command && cmd==unsigned(p.command)+1 && n && d[0]==p.sub;
    auto touchpad=[](int v){
        if(v<0)return;
        if(session.touchpadState>=0 && v!=session.touchpadState)++session.touchpadChanges;
        if (v == 1) releaseTouch();
        session.touchpadState=v;
    };
    if(cmd==0x2f && n>=3 && d[1]==2) {
        const int v=erhaiwire::touchpadDisabled(d,n);
        if(d[0]==1 && v>=0 && session.touchpadAtSync<0)session.touchpadAtSync=v;
        if(d[0]==5)session.heartbeatLength=n;
        touchpad(v);
    }
    if(cmd==0x39 || cmd==0x3b) {
        if(cmd==0x39) {
            ++session.passthroughFrames;
            if(n && d[0]==8)++session.versionFrames;
        } else {
            ++session.generalFrames;
            const int v=erhaiwire::touchpadStatus(d,n);
            if(v>=0){++session.touchpadReports;touchpad(v);}
        }
        const bool lcdState=cmd==0x3b && n==4 && d[0]==2 && d[1]==2;
        if(lcdState && d[2]==0 && d[3]==1)++session.awakeFrames;
        // Record only the control header and the documented LCD result.
        // The worker publishes the snapshots after releasing the serial bus.
        if(session.traceTransfers && session.receipts<sizeof(session.control)/sizeof(session.control[0])) {
            auto &r=session.control[session.receipts++];
            r.powerCycle=session.powerCycles;r.powerMs=unsigned(session.lastRx-session.powerOn);
            r.command=cmd;r.sub=n?int(d[0]):-1;r.length=n;
            r.state=lcdState?int(d[2]):-1;r.result=lcdState?int(d[3]):-1;
            r.lastCommand=session.lastCommand;r.txId=r.lastCommand?session.txAttempts:0;
            r.txMs=r.lastCommand?unsigned(session.lastRx-session.txStarted):0;
            r.waiting=p.command;r.matched=matches;
        }
    } else if(cmd!=0x2f && cmd!=1 && cmd!=2 && cmd!=3)++session.otherFrames;
    if(matches){
        if(!p.reply)++session.replies;
        p.reply=true;p.length=n;memcpy(p.payload,d,n);
    }
    if(cmd==0x2f && n>=3 && d[1]==2 && (d[0]==1 || d[0]==5)) {
        ++session.syncs;
        if(!session.synced) {
            session.synced=true;setCoverAttached(true);
            count("CoverSyncUptimeMS",session.lastRx);
            if(!session.charger.ready)session.owner->setProperty("CoverControlPhase","waiting for ADSP charger domain");
            // Publish before processing the next frame in the same RX completion.
            if (!session.online && !publishHids()) phase("HID publication failed");
        }
        if(d[0]==1 && session.heartbeat){
            session.restarted=true;session.heartbeat=false;
            session.awaitHeartbeat=session.awaitChange=false;releaseInput();
        }
        if(d[0]==5){
            session.heartbeat=true;++session.heartbeats;session.capsSeen=d[2]&1;
            if(session.awaitHeartbeat || (session.awaitChange && session.capsSeen==session.sent.target)) {
                const CapsReceipt r={session.sent.tx,session.sent.generation,session.heartbeats,session.capsSeen};
                if(session.awaitHeartbeat){session.fresh=r;session.awaitHeartbeat=false;}
                if(session.awaitChange && session.capsSeen==session.sent.target){
                    session.changed=r;session.awaitChange=false;
                }
            }
            releaseTouch();
        }
        return;
    }
    if(!session.online){if(cmd==3)++session.touchOffline;return;}
    if(cmd==1 && n>=8){++session.keyPackets;session.keys.keyboard(d);sendKeys();}
    else if(cmd==2 && n>=4){++session.keyPackets;session.keys.consumer(d);sendKeys();}
    else if(cmd==3){
        if (!touchEnabled()) {++session.touchOffline; return;}
        auto publish = [](const erhaiwire::Contacts &next) {
            devices[1]->pad.publish(next, deliverTouch);
        };
        if (devices[1]->pad.raw.update(d, n, publish)) ++session.touchPackets;
        else {
            ++session.touchRejected;session.rejectedTouchLength=n;
            memcpy(session.rejectedTouch,d,n);
        }
    }
}
void drain() {
    uint8_t scratch[256];unsigned n;
    while((n=erhaiuart::read(scratch,sizeof(scratch)))!=0){
        session.rxBytes+=n;
        for(unsigned i=0;i<n;++i) {
            if(session.traceTransfers && session.pending.command)session.pending.observe(scratch[i]);
            if(session.parser.push(scratch[i]))frame(session.parser.frame);
        }
    }
}
enum class Result { okay, tx, echo, reply, unavailable };
Result transfer(uint8_t cmd,const uint8_t *data,unsigned n,bool reply,const CapsTransfer *caps=nullptr) {
    if(session.restarted || !session.synced || !erhaicharger::stillReady(session.charger))return Result::unavailable;
    if(caps){
        session.sent=*caps;
        session.awaitHeartbeat=session.awaitChange=false;
    }
    Pending &p=session.pending;
    p={};p.command=cmd;p.sub=data[0];
    const unsigned bytes=erhaiwire::emit(p.wire,cmd,data,n,p.crc);
    const bool firstVersion=session.traceTransfers && cmd==0x38 && !session.versionObserved;
    const bool led=cmd==0x20 && data[0]==0x0d;
    const bool sampleLed=session.traceTransfers && led && !session.ledObserved;
    const bool observe=firstVersion || sampleLed;
    if(observe) {
        if(firstVersion)session.versionObserved=true;
        p.size=bytes;
        for(unsigned i=1, prefix=0;i<bytes;++i) {
            while(prefix && p.wire[i]!=p.wire[prefix])prefix=p.failure[prefix-1];
            if(p.wire[i]==p.wire[prefix])++prefix;
            p.failure[i]=uint8_t(prefix);
        }
    }
    const unsigned before=session.rxBytes;
    erhaiuart::TxObservation snapshot={};
    const auto rxIrqBefore=observe?erhaiuart::rxIrqs():erhaiuart::RxIrqObservation{};
    session.lastCommand=cmd;session.txStarted=erhaiuart::milliseconds();
    if(cmd==0x38 && !session.owner->getProperty("FirstControlUptimeMS"))count("FirstControlUptimeMS",session.txStarted);
    ++session.txAttempts;
    const uint64_t request=session.traceTransfers?capsRequest():0;
    const unsigned startHeartbeat=session.heartbeats;
    const int startBit=session.heartbeat?int(session.capsSeen):-1;
    bool txDone=bytes && erhaiuart::send(p.wire,bytes,drain,observe?&snapshot:nullptr);
    if(txDone)++session.txCompleted;
    if(led && txDone && !session.restarted) {
        session.awaitHeartbeat=true;
        session.awaitChange=session.sent.previous>=0 && session.sent.previous!=int(session.sent.target);
    }
    const unsigned during=session.rxBytes-before;
    auto finish=[&](Result result) {
        p.command=0;
        if(!led) {
            if(result==Result::tx)++session.controlTxFailures;
            if(result==Result::echo)++session.controlEchoTimeouts;
            if(result==Result::reply)++session.controlReplyTimeouts;
        }
        if(!session.traceTransfers)return result;
        char line[256],key[48];
        if(session.txAttempts<=8) {
            snprintf(key,sizeof(key),"CoverTX%u",session.txAttempts);
            snprintf(line,sizeof(line),"power=%u +%ums cmd=%#x sub=%#x rc=%u rx=%u echo=%u reply=%u led-gen=%llu target=%u source=%s heartbeat=%u/%d",
                     session.powerCycles,unsigned(session.txStarted-session.powerOn),cmd,data[0],unsigned(result),
                     session.rxBytes-before,p.echo,p.reply,(unsigned long long)(led?session.sent.generation:request>>1),
                     led?unsigned(session.sent.target):unsigned(request&1),led?(session.sent.output?"HID":"heartbeat"):"none",
                     startHeartbeat,startBit);
            session.owner->setProperty(key,line);
        }
        if(firstVersion || (sampleLed && result==Result::okay)) {
            if(sampleLed)session.ledObserved=true;
            auto store=[&](const char *field){
                snprintf(key,sizeof(key),"%s%s",firstVersion?"FirstVersion":"FirstLedEcho",field);
                session.owner->setProperty(key,line);
            };
            snprintf(line,sizeof(line),"rc=%u requested=%u wrote=%u done=%u us=%u irq-before=%#x irq-done=%#x status=%#x cmd=%#x gp=%u fifo=%#x ios=%#x",
                     unsigned(result),bytes,snapshot.bytes,snapshot.done,snapshot.elapsedUs,snapshot.irqAfterClear,snapshot.irqAtEnd,
                     snapshot.geniStatus,snapshot.command,snapshot.gpLength,snapshot.fifo,snapshot.ios);
            store("TX");
            snprintf(line,sizeof(line),"TX2=%#x RX3=%#x DIR83=%#x SUP85=%#x dir-io=%x/%x/%x macro=%#x out=%#x cfg=%#x word=%u pack=%#x/%#x",
                     snapshot.txCtl,snapshot.rxCtl,snapshot.directionCtl,snapshot.supplyCtl,snapshot.directionBefore,
                     snapshot.directionHigh,snapshot.directionLow,snapshot.ioMacro,snapshot.outputControl,snapshot.txCfg,
                     snapshot.wordLength,snapshot.pack0,snapshot.pack1);
            store("Pins");
            snprintf(line,sizeof(line),"dma-status=%#x dma-done=%u len-in=%u line-done=%u gp=%u",snapshot.dmaStatus,
                     snapshot.dmaDone,snapshot.dmaLenIn,snapshot.done,snapshot.gpLength);
            store("DMA");
            snprintf(line,sizeof(line),"high-to-cmd=%u high-to-dma=%u done-to-low=%u first=%u last=%u max-gap=%u us TX2-low/high/edges=%u/%u/%u RX3-low/high/edges=%u/%u/%u",
                     snapshot.highToCmdUs,snapshot.highToDmaUs,snapshot.doneToLowUs,snapshot.padFirstUs,
                     snapshot.padLastUs,snapshot.padMaxGapUs,snapshot.txPad.low,snapshot.txPad.high,
                     snapshot.txPad.changes,snapshot.rxPad.low,snapshot.rxPad.high,snapshot.rxPad.changes);
            store("PadActivity");
            snprintf(line,sizeof(line),"DIR83-input-low/high/edges=%u/%u/%u output-latch-low=%u ctl-first/last/changes=%#x/%#x/%u",
                     snapshot.directionPad.low,snapshot.directionPad.high,snapshot.directionPad.changes,
                     snapshot.directionLatchLow,snapshot.dirConfigs.first,snapshot.dirConfigs.last,snapshot.dirConfigs.changes);
            store("Direction");
            snprintf(line,sizeof(line),"SUP85-input-low/high/edges=%u/%u/%u output-latch-low=%u ctl-first/last/changes=%#x/%#x/%u",
                     snapshot.supplyPad.low,snapshot.supplyPad.high,snapshot.supplyPad.changes,
                     snapshot.supplyLatchLow,snapshot.supplyConfigs.first,snapshot.supplyConfigs.last,snapshot.supplyConfigs.changes);
            store("Supply");
            const auto irq=erhaiuart::rxIrqs();
            snprintf(line,sizeof(line),"force-default=%#x clk-ctrl-ro=%#x cgc=%#x loopback=%#x manual-rfr=%#x s-irq-en=%#x errors-before/after=%#x/%#x new-error-reads=%u new-overrun-reads=%u",
                     snapshot.forceDefault,snapshot.clkCtrlRo,snapshot.cgc,snapshot.loopback,snapshot.manualRfr,
                     snapshot.sIrqEnable,rxIrqBefore.errorBits,irq.errorBits,irq.errorReads-rxIrqBefore.errorReads,
                     irq.overrunReads-rxIrqBefore.overrunReads);
            store("Engine");
            snprintf(line,sizeof(line),"rx-during-tx=%u rx-through-completion=%u expected-wire-prefix=%u/%u echo=%u reply=%u",
                     during,session.rxBytes-before,p.longest,bytes,p.echo,p.reply);
            store("RX");
        }
        return result;
    };
    if(!txDone)return finish(Result::tx);
    const uint64_t echoEnd=erhaiuart::milliseconds()+50;
    uint64_t replyEnd=0;
    for(;;){
        unsigned seen=erhaiuart::generation();drain();
        const uint64_t now=erhaiuart::milliseconds();
        if(p.echo){
            if(!reply || p.reply)return finish(Result::okay);
            if(!replyEnd)replyEnd=now+100;
            if(now>=replyEnd)return finish(Result::reply);
            erhaiuart::wait(seen,unsigned(replyEnd-now));
        } else {
            if(now>=echoEnd)return finish(Result::echo);
            erhaiuart::wait(seen,unsigned(echoEnd-now));
        }
    }
}
bool version(char (&text)[65]) {
    const uint8_t query[]={8,1,1};
    Result res=transfer(0x38,query,sizeof(query),true);
    const auto &p=session.pending;
    if(res!=Result::okay || p.length<3 || p.payload[1]<2 || p.payload[1]-1u>p.length-2) {
        return false;
    }
    const unsigned chars=p.payload[1]-1;
    if(chars>64)return false;
    for(unsigned i=0;i<chars;++i) {
        const char c=char(p.payload[i+2]);if(c<32 || c>126)return false;text[i]=c;
    }
    text[chars]=0;return true;
}
bool awake(unsigned attempts=3) {
    const uint8_t payload[]={2,1,0};
    for(unsigned i=0;i<attempts;++i) {
        Result r=transfer(0x3a,payload,sizeof(payload),true);
        if(r==Result::reply && i+1<attempts)continue;
        const auto &p=session.pending;
        return r==Result::okay && p.length>=4 && p.payload[2]==0 && p.payload[3]==1;
    }
    return false;
}
// The cover reports a touchpad switch in its sync and heartbeat packets and
// takes 0x3a/0x11 to set it (vendor pogo_keyboard_set_touch_status). macOS has
// no control for it, so each control session starts by switching the touchpad
// on; a later change reported by the cover is left alone.
void switchTouchpadOn() {
    const int before=session.touchpadState;
    const Result r=transfer(0x3a,erhaiwire::touchpadOn,sizeof(erhaiwire::touchpadOn),true);
    if(r==Result::unavailable)return;
    session.touchpadOnSent=true;
    const auto &p=session.pending;
    char line[128];
    snprintf(line,sizeof(line),"rc=%u ack=%d before=%d uptime=%llu junk=%u touch-headers=%u",unsigned(r),
             r==Result::okay && p.length>=3?int(p.payload[2]):-1,before,(unsigned long long)erhaiuart::milliseconds(),
             session.parser.junk,session.parser.touchHeaders);
    session.owner->setProperty("CoverTouchpadOn",line);
}
void clearControls(const char *state) {
    session.knownVersion=session.knownAwake=session.businessEcho=false;
    session.awaitHeartbeat=session.awaitChange=false;session.touchpadOnSent=false;
    session.sent={};session.echoed={};session.fresh={};session.changed={};
    session.owner->setProperty("CoverControlReady",kOSBooleanFalse);
    session.owner->setProperty("CoverAwakeConfirmed",kOSBooleanFalse);
    session.owner->removeProperty("CoverFirmware");
    session.owner->removeProperty("FirstControlUptimeMS");
    session.owner->removeProperty("BusinessTransportReadyUptimeMS");
    session.owner->removeProperty("BusinessTransportReadyTX");
    session.owner->removeProperty("ControlReadyUptimeMS");
    session.owner->removeProperty("InitialVersionConfirmed");
    session.owner->removeProperty("InitialAwakeConfirmed");
    session.owner->removeProperty("CoverTouchpadOn");
    session.owner->setProperty("CoverControlPhase",state);
}
void queryControls(bool afterBusinessEcho=false) {
    char fw[65]={};
    bool identified=session.knownVersion || version(fw);
    const bool awakeConfirmed=session.knownAwake || awake(afterBusinessEcho?1:3);
    // Preserve the initial handshake on a newly confirmed awake transition.
    if(!afterBusinessEcho && !identified && awakeConfirmed)identified=version(fw);
    if(session.restarted || !erhaicharger::stillReady(session.charger))return;
    if(identified && !session.knownVersion)session.owner->setProperty("CoverFirmware",fw);
    session.knownVersion=identified;session.knownAwake=awakeConfirmed;
    if(!afterBusinessEcho) {
        session.owner->setProperty("InitialVersionConfirmed",identified?kOSBooleanTrue:kOSBooleanFalse);
        session.owner->setProperty("InitialAwakeConfirmed",awakeConfirmed?kOSBooleanTrue:kOSBooleanFalse);
    }
    if(identified && awakeConfirmed)count("ControlReadyUptimeMS",erhaiuart::milliseconds());
    session.owner->setProperty("CoverAwakeConfirmed",awakeConfirmed?kOSBooleanTrue:kOSBooleanFalse);
    session.owner->setProperty("CoverControlReady",(identified && awakeConfirmed)?kOSBooleanTrue:kOSBooleanFalse);
    const char *control=identified?(awakeConfirmed?"ready":"awake acknowledgment missing"):
        (awakeConfirmed?"version response missing":"version and awake responses missing");
    session.owner->setProperty("CoverControlPhase",control);
}
bool leds(uint64_t generation,bool target,bool output) {
    const CapsTransfer caps={session.txAttempts+1,generation,session.heartbeats,target,output,session.heartbeat?int(session.capsSeen):-1};
    const uint8_t command[]={0x0d,4,uint8_t(target),0,0,0};
    Result result=transfer(0x20,command,sizeof(command),false,&caps);
    if(result==Result::unavailable)return false;
    if(result==Result::okay){
        ++session.ledEchoes;session.echoed=session.sent;
        // The charger domain admits requests. This independent business echo
        // establishes that the shared data line is returning host frames.
        if(!session.businessEcho && !session.restarted && erhaicharger::stillReady(session.charger)){
            session.businessEcho=true;
            count("BusinessTransportReadyUptimeMS",erhaiuart::milliseconds());
            count("BusinessTransportReadyTX",session.sent.tx);
            if(!session.knownVersion || !session.knownAwake)queryControls(true);
        }
    } else ++session.ledFailures;
    return true;
}
void worker(void *,wait_result_t) {
    session.touchpadState=session.touchpadAtSync=-1;
    while (!enterWorker()) {
        unsigned seen = erhaiuart::generation();
        if (!enterWorker()) erhaiuart::wait(seen, 200);
    }
    if(!erhaiuart::setupPins()){parkWorker(true);phase("connector registers unavailable");return;}
    setCoverAttached(false);
    session.owner->setProperty("ChargerReady",kOSBooleanFalse);
    bool watching=erhaicharger::subscribe();
    session.owner->setProperty("ChargerSubscription",watching?kOSBooleanTrue:kOSBooleanFalse);
    clearControls("disconnected");
    session.owner->setProperty("CoverSupplyEnabled",kOSBooleanFalse);
    uint64_t debounceTicks;
    nanoseconds_to_absolutetime(uint64_t(erhaiboard::hall_debounce_ms) * NSEC_PER_MSEC, &debounceTicks);
    erhaiwire::HallSwitch hallSwitch{debounceTicks};
    unsigned lows=0,highs=0;
    uint64_t seenLeds=0;
    bool recheck=false,lastSense=false,senseKnown=false;
    bool powered=false,handshakeAttempted=false;
    uint64_t poweredAt=0,lastStats=0,lastLed=0,rxBefore=0,nextSample=0;
    phase("waiting for unpowered attach sense");
    for(;;) {
        unsigned seen=erhaiuart::generation();uint64_t now=erhaiuart::milliseconds();
        if(!enterWorker()){
            hallSwitch.discardPending();
            if(powered){
                releaseInput();
                erhaiuart::power(false);session.owner->setProperty("CoverSupplyEnabled",kOSBooleanFalse);
                if(!erhaiuart::stop()){
                    parkWorker(false);phase("DMA quiescence unconfirmed");counts();return;
                }
                powered=false;recheck=false;senseKnown=false;highs=lows=0;
            }
            parkWorker(true);
            erhaiuart::wait(seen,200);continue;
        }
        syncAttachSim();
        drainInject();
        const int hall=erhaiuart::hallOpen();
        if(hallSwitch.update(hall, mach_absolute_time())){
            piano_s2idle_hall_changed(hall != 0, erhaiboard::hall_debounce_ms);
            session.hallClosed = !hall;
            if (!hall) releaseTouch();
            count("piano-keyboard-hall",unsigned(hall));
            session.owner->messageClients(kIOMessageServicePropertyChange,const_cast<char *>("piano-keyboard-hall"));
            IOLog("ErhaiKeyboard: hall %s\n",hall?"open":"closed");
        }
        if(erhaicharger::refresh(session.charger)){
            handshakeAttempted=false;
            clearControls(session.charger.ready?"waiting for cover sync":"waiting for ADSP charger domain");
            session.owner->setProperty("ChargerReady",session.charger.ready?kOSBooleanTrue:kOSBooleanFalse);
            count("ChargerStateSequence",session.charger.sequence);count("ChargerGeneration",session.charger.generation);
            count("ChargerStateUptimeMS",session.charger.uptimeMs);
        }
        if(!powered){
            if(now<nextSample){erhaiuart::wait(seen,unsigned(nextSample-now));continue;}
            const bool low=erhaiuart::detected();
            if(!senseKnown || low!=lastSense) {
                session.owner->setProperty("UnpoweredDetectLow",low?kOSBooleanTrue:kOSBooleanFalse);
                lastSense=low;senseKnown=true;
            }
            nextSample=now+(recheck?50:20);
            if(low){highs=0;if(lows<12)++lows;}
            else {
                lows=0;if(highs<20)++highs;
                if(highs>=(recheck?20u:3u)){
                    recheck=false;
                    if(session.online){
                        removeHids();
                        setCoverAttached(false);
                        clearControls("disconnected");
                    }
                }
            }
            if(lows>=(recheck?12u:6u)){
                ++session.powerCycles;phase("configuring SE0");
                if(!erhaiuart::start(session.owner)){parkWorker(erhaiuart::stop());phase("UART setup failed");counts();return;}
                session.parser.reset();session.synced=session.heartbeat=session.restarted=false;
                session.pending={};session.lastRx=poweredAt=erhaiuart::milliseconds();rxBefore=session.rxBytes;
                session.powerOn=poweredAt;session.lastCommand=0;
                session.touchpadState=session.touchpadAtSync=-1;
                handshakeAttempted=false;powered=true;
                erhaiuart::power(true);session.owner->setProperty("CoverSupplyEnabled",kOSBooleanTrue);phase("powered, receiving sync");
                continue;
            }
            erhaiuart::wait(seen,unsigned(nextSample-now));continue;
        }
        syncTouchMode();
        drain();now=erhaiuart::milliseconds();
        if(session.restarted){
            session.restarted=false;handshakeAttempted=false;clearControls("waiting for ADSP charger domain");
        }
        if(session.synced && !handshakeAttempted && session.charger.ready){
            handshakeAttempted=true;
            clearControls("querying cover");queryControls();
            lastLed=0;
            counts();now=erhaiuart::milliseconds();
        }
        if(session.online && session.charger.ready && !session.restarted){
            const uint64_t request=capsRequest();
            const uint64_t generation=request>>1;
            const bool caps=request&1;
            if(generation!=seenLeds || (session.heartbeat && session.capsSeen!=caps && now-lastLed>=1000)){
                if(leds(generation,caps,generation!=seenLeds)){seenLeds=generation;lastLed=now;}
            }
            // A confirmed awake exchange proves the line carries host frames.
            if(session.knownAwake && !session.touchpadOnSent){switchTouchpadOn();counts();}
        }
        now=erhaiuart::milliseconds();
        if(now-poweredAt>=2000 && now-session.lastRx>=500){
            if(session.online)removeHids();
            setCoverAttached(false);clearControls("disconnected");
            erhaiuart::power(false);session.owner->setProperty("CoverSupplyEnabled",kOSBooleanFalse);
            if(!erhaiuart::stop()){parkWorker(false);phase("DMA quiescence unconfirmed");counts();return;}
            powered=false;recheck=true;senseKnown=false;highs=lows=0;
            count("RXBytesLastPowerCycle",session.rxBytes-rxBefore);counts();
            phase("waiting for unpowered attach sense");continue;
        }
        if(now-lastStats>=1000){counts();lastStats=now;}
        erhaiuart::wait(seen,50);
    }
}
}
class ErhaiKeyboard : public IOService {
    OSDeclareDefaultStructors(ErhaiKeyboard);
public:
    bool start(IOService *provider) override {
        if(!IOService::start(provider) || coverSession().owner)return false;
        uint32_t trace=0, sim=0;
        coverSession().traceTransfers=PE_parse_boot_argn("erhai-keyboard-trace",&trace,sizeof(trace)) && trace==1;
        if(PE_parse_boot_argn("erhai-keyboard-sim",&sim,sizeof(sim)) && sim==1) registerAttachSimSysctl();
        powerLock=IOLockAlloc();
        if(!powerLock)return false;
        coverSession().owner=this;
        static IOPMPowerState states[2]={
            {kIOPMPowerStateVersion1,0,0,0,0,0,0,0,0,0,0,0},
            {kIOPMPowerStateVersion1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0},
        };
        PMinit();
        if(auto *plat=IOService::getPlatform())plat->PMRegisterDevice(provider,this);
        thread_t t=THREAD_NULL;
        if(registerPowerDriver(this,states,2)!=kIOReturnSuccess || changePowerStateTo(1)!=kIOReturnSuccess ||
           kernel_thread_start(worker,nullptr,&t)!=KERN_SUCCESS){
            PMstop();coverSession().owner=nullptr;IOLockFree(powerLock);return false;
        }
        thread_deallocate(t);retain();
        registerService();return true;
    }
    IOReturn setPowerState(unsigned long state,IOService *) override {
        IOLockLock(powerLock);
        coverPower.sleeping = state == 0;
        erhaiuart::notify();
        if(coverPower.sleeping){
            uint64_t deadline;
            clock_interval_to_deadline(500,kMillisecondScale,&deadline);
            while(coverPower.owned && !coverPower.fault){
                if(IOLockSleepDeadline(powerLock,&coverPower.owned,deadline,THREAD_UNINT)==THREAD_TIMED_OUT)break;
            }
            if(coverPower.owned && piano_sleep_enabled()){
                const char *why=coverPower.fault ? "UART DMA quiescence unconfirmed" : "cover worker still owns UART";
                bool veto=piano_s2idle_veto_held("ErhaiKeyboard",why);
                IOLog("ErhaiKeyboard: %s (%s)\n",why,veto?"transaction cancelled":"persistent hold");
            }
        } else {
            __atomic_store_n(&attachSim,-1,__ATOMIC_RELEASE);
        }
        IOLockUnlock(powerLock);
        return kIOPMAckImplied;
    }
};
OSDefineMetaClassAndStructors(ErhaiKeyboard,IOService)
