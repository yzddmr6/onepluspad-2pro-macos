// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 DisplayPort Alt-Mode service. PMIC GLINK port notifications feed the
// portable DpHotplug model; Sm8750DpBridge owns all MMIO. Runtime staging:
//   sysctl kern.sm8750_dp=0 off, 1 AUX + DPCD/EDID, 2 + link training + TPG,
//   3/4 + DPU INTF0 external scanout (2560x1440@120 to 0xE4000000; needs the
//   sm8750-dp-ext=1 second NativeGopDisplay instance on the display side).
//   kern.sm8750_dp_force=1 ignores HPD and uses sm8750_dp_lanes/orient.
// Default is off: the service maps MMIO windows but touches no register until
// a mode is requested or a real DP Alt-Mode notification arrives.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <string.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <Sm8750AdspContract.h>
#include "DpPort.h"
#include "Sm8750DpBridge.h"
#include "Sm8750DpOut.h"

SYSCTL_DECL(_kern);

class Sm8750Dp : public IOService {
    OSDeclareDefaultStructors(Sm8750Dp)
public:
    bool start(IOService *provider) override;
    using IOService::callPlatformFunction;
    IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override;

private:
    static Sm8750Dp *sSelf;
    static void event(void *context, const Sm8750PortEvent *event);
    static void worker(void *context, wait_result_t result);
    static int modeSysctl(struct sysctl_oid *oid, void *arg1, int arg2, struct sysctl_req *req);
    static int forceSysctl(struct sysctl_oid *oid, void *arg1, int arg2, struct sysctl_req *req);
    static int lanesSysctl(struct sysctl_oid *oid, void *arg1, int arg2, struct sysctl_req *req);
    static int orientSysctl(struct sysctl_oid *oid, void *arg1, int arg2, struct sysctl_req *req);
    static int skipTpgSysctl(struct sysctl_oid *oid, void *arg1, int arg2, struct sysctl_req *req);
    static int phyOnlySysctl(struct sysctl_oid *oid, void *arg1, int arg2, struct sysctl_req *req);
    static int timingSysctl(struct sysctl_oid *oid, void *arg1, int arg2, struct sysctl_req *req);
    static bool registerOid(struct sysctl_oid &oid, const char *name, const char *description,
                            int (*handler)(struct sysctl_oid *, void *, int, struct sysctl_req *));
    void queue();
    void updateProperties();
    void applyForce();

    IOLock *fLock;
    thread_t fThread;
    bool fExit;
    bool fPending;
    bool fIrq;
    bool fHavePort;
    sm8750dp::PortState fPort;
    sm8750dpbridge::DpBridge fBridge;
    bool fForceEnabled;
    uint32_t fForceLanes;
    uint32_t fForceOrientation;
    struct sysctl_oid fModeOid;
    struct sysctl_oid fForceOid;
    struct sysctl_oid fLanesOid;
    struct sysctl_oid fOrientOid;
    struct sysctl_oid fSkipTpgOid;
    struct sysctl_oid fPhyOnlyOid;
    struct sysctl_oid fTimingOid;
};

OSDefineMetaClassAndStructors(Sm8750Dp, IOService)
Sm8750Dp *Sm8750Dp::sSelf = nullptr;

bool Sm8750Dp::registerOid(struct sysctl_oid &oid, const char *name, const char *description,
                           int (*handler)(struct sysctl_oid *, void *, int, struct sysctl_req *))
{
    bzero(&oid, sizeof oid);
    oid.oid_parent = &sysctl__kern_children;
    oid.oid_number = OID_AUTO;
    oid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oid.oid_name = name;
    oid.oid_handler = handler;
    oid.oid_fmt = "I";
    oid.oid_descr = description;
    oid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oid);
    return true;
}

void Sm8750Dp::queue()
{
    if (!fLock) return;
    IOLockLock(fLock);
    fPending = true;
    IOLockWakeup(fLock, &fPending, false);
    IOLockUnlock(fLock);
}

void Sm8750Dp::applyForce()
{
    fBridge.setForce(fForceEnabled, fForceLanes, fForceOrientation);
}

int Sm8750Dp::modeSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (!sSelf) return EINVAL;
    int value = int(sSelf->fBridge.enableMode());
    const int error = sysctl_handle_int(oid, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 4) return EINVAL;
    sSelf->fBridge.setEnableMode(uint32_t(value));
    IOLog("Sm8750Dp: sysctl mode=%d\n", value);
    sSelf->queue();
    return 0;
}

int Sm8750Dp::forceSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (!sSelf) return EINVAL;
    int value = sSelf->fForceEnabled ? 1 : 0;
    const int error = sysctl_handle_int(oid, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value != 0 && value != 1) return EINVAL;
    sSelf->fForceEnabled = value != 0;
    sSelf->applyForce();
    sSelf->queue();
    return 0;
}

int Sm8750Dp::lanesSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (!sSelf) return EINVAL;
    int value = int(sSelf->fForceLanes);
    const int error = sysctl_handle_int(oid, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value != 1 && value != 2 && value != 4) return EINVAL;
    sSelf->fForceLanes = uint32_t(value);
    sSelf->applyForce();
    sSelf->queue();
    return 0;
}

int Sm8750Dp::orientSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (!sSelf) return EINVAL;
    int value = int(sSelf->fForceOrientation);
    const int error = sysctl_handle_int(oid, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value != 0 && value != 1) return EINVAL;
    sSelf->fForceOrientation = uint32_t(value);
    sSelf->applyForce();
    sSelf->queue();
    return 0;
}

int Sm8750Dp::skipTpgSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (!sSelf) return EINVAL;
    int value = sSelf->fBridge.skipTpg() ? 1 : 0;
    const int error = sysctl_handle_int(oid, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value != 0 && value != 1) return EINVAL;
    sSelf->fBridge.setSkipTpg(value == 1);
    IOLog("Sm8750Dp: sysctl skip_tpg=%d\n", value);
    sSelf->queue();
    return 0;
}

int Sm8750Dp::phyOnlySysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (!sSelf) return EINVAL;
    int value = int(sSelf->fBridge.phyOnly());
    const int error = sysctl_handle_int(oid, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 2) return EINVAL;
    sSelf->fBridge.setPhyOnly(uint32_t(value));
    IOLog("Sm8750Dp: sysctl phy_only=%d\n", value);
    sSelf->queue();
    return 0;
}

// fix7: the external timing element selected (1000 = 120 Hz, 1001 = 100 Hz, 1002 = 60 Hz). A debug/test entry
// to the same request NativeGopDisplay sends via callPlatformFunction("Sm8750DpTiming"); the DP worker retimes
// a live stream in place (HBR3 x2 stays trained) or uses it for the next start. Read returns the requested ID.
int Sm8750Dp::timingSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (!sSelf) return EINVAL;
    int value = int(sSelf->fBridge.requestedTimingId());
    const int error = sysctl_handle_int(oid, &value, 0, req);
    if (error || !req->newptr) return error;
    if (!sm8750dp::validDpTimingId(uint32_t(value))) return EINVAL;
    sSelf->fBridge.setRequestedTimingId(uint32_t(value));
    IOLog("Sm8750Dp: sysctl timing=%d (%u Hz)\n", value, sm8750dp::dpTimingRefreshHz(uint32_t(value)));
    sSelf->queue();
    return 0;
}

void Sm8750Dp::event(void *context, const Sm8750PortEvent *raw)
{
    auto *self = static_cast<Sm8750Dp *>(context);
    if (!self || !self->fLock || !raw) return;
    const uint32_t length = raw->length < SM8750_PORT_EVENT_MAX ? raw->length : SM8750_PORT_EVENT_MAX;
    const sm8750dp::PortEvent e = sm8750dp::decodePortEvent(raw->data, length);
    if (!e.valid || e.port != 0) return;
    IOLockLock(self->fLock);
    (void)sm8750dp::portStep(self->fPort, e);
    self->fHavePort = true;
    if (e.dp && e.irq) self->fIrq = true;
    self->fPending = true;
    IOLockWakeup(self->fLock, &self->fPending, false);
    IOLockUnlock(self->fLock);
}

void Sm8750Dp::worker(void *context, wait_result_t)
{
    auto *self = static_cast<Sm8750Dp *>(context);
    for (;;) {
        sm8750dp::PortState port = {};
        bool havePort = false;
        bool irq = false;
        IOLockLock(self->fLock);
        while (!self->fPending && !self->fExit)
            IOLockSleep(self->fLock, &self->fPending, THREAD_UNINT);
        if (self->fExit) {
            IOLockUnlock(self->fLock);
            break;
        }
        self->fPending = false;
        port = self->fPort;
        havePort = self->fHavePort;
        irq = self->fIrq;
        self->fIrq = false;
        IOLockUnlock(self->fLock);

        // Reference Opd2515Dp transient-HPD-low debounce: a low seen within 2.5 s of a
        // successful stream start is often a bounce; wait 300 ms and ignore it if HPD is back.
        const bool wasLive = self->fBridge.linkUp() || (self->fBridge.activeMode() >= 2u);
        if (havePort && !port.hpd && wasLive) {
            const uint64_t now = sm8750dpbridge::dpNowMs();
            const uint64_t last = self->fBridge.lastLinkChangeMs();
            if (now >= last && (now - last) < 2500ULL) {
                IOSleep(300);
                IOLockLock(self->fLock);
                const sm8750dp::PortState again = self->fPort;
                const bool haveAgain = self->fHavePort;
                IOLockUnlock(self->fLock);
                if (haveAgain && again.hpd) {
                    IOLog("Sm8750Dp: transient HPD low debounced\n");
                    self->fBridge.reconcile(again, true, false);
                    self->updateProperties();
                    continue;
                }
                port = again;
                havePort = haveAgain;
            }
        }

        self->fBridge.reconcile(port, havePort, irq);
        self->updateProperties();

        // A failed training attempt asks for up to two delayed, full-rebuild retries
        // (reconcile() powerDown()+powerUp()s before retraining when fRetrainDirty is set).
        for (unsigned retry = 0; retry < 2u && self->fBridge.retryWanted() && !self->fExit; ++retry) {
            IOSleep(600);
            IOLockLock(self->fLock);
            port = self->fPort;
            havePort = self->fHavePort;
            self->fIrq = false;
            IOLockUnlock(self->fLock);
            if (!havePort || !port.hpd) {
                self->fBridge.cancelRetry();
                break;
            }
            self->fBridge.reconcile(port, havePort, false);
            self->updateProperties();
        }
    }
}

void Sm8750Dp::updateProperties()
{
    char status[192];
    fBridge.formatStatus(status, sizeof status);
    setProperty("DPStatus", status);
    setProperty("DPTimingModeId", uint64_t(fBridge.timingId()), 32);
    setProperty("DPRequestedTimingId", uint64_t(fBridge.requestedTimingId()), 32);
    setProperty("DPEnableMode", uint64_t(fBridge.enableMode()), 32);
    setProperty("DPLink", fBridge.linkUp() ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("DPActiveMode", uint64_t(fBridge.activeMode()), 32);
    setProperty("DPIntr1", uint64_t(fBridge.intrStatus1()), 32);
    setProperty("DPIntr2", uint64_t(fBridge.intrStatus2()), 32);
    setProperty("DPCdMaxRate", uint64_t(fBridge.dpcdMaxRate()), 32);
    setProperty("DPCdMaxLanes", uint64_t(fBridge.dpcdMaxLanes()), 32);
    const int edidStatus = fBridge.edidParseResult();
    if (edidStatus >= 0) setProperty("DPEdidParseStatus", uint64_t(edidStatus), 32);
    size_t edidLength = 0;
    const uint8_t *edid = fBridge.edidBytes(&edidLength);
    if (edid && edidLength) {
        char hex[513];
        static const char digits[] = "0123456789abcdef";
        const size_t count = edidLength > 256 ? 256 : edidLength;
        for (size_t i = 0; i < count; ++i) {
            hex[2 * i] = digits[edid[i] >> 4];
            hex[2 * i + 1] = digits[edid[i] & 0x0f];
        }
        hex[2 * count] = '\0';
        setProperty("DPEdidHex", hex);
        setProperty("DPEdidLength", uint64_t(edidLength), 32);
    }
    if (fHavePort) {
        const sm8750dp::PlugPlan plan = sm8750dp::plugPlan(fPort);
        setProperty("HPD", fPort.hpd ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("AltMode", fPort.dp ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("LaneCount", uint64_t(plan.lanes), 32);
        setProperty("Orientation", uint64_t(fPort.orientation), 32);
    }
}

// fix6: the external display's double-buffer flip and its optional vblank gate, called by the second NativeGopDisplay instance
// through callPlatformFunction("Sm8750DpExtFlip" / "Sm8750DpExtVblank", ...; the two kexts share no link dependency):
//   Sm8750DpExtFlip   p1 = physical address of the back buffer; p2 = uint32_t *latchUs (optional). kIOReturnSuccess once
//                     DMA0 SRC0 latched at a frame boundary; kIOReturnTimeout otherwise (the front stays).
//   Sm8750DpExtVblank p1 = lead in us; p2 = uint32_t *waitedUs (optional). kIOReturnSuccess when the wait ran; unsupported
//                     when the line counter did not read an in-frame value (the copy then starts at once).
IOReturn Sm8750Dp::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
    // fix7: NativeGopDisplay (a separate kext) reports the timing element WindowServer selected:
    // p1 = 1000 (120 Hz) / 1001 (100 Hz) / 1002 (60 Hz). Record it and wake the worker; a live stream is retimed
    // in place and the link stays trained. Returns kIOReturnBadArgument for an unknown ID.
    if (name && name->isEqualTo("Sm8750DpTiming")) {
        if (!sSelf) return kIOReturnNotReady;
        const uint32_t timingId = uint32_t(reinterpret_cast<uintptr_t>(p1));
        if (!sm8750dp::validDpTimingId(timingId)) return kIOReturnBadArgument;
        sSelf->fBridge.setRequestedTimingId(timingId);
        IOLog("Sm8750Dp: timing request %u (%u Hz)\n", timingId, sm8750dp::dpTimingRefreshHz(timingId));
        sSelf->queue();
        return kIOReturnSuccess;
    }
    if (name && name->isEqualTo("Sm8750DpExtFlip")) {
        uint32_t latchUs = 0;
        const bool ok = sm8750dpout::flipTo(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p1)), &latchUs);
        if (p2) *static_cast<uint32_t *>(p2) = latchUs;
        return ok ? kIOReturnSuccess : kIOReturnTimeout;
    }
    if (name && name->isEqualTo("Sm8750DpExtVblank")) {
        uint32_t waited = 0;
        const bool ok = sm8750dpout::waitFrameLead(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p1)), &waited);
        if (p2) *static_cast<uint32_t *>(p2) = waited;
        return ok ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

bool Sm8750Dp::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    sSelf = this;
    fLock = IOLockAlloc();
    if (!fLock) return false;
    fExit = false;
    fPending = false;
    fIrq = false;
    fHavePort = false;
    bzero(&fPort, sizeof fPort);
    fForceEnabled = false;
    fForceLanes = 4;
    fForceOrientation = 0;
    bzero(&fModeOid, sizeof fModeOid);
    bzero(&fForceOid, sizeof fForceOid);
    bzero(&fLanesOid, sizeof fLanesOid);
    bzero(&fOrientOid, sizeof fOrientOid);
    bzero(&fSkipTpgOid, sizeof fSkipTpgOid);
    bzero(&fPhyOnlyOid, sizeof fPhyOnlyOid);
    bzero(&fTimingOid, sizeof fTimingOid);

    uint32_t mode = 0, force = 0, lanes = 4, orientation = 0;
    PE_parse_boot_argn("sm8750-dp", &mode, sizeof mode);
    PE_parse_boot_argn("sm8750-dp-force", &force, sizeof force);
    PE_parse_boot_argn("sm8750-dp-lanes", &lanes, sizeof lanes);
    PE_parse_boot_argn("sm8750-dp-orient", &orientation, sizeof orientation);
    if (mode > 4u) mode = 0;
    if (lanes != 1u && lanes != 2u && lanes != 4u) lanes = 4;
    fForceEnabled = force != 0;
    fForceLanes = lanes;
    fForceOrientation = orientation ? 1u : 0u;
    fBridge.setEnableMode(mode);
    applyForce();
    if (!fBridge.init()) IOLog("Sm8750Dp: MMIO map failed; DP stays unavailable\n");
    fBridge.setOwner(this);

    registerOid(fModeOid, "sm8750_dp", "SM8750 DisplayPort mode: 0 off, 1 AUX+EDID, 2 TPG, 3/4 DPU extern 1080p", modeSysctl);
    registerOid(fForceOid, "sm8750_dp_force", "Ignore HPD and force a plugged DP port", forceSysctl);
    registerOid(fLanesOid, "sm8750_dp_lanes", "Forced DP lane count (1/2/4)", lanesSysctl);
    registerOid(fOrientOid, "sm8750_dp_orient", "Forced USB-C orientation (0 normal, 1 flip)", orientSysctl);
    registerOid(fSkipTpgOid, "sm8750_dp_skip_tpg", "Debug: skip TPG/stream stage after PHY + link training (0/1)", skipTpgSysctl);
    registerOid(fPhyOnlyOid, "sm8750_dp_phy_only", "Debug stage: 0 normal, 1 link clocks only, 2 full configurePhy only", phyOnlySysctl);
    registerOid(fTimingOid, "sm8750_dp_timing", "External stream timing ID: 1000=120Hz, 1001=100Hz, 1002=60Hz (same as the IOMFB timing element)", timingSysctl);

    static const Sm8750PortClient client = {event};
    if (sm8750_port_events(&client, this) < 0) {
        IOLog("Sm8750Dp: port event registration failed (all client slots in use)\n");
        return false;
    }
    retain(); // PortEvents has no unregister API; the callback owner is resident.

    thread_t thread = nullptr;
    if (kernel_thread_start(worker, this, &thread) != KERN_SUCCESS) {
        IOLog("Sm8750Dp: worker thread failed\n");
        return false;
    }
    fThread = thread;
    registerService();
    IOLog("Sm8750Dp: ready mode=%u force=%u lanes=%u orient=%u\n", mode, force ? 1u : 0u, lanes,
          orientation ? 1u : 0u);
    if (mode) queue();
    return true;
}
