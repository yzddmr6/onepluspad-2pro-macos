// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 DisplayPort hardware bridge. The link/EDID/mode algorithms are the
// portable model in DpHotplug.h; this file is the MMIO adapter for SM8750.
#include "Sm8750DpBridge.h"
#include "Sm8750DpHw.h"
#include "DpQmpPhy.h"
#include "DpEdid.h"
#include "DpExternalModes.h"
#include "Sm8750DpOut.h"

#include <IOKit/IOService.h>
#include <stdarg.h>
#include <string.h>

extern "C" int erhai_usbss_set_dp_mode(bool dp, bool usb, uint8_t orientation);

using namespace sm8750dp;

namespace sm8750dpbridge {

namespace {

inline uint32_t mmioRd32(volatile uint8_t *base, uint32_t off)
{
    uint32_t value = 0;
    const uintptr_t address = reinterpret_cast<uintptr_t>(base) + off;
    __asm__ volatile("ldr %w0, [%1]\n\tdsb ld" : "=r"(value) : "r"(address) : "memory");
    return value;
}

inline void mmioWr32(volatile uint8_t *base, uint32_t off, uint32_t value)
{
    const uintptr_t address = reinterpret_cast<uintptr_t>(base) + off;
    __asm__ volatile("dsb st\n\tstr %w0, [%1]\n\tdsb sy" : : "r"(value), "r"(address) : "memory");
}

constexpr uint32_t kGdscCollapse = 1u << 0;
constexpr uint32_t kGdscHwControl = 1u << 1;
constexpr uint32_t kGdscSwOverride = 1u << 2;
constexpr uint32_t kGdscPowerUpComplete = 1u << 16;
constexpr uint32_t kCbcEnable = 1u << 0;
constexpr uint32_t kCbcOff = 1u << 31;

constexpr uint32_t kLinkCfgLanesShift = 4;
constexpr uint32_t kLinkCfgRateBits = 0x107u;
constexpr uint32_t kLinkCfgEnhanced = 1u << 6;
constexpr uint32_t kLinkMainlinkEnable = 1u << 0;
constexpr uint32_t kLinkMainlinkReset = 1u << 1;
constexpr uint32_t kLinkMainlinkFbBoundary = 1u << 25;
constexpr uint32_t kLinkStateSendVideo = 0x80u;
constexpr uint32_t kLinkMisc8bpcRgbSync = 0x21u;

constexpr uint32_t kPhyTxLaneCtl01 = 0x78, kPhyTxLaneCtl23 = 0x9c;
constexpr uint32_t kSerdesBias = 0x17u;
constexpr uint32_t kSerdesAuxIntMaskBits = 0x1fu;
inline uint32_t encodeDpAuxTrans(bool native, bool read, bool noStop)
{
    uint32_t value = kHwAuxTransGo;
    if (!native) {
        value |= kHwAuxTransI2c;
        if (noStop) value |= kHwAuxTransNoStop;
        if (!read) value |= kHwAuxTransNoAddr;
    }
    return value;
}

} // namespace

DpBridge::DpBridge()
{
    fIo.bridge = this;
}

void DpBridge::note(const char *fmt, ...)
{
    char buffer[192];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof buffer, fmt, args);
    va_end(args);
    IOLog("Sm8750Dp: %s\n", buffer);
}

uint32_t DpBridge::rd(volatile uint8_t *base, uint32_t off)
{
    return mmioRd32(base, off);
}

void DpBridge::wr(volatile uint8_t *base, uint32_t off, uint32_t value)
{
    mmioWr32(base, off, value);
}

bool DpBridge::waitBits(volatile uint8_t *base, uint32_t off, uint32_t mask, uint32_t value,
                        uint32_t tries, uint32_t delayUs)
{
    for (uint32_t i = 0; i < tries; ++i) {
        if ((rd(base, off) & mask) == value) return true;
        IODelay(delayUs);
    }
    return false;
}

// The reference DP driver (Opd2515Dp waitIntr2Bit) acknowledges readyVideo by writing
// (bit << 1) | (value & enables) to INTR_STATUS2. The DP controller's interrupt is wired to
// MDSS hwirq 12, shared with the built-in panel; leaving a level status bit un-acked is a
// real interrupt-storm risk on this board.
bool DpBridge::waitIntr2Ack(uint32_t bit, uint32_t msLimit)
{
    if (!fMapped || !fDp || !bit) return false;
    for (uint32_t t = 0; t <= msLimit; ++t) {
        const uint32_t v = rd(fDp, kAhbIntrStatus2);
        if (v & bit) {
            wr(fDp, kAhbIntrStatus2, (bit << 1) | (v & kHwIntr2EnablesMask));
            return true;
        }
        IOSleep(1);
    }
    return false;
}

void DpBridge::ackPendingIntr2()
{
    if (!fMapped || !fDp) return;
    constexpr uint32_t kIntr2StatusMask = 0x249u;   // bit 0 readyVideo, 3/6/9 the other INTR2 status bits
    const uint32_t v = rd(fDp, kAhbIntrStatus2);
    const uint32_t pending = v & kIntr2StatusMask;
    if (pending) wr(fDp, kAhbIntrStatus2, (pending << 1) | (v & kHwIntr2EnablesMask));
}

void DpBridge::ackPendingIntr1()
{
    if (!fMapped || !fDp) return;
    const uint32_t v = rd(fDp, kAhbIntrStatus);
    const uint32_t pending = v & kHwIntrStatus1Mask;
    if (pending) wr(fDp, kAhbIntrStatus, (pending << 1) | (v & kHwIntrEnables1Mask));
}

bool DpBridge::branchOn(volatile uint8_t *base, uint32_t off)
{
    uint32_t value = rd(base, off);
    if ((value & kCbcEnable) == 0 || (value & kCbcOff) != 0) {
        wr(base, off, value | kCbcEnable);
        if (!waitBits(base, off, kCbcOff, 0, 400, 10)) {
            note("clock branch 0x%x still gated: 0x%08x", off, rd(base, off));
            return false;
        }
    }
    return true;
}

bool DpBridge::gdscOn(volatile uint8_t *base, uint32_t off)
{
    // The QMP PHY's GDSC is left hardware-controlled by the boot chain on
    // some boots; take software control and clear the collapse request.
    uint32_t value = rd(base, off);
    value &= ~(kGdscHwControl | kGdscSwOverride | kGdscCollapse);
    value |= 1u << 11; // RETAIN_FF_ENABLE
    wr(base, off, value);
    if (!waitBits(base, off + 4, kGdscPowerUpComplete, kGdscPowerUpComplete, 1000, 10)) {
        note("USB3 PHY GDSC did not power up: gdscr=0x%08x cfg=0x%08x", rd(base, off), rd(base, off + 4));
        return false;
    }
    return true;
}

bool DpBridge::openWindows()
{
    if (fMapped) return true;
    struct Range { uint64_t phys; uint32_t bytes; IOMemoryMap **map; volatile uint8_t **va; };
    Range ranges[] = {
        { kHwGcc, 0x00100000u, &fGccMap, &fGcc },
        { kHwTcsrUsb3ClkRef & ~0xfffull, 0x1000u, &fTcsrMap, &fTcsr },
        { kHwDispCc, kHwDispCcBytes, &fDispCcMap, &fDispCc },
        { kHwQmp, kHwQmpBytes, &fQmpMap, &fQmp },
        { kDpAhb, 0x4000u, &fDpMap, &fDp },
    };
    for (auto &range : ranges) {
        IODeviceMemory *memory = IODeviceMemory::withRange(range.phys, range.bytes);
        if (!memory) {
            note("MMIO window 0x%llx unavailable", (unsigned long long)range.phys);
            closeWindows();
            return false;
        }
        IOMemoryMap *map = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
        memory->release();
        if (!map) {
            note("MMIO map 0x%llx failed", (unsigned long long)range.phys);
            closeWindows();
            return false;
        }
        *range.map = map;
        *range.va = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        if (!*range.va) {
            closeWindows();
            return false;
        }
    }
    fMapped = true;
    return true;
}

void DpBridge::closeWindows()
{
    if (fGccMap) { fGccMap->release(); fGccMap = nullptr; }
    if (fTcsrMap) { fTcsrMap->release(); fTcsrMap = nullptr; }
    if (fDispCcMap) { fDispCcMap->release(); fDispCcMap = nullptr; }
    if (fQmpMap) { fQmpMap->release(); fQmpMap = nullptr; }
    if (fDpMap) { fDpMap->release(); fDpMap = nullptr; }
    fGcc = fTcsr = fDispCc = fQmp = fDp = nullptr;
    fMapped = false;
}

bool DpBridge::init()
{
    if (fOpened) return true;
    if (!openWindows()) {
        strlcpy(fLastError, "mmio-map-failed", sizeof fLastError);
        return false;
    }
    fIo.bridge = this;
    fOpened = true;
    return true;
}

void DpBridge::setEnableMode(uint32_t mode)
{
    if (mode > 4u) mode = 0u;
    __atomic_store_n(&fEnableMode, mode, __ATOMIC_RELEASE);
}

uint32_t DpBridge::enableMode() const
{
    return __atomic_load_n(&fEnableMode, __ATOMIC_ACQUIRE);
}

void DpBridge::setForce(bool force, uint32_t lanes, uint32_t orientation)
{
    __atomic_store_n(&fForce, force ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&fForceLanes, (lanes == 1u || lanes == 2u || lanes == 4u) ? lanes : 4u,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&fForceOrientation, orientation ? 1u : 0u, __ATOMIC_RELEASE);
}

bool DpBridge::force() const
{
    return __atomic_load_n(&fForce, __ATOMIC_ACQUIRE) != 0;
}

bool DpBridge::linkUp() const { return fLinkUp; }
uint32_t DpBridge::activeMode() const { return fActiveMode; }

const uint8_t *DpBridge::edidBytes(size_t *length) const
{
    if (length) *length = fEdidLength;
    return fEdid;
}

int DpBridge::edidParseResult() const { return fEdidParseResult; }

void DpBridge::setSkipTpg(bool skip) { __atomic_store_n(&fSkipTpg, skip, __ATOMIC_RELEASE); }
bool DpBridge::skipTpg() const { return __atomic_load_n(&fSkipTpg, __ATOMIC_ACQUIRE); }
void DpBridge::setPhyOnly(uint32_t value) { __atomic_store_n(&fPhyOnly, value, __ATOMIC_RELEASE); }
uint32_t DpBridge::phyOnly() const { return __atomic_load_n(&fPhyOnly, __ATOMIC_ACQUIRE); }

void DpBridge::setOwner(IOService *owner) { fOwner = owner; }

void DpBridge::live(const char *stage)
{
    if (!stage || !stage[0]) return;
    if (strncmp(fStage, stage, sizeof fStage - 1) == 0) return;
    strlcpy(fStage, stage, sizeof fStage);
    if (fOwner) {
        fOwner->setProperty("DPStageLive", fStage);
        fOwner->setProperty("DPStageSeq", uint64_t(++fStageSeq), 32);
    }
}

uint32_t DpBridge::intrStatus1()
{
    return (fMapped && fDp && fPowered) ? rd(fDp, kAhbIntrStatus) : 0u;
}

uint32_t DpBridge::intrStatus2()
{
    return (fMapped && fDp && fPowered) ? rd(fDp, kAhbIntrStatus2) : 0u;
}

void DpBridge::formatStatus(char *out, size_t size) const
{
    if (!out || !size) return;
    snprintf(out, size,
             "mode=%u active=%u powered=%u link=%u stream=%u phy=%uMbps x%u status=%u "
             "aux=%u/%u intr=0x%08x %s %ux%u@%u timing=%u stage=%s",
             enableMode(), fActiveMode, fPowered, fLinkUp, fStreamOn,
             fPhyRateKhz / 100u, fPhyLanes, fStatus, fAuxTransfers, fAuxErrors,
             fAuxLastIntr, fLastError[0] ? fLastError : "-", fWidth, fHeight, fRefresh, fTimingId, fStage);
}

// ------------------------------------------------------------------------------------------------------------- AUX

DpAuxStatus DpBridge::auxRaw(bool native, bool read, bool noStop, uint32_t addr,
                             uint8_t *buf, size_t len)
{
    if (!fMapped || !fDp || !fQmp || !buf || len == 0 || len > 16) return DpAuxStatus::IoError;

    uint32_t status = rd(fDp, kAhbIntrStatus);
    if (status & kHwIntrStatus1Mask) {
        wr(fDp, kAhbIntrStatus, ((status & kHwIntrStatus1Mask) << 1) |
                                (status & kHwIntrEnables1Mask));
    }

    const uint8_t header[4] = {
        uint8_t(((addr >> 16) & 0x0fu) | (read ? 0x10u : 0x00u)),
        uint8_t((addr >> 8) & 0xffu),
        uint8_t(addr & 0xffu),
        uint8_t(len - 1u),
    };
    const uint32_t total = 4u + (read ? 0u : uint32_t(len));
    for (uint32_t i = 0; i < total; ++i) {
        const uint8_t byte = i < 4u ? header[i] : buf[i - 4u];
        const uint32_t word = (uint32_t(byte) << 8) | (i == 0u ? 0x80000000u : 0u);
        wr(fDp, kHwDpAux + kHwAuxData, word);
    }

    wr(fDp, kHwDpAux + kAuxTransCtrl, 0u);
    (void)rd(fDp, kHwDpAux + kHwAuxPhyIntStatus);
    wr(fDp, kHwDpAux + kHwAuxPhyIntClear, 0x1fu);
    wr(fDp, kHwDpAux + kHwAuxPhyIntClear, 0x9fu);
    wr(fDp, kHwDpAux + kHwAuxPhyIntClear, 0x00u);
    wr(fQmp, kQmpDpPhy + kHwPhyAuxIntClear, 0x1fu);
    wr(fQmp, kQmpDpPhy + kHwPhyAuxIntClear, 0x9fu);
    wr(fQmp, kQmpDpPhy + kHwPhyAuxIntClear, 0x00u);
    wr(fDp, kHwDpAux + kAuxTransCtrl, encodeDpAuxTrans(native, read, noStop));

    uint32_t raw = 0, bits = 0;
    for (uint32_t i = 0; i < 5000u; ++i) {
        raw = rd(fDp, kAhbIntrStatus);
        bits = raw & kHwIntrStatus1Mask;
        if (bits) break;
        IODelay(10);
    }
    fAuxLastIntr = raw;
    fAuxTransfers++;
    if (bits) wr(fDp, kAhbIntrStatus, (bits << 1) | (raw & kHwIntrEnables1Mask));
    if (bits & kHwIntrAuxError) {
        (void)rd(fDp, kHwDpAux + kHwAuxPhyIntStatus);
        wr(fDp, kHwDpAux + kHwAuxPhyIntClear, 0x1fu);
        wr(fDp, kHwDpAux + kHwAuxPhyIntClear, 0x9fu);
        wr(fDp, kHwDpAux + kHwAuxPhyIntClear, 0x00u);
        wr(fQmp, kQmpDpPhy + kHwPhyAuxIntClear, 0x1fu);
        wr(fQmp, kQmpDpPhy + kHwPhyAuxIntClear, 0x9fu);
        wr(fQmp, kQmpDpPhy + kHwPhyAuxIntClear, 0x00u);
    }
    if (!bits) return DpAuxStatus::Timeout;
    if (bits & kHwIntrI2cNack) return DpAuxStatus::Nack;
    if (bits & (kHwIntrNackDefer | kHwIntrI2cDefer)) return DpAuxStatus::Defer;
    if (bits & (kHwIntrTimeout | kHwIntrAuxError)) return DpAuxStatus::Timeout;
    if (bits & ~kHwIntrAuxDone) return DpAuxStatus::IoError;

    if (read) {
        wr(fDp, kHwDpAux + kAuxTransCtrl,
           rd(fDp, kHwDpAux + kAuxTransCtrl) & ~kHwAuxTransGo);
        wr(fDp, kHwDpAux + kHwAuxData, 0x80000001u);
        (void)rd(fDp, kHwDpAux + kHwAuxData);
        for (uint32_t i = 0; i < len; ++i) {
            const uint32_t value = rd(fDp, kHwDpAux + kHwAuxData);
            buf[i] = uint8_t((value >> 8) & 0xffu);
            if (((value >> 16) & 0xffu) != i) {
                fAuxErrors++;
                return DpAuxStatus::ShortTransfer;
            }
        }
    }
    return DpAuxStatus::Ack;
}

DpAuxStatus DpBridge::auxTransfer(bool native, bool read, bool noStop, uint32_t addr,
                                  uint8_t *buf, size_t len, uint32_t tries)
{
    DpAuxStatus status = DpAuxStatus::IoError;
    for (uint32_t i = 0; i < tries; ++i) {
        status = auxRaw(native, read, noStop, addr, buf, len);
        if (status == DpAuxStatus::Ack) return status;
        if (status != DpAuxStatus::Timeout && status != DpAuxStatus::Defer) break;
        IODelay(600);
    }
    fAuxErrors++;
    return status;
}

DpAuxStatus DpBridge::Io::auxRead(uint32_t addr, uint8_t *buf, size_t len)
{
    const DpAuxStatus status = bridge->auxTransfer(true, true, false, addr, buf, len, 8);
    if (status == DpAuxStatus::Ack && addr == 0 && len >= 16) {
        bridge->fEnhanced = (buf[2] & 0x80u) != 0;
        bridge->fDownspread = (buf[3] & 1u) != 0;
    }
    return status;
}

DpAuxStatus DpBridge::Io::auxWrite(uint32_t addr, const uint8_t *buf, size_t len)
{
    return bridge->auxTransfer(true, false, false, addr, const_cast<uint8_t *>(buf), len, 8);
}

DpAuxStatus DpBridge::Io::readEdid(size_t offset, uint8_t *buf, size_t size)
{
    if (offset > 0xffu || !buf || !size) return DpAuxStatus::IoError;
    uint8_t off = uint8_t(offset);
    DpAuxStatus status = bridge->auxTransfer(false, false, true, 0x50, &off, 1, 4);
    if (status != DpAuxStatus::Ack) return status;
    return bridge->auxTransfer(false, true, false, 0x50, buf, size, 4);
}

void DpBridge::Io::delayUs(unsigned us)
{
    IODelay(us);
}

void DpBridge::Io::setPattern(DpTrainingPattern pattern)
{
    uint32_t value = 0, ready = 0;
    switch (pattern) {
    case DpTrainingPattern::Tps1: value = 1u; ready = 1u << 3; break;   // TPS1 -> MAINLINK_READY bit 3
    case DpTrainingPattern::Tps2: value = 2u; ready = 1u << 4; break;
    case DpTrainingPattern::Tps3: value = 4u; ready = 1u << 5; break;
    case DpTrainingPattern::Tps4: value = 8u; ready = 1u << 6; break;
    default: value = 0u; break;
    }
    bridge->live("train-tps");
    mmioWr32(bridge->fDp, kHwDpLink + kLinkStateCtrl, 0u);   // make a clean 0->pattern edge at every TPS step
    mmioWr32(bridge->fDp, kHwDpLink + kLinkStateCtrl, value);
    if (ready && !bridge->waitBits(bridge->fDp, kHwDpLink + kLinkMainlinkReady, ready, ready, 2500, 200)) {
        bridge->note("TPS pattern mainlink_ready timeout (state=0x%x ready=0x%08x)", value,
                     mmioRd32(bridge->fDp, kHwDpLink + kLinkMainlinkReady));
        strlcpy(bridge->fLastError, "tps-ready-timeout", sizeof bridge->fLastError);
    }
}

bool DpBridge::Io::setPhy(uint32_t rateKhz, unsigned lanes, unsigned swing, unsigned preemphasis)
{
    return bridge->configurePhy(rateKhz, lanes, swing, preemphasis);
}

bool DpBridge::Io::startStream(DpLink link, const DpExternalTiming &timing)
{
    return bridge->startTpgStream(link, timing);
}

void DpBridge::Io::teardown()
{
    bridge->stopStream();
}

// -------------------------------------------------------------------------------------------------------- clock / QMP

bool DpBridge::qmpPowerUp()
{
    if (!fMapped) return false;
    // TCSR USB3 clock reference, QMP PHY GDSC and its aux/com_aux/pipe clocks.
    wr(fTcsr, 0u, rd(fTcsr, 0u) | 1u);
    if (!gdscOn(fGcc, kHwGccUsb3PhyGdsc)) return false;
    if (!branchOn(fGcc, kHwGccUsb3PhyAux)) return false;
    if (!branchOn(fGcc, kHwGccUsb3PhyComAux)) return false;
    (void)branchOn(fGcc, kHwGccUsb3PhyPipe);

    // AUX's RCG is on TCXO (source 0), as OPD2515 does on the same MSM DP IP.
    wr(fDispCc, kCcDpAuxRcg + kRcgCfg, 0u);
    wr(fDispCc, kCcDpAuxRcg, rd(fDispCc, kCcDpAuxRcg) | kHwRcgUpdate);
    (void)waitBits(fDispCc, kCcDpAuxRcg, 1u, 0u, 200, 10);
    if (!branchOn(fDispCc, kCcDpAux)) return false;
    fAuxClocksOn = true;
    fQmpPowered = true;
    return true;
}

bool DpBridge::qmpComConfig(const PortState &port, const PlugPlan &plan)
{
    const bool reverse = port.orientation == 1;
    const uint32_t typec = kHwTypecPortSelectMux |
                           (reverse ? kHwTypecPortSelectVal : 0u);
    wr(fQmp, kHwComPowerDown, kHwComPowerOn);
    if (plan.qmpMode == kHwQmpModeDp && !plan.usb3) {
        // DP-only 4-lane: reset the whole combo, then bring the DP PCS out.
        wr(fQmp, kHwComResetOvrd, kHwComFullReset);
        wr(fQmp, kHwComPhyMode, kHwQmpModeDp);
        wr(fQmp, kHwComSwReset, 1u);
        wr(fQmp, kHwComTypec, typec);
        wr(fQmp, kHwComSwi, 0u);
        wr(fQmp, kHwComSwReset, 0u);
        wr(fQmp, kHwComResetOvrd, 0u);
    } else {
        // USB3 + DP 2-lane: never touch the USB3 reset bits.
        wr(fQmp, kHwComTypec, typec);
        wr(fQmp, kHwComPhyMode, plan.qmpMode ? plan.qmpMode : kHwQmpModeUsb3Dp);
        const uint32_t ovrd = rd(fQmp, kHwComResetOvrd);
        wr(fQmp, kHwComResetOvrd, ovrd & ~(kOvrdDpReset | kOvrdDpResetMux));
    }

    int rc = -1;
    for (int attempt = 0; attempt < 20; ++attempt) {
        rc = erhai_usbss_set_dp_mode(true, plan.usb3, reverse ? 1 : 0);
        if (rc == 0) break;
        IOSleep(5);
    }
    if (rc != 0) {
        note("WCD939x USBSS DP mode failed rc=%d", rc);
        strlcpy(fLastError, "sbu-mux-failed", sizeof fLastError);
        return false;
    }
    fQmpComConfigured = true;
    return true;
}

bool DpBridge::auxInit()
{
    wr(fDp, kAhbSwReset, 1u);
    IODelay(1000);
    wr(fDp, kAhbSwReset, 0u);
    wr(fDp, kHwDpAux + kAuxTimeoutCount, 0xffffu);
    wr(fDp, kHwDpAux + kAuxLimits, 0xffffu);
    wr(fDp, kHwDpAux + kAuxCtrl,
       (rd(fDp, kHwDpAux + kAuxCtrl) & ~kHwAuxCtrlReset) | kHwAuxCtrlEnable);
    wr(fDp, kAhbPhyCtrl, 0x05u);
    IODelay(1000);
    wr(fDp, kAhbPhyCtrl, 0x00u);

    wr(fQmp, kQmpDpPhy + kDpPhyPdCtl, kHwPdAll);
    wr(fQmp, kQmpDpSerdes + kHwSerdesBiasEn, kSerdesBias);
    for (const auto &entry : sm8750_dp_qmp_aux_dp_phy)
        wr(fQmp, kQmpDpPhy + entry.offset, entry.value);
    wr(fQmp, kQmpDpPhy + kHwPhyAuxIntMask, kSerdesAuxIntMaskBits);
    wr(fQmp, kQmpDpPhy + kHwPhyAuxIntClear, 0x1fu);
    wr(fQmp, kQmpDpPhy + kHwPhyAuxIntClear, 0x9fu);
    wr(fQmp, kQmpDpPhy + kHwPhyAuxIntClear, 0x00u);
    IOSleep(2);
    return true;
}

bool DpBridge::enableLinkClocks()
{
    const uint32_t cfg = (rd(fDispCc, kCcDpLinkRcg + kRcgCfg) & ~0x371fu) |
                         (1u << 8) | 1u;
    wr(fDispCc, kCcDpLinkRcg + kRcgCfg, cfg);
    wr(fDispCc, kCcDpLinkRcg, rd(fDispCc, kCcDpLinkRcg) | kHwRcgUpdate);
    live("linkclk-rcg");
    if (!waitBits(fDispCc, kCcDpLinkRcg, kHwRcgUpdate, 0u, 1000, 10)) {
        note("DP link RCG update timed out");
        strlcpy(fLastError, "link-rcg-timeout", sizeof fLastError);
        return false;
    }
    live("linkclk-branch");
    if (!branchOn(fDispCc, kCcDpLink) || !branchOn(fDispCc, kCcDpLinkIntf)) {
        note("DP link clock gate failed");
        strlcpy(fLastError, "link-gate-fail", sizeof fLastError);
        return false;
    }
    if (!waitBits(fDispCc, kCcDpLinkRcg, kHwRcgUpdate, 0u, 2000, 10)) {
        note("DP link RCG update did not settle");
        strlcpy(fLastError, "link-rcg-settle", sizeof fLastError);
        return false;
    }
    live("linkclk-done");
    fLinkClocksOn = true;
    return true;
}

bool DpBridge::configureControllerLink(uint32_t rateKhz, unsigned lanes)
{
    if (!fLinkClocksOn) return false;
    (void)rateKhz;
    wr(fDp, kHwDpLink + kLinkMainlinkCtrl, 0u);
    wr(fDp, kHwDpLink + kLinkMainlinkCtrl, kLinkMainlinkReset);
    IODelay(100);
    wr(fDp, kHwDpLink + kLinkMainlinkCtrl, 0u);
    wr(fDp, kHwDpLink + kLinkMainlinkCtrl, kLinkMainlinkEnable | kLinkMainlinkFbBoundary);
    wr(fDp, kHwDpLink + kLinkLevels, 0x0a08u);
    const uint32_t cfg = (2u << 13) | ((lanes - 1u) << kLinkCfgLanesShift) |
                         kLinkCfgRateBits | (fEnhanced ? kLinkCfgEnhanced : 0u);
    wr(fDp, kHwDpLink + kLinkConfigCtrl, cfg);
    wr(fDp, kHwDpLink + kLinkLaneMap, 0xe4u);
    wr(fDp, kHwDpLink + kLinkStateCtrl, 0u);
    fLinkConfig = cfg;
    return true;
}

bool DpBridge::configurePhy(uint32_t rateKhz, unsigned lanes, unsigned swing, unsigned preemphasis)
{
    DpQmpPhySettings settings;
    if (!lookupDpQmpPhy(rateKhz, DpDrive{swing, preemphasis}, settings) || !settings.rate) {
        note("no QMP DP settings for %u kHz swing=%u pre=%u", rateKhz, swing, preemphasis);
        return false;
    }
    const bool changed = !fPhyConfigured || !fLinkClocksOn ||
                         fPhyRateKhz != rateKhz || fPhyLanes != lanes;
    if (!changed) {
        wr(fQmp, kQmpDpTxA + kHwTxDrvLvl, settings.swing);
        wr(fQmp, kQmpDpTxB + kHwTxDrvLvl, settings.swing);
        wr(fQmp, kQmpDpTxA + kHwTxEmpPost1Lvl, settings.preemphasis);
        wr(fQmp, kQmpDpTxB + kHwTxEmpPost1Lvl, settings.preemphasis);
        return true;
    }

    if (!fQmpPowered && !qmpPowerUp()) return false;
    // Full retrain reset (reference s2TrainLinkLocked attempt>1): stop mainlink, gate link clocks,
    // power the DP PHY down for 20 ms, then rewrite SERDES/PHY/clocks/mainlink below.
    if (fLinkClocksOn) {
        wr(fDp, kHwDpLink + kLinkMainlinkCtrl, 0u);
        wr(fDispCc, kCcDpLinkIntf, rd(fDispCc, kCcDpLinkIntf) & ~kCbcEnable);
        wr(fDispCc, kCcDpLink, rd(fDispCc, kCcDpLink) & ~kCbcEnable);
        fLinkClocksOn = false;
    }
    if (fQmpPowered) {
        wr(fQmp, kQmpDpPhy + kDpPhyPdCtl, kPdPsr);   // 0x02
        IOSleep(20);
    }

    for (const auto &entry : sm8750_dp_qmp_serdes_common)
        wr(fQmp, kQmpDpSerdes + entry.offset, entry.value);
    for (uint32_t i = 0; i < settings.rate->serdes_count; ++i)
        wr(fQmp, kQmpDpSerdes + settings.rate->serdes[i].offset, settings.rate->serdes[i].value);
    for (const auto &entry : sm8750_dp_qmp_tx_shared) {
        wr(fQmp, kQmpDpTxA + entry.offset, entry.value);
        wr(fQmp, kQmpDpTxB + entry.offset, entry.value);
    }
    for (const auto &entry : sm8750_dp_qmp_aux_dp_phy)
        wr(fQmp, kQmpDpPhy + entry.offset, entry.value);
    wr(fQmp, kQmpDpPhy + kDpPhyVcoDiv, settings.rate->vco_div);
    fQmpRateKhz = rateKhz;
    fQmpVcoDivKhz = settings.rate->vco_div_clk_hz / 1000u;
    live("phy-serdes");

    const bool reverse = fOrientation != 0;
    wr(fQmp, kQmpDpPhy + kDpPhyCfg1, 0x0fu);
    uint32_t pd = kPdPwrdn | kPdAux | kPdPll | kPdClamp;
    if (lanes == 4 || reverse) pd |= kPdLane01;
    if (lanes == 4 || !reverse) pd |= kPdLane23;
    wr(fQmp, kQmpDpPhy + kDpPhyPdCtl, pd);
    wr(fQmp, kQmpDpPhy + kDpPhyMode, reverse ? 0x4cu : 0x5cu);
    wr(fQmp, kQmpDpPhy + kDpPhyAuxCfg0 + 4u, 0x13u);
    wr(fQmp, kQmpDpPhy + kDpPhyAuxCfg0 + 8u, 0xa4u);
    wr(fQmp, kQmpDpPhy + kPhyTxLaneCtl01, 0x05u);
    wr(fQmp, kQmpDpPhy + kPhyTxLaneCtl23, 0x05u);

    wr(fQmp, kQmpDpPhy + kDpPhyCfg, 0x01u);
    wr(fQmp, kQmpDpPhy + kDpPhyCfg, 0x05u);
    wr(fQmp, kQmpDpPhy + kDpPhyCfg, 0x01u);
    wr(fQmp, kQmpDpPhy + kDpPhyCfg, 0x09u);
    wr(fQmp, kQmpDpSerdes + kHwSerdesResetsmCtrl, 0x20u);
    live("phy-pll");
    if (!waitBits(fQmp, kQmpDpSerdes + kSerdesCReadyStatus, kCReady, kCReady, 2000, 1000) ||
        !waitBits(fQmp, kQmpDpSerdes + kSerdesCmnStatus, kCmnFreqDone, kCmnFreqDone, 2000, 1000) ||
        !waitBits(fQmp, kQmpDpSerdes + kSerdesCmnStatus, kCmnPllLocked, kCmnPllLocked, 2000, 1000)) {
        note("QMP DP PLL not ready: crdy=0x%08x cmn=0x%08x",
             rd(fQmp, kQmpDpSerdes + kSerdesCReadyStatus),
             rd(fQmp, kQmpDpSerdes + kSerdesCmnStatus));
        strlcpy(fLastError, "qmp-pll-timeout", sizeof fLastError);
        return false;
    }
    wr(fQmp, kQmpDpPhy + kDpPhyCfg, 0x19u);
    if (!waitBits(fQmp, kQmpDpPhy + kDpPhyStatus, kPhyTsyncDone, kPhyTsyncDone, 2000, 1000) ||
        !waitBits(fQmp, kQmpDpPhy + kDpPhyStatus, kPhyReady, kPhyReady, 2000, 1000)) {
        note("QMP DP PHY not ready: status=0x%08x", rd(fQmp, kQmpDpPhy + kDpPhyStatus));
        strlcpy(fLastError, "qmp-phy-timeout", sizeof fLastError);
        return false;
    }

    uint32_t bias0, bias1, drvr0, drvr1;
    if (lanes == 1) {
        bias0 = reverse ? 0x3eu : 0x15u;
        bias1 = reverse ? 0x15u : 0x3eu;
        drvr0 = reverse ? 0x13u : 0x10u;
        drvr1 = reverse ? 0x10u : 0x13u;
    } else if (lanes == 2) {
        bias0 = reverse ? 0x3fu : 0x15u;
        bias1 = reverse ? 0x15u : 0x3fu;
        drvr0 = 0x10u;
        drvr1 = 0x10u;
    } else {
        bias0 = bias1 = 0x3fu;
        drvr0 = drvr1 = 0x10u;
    }
    wr(fQmp, kQmpDpTxA + kHwTxHighzDrvrEn, drvr0);
    wr(fQmp, kQmpDpTxA + kHwTxTransceiverBias, bias0);
    wr(fQmp, kQmpDpTxB + kHwTxHighzDrvrEn, drvr1);
    wr(fQmp, kQmpDpTxB + kHwTxTransceiverBias, bias1);
    wr(fQmp, kQmpDpPhy + kDpPhyCfg, 0x18u);
    IODelay(2000);
    wr(fQmp, kQmpDpPhy + kDpPhyCfg, 0x19u);
    live("phy-late");
    if (!waitBits(fQmp, kQmpDpPhy + kDpPhyStatus, kPhyReady, kPhyReady, 2000, 1000)) {
        note("QMP DP PHY late init not ready: status=0x%08x", rd(fQmp, kQmpDpPhy + kDpPhyStatus));
        strlcpy(fLastError, "qmp-late-timeout", sizeof fLastError);
        return false;
    }
    wr(fQmp, kQmpDpTxA + kHwTxLanePol, 0x0au);
    wr(fQmp, kQmpDpTxB + kHwTxLanePol, 0x0au);
    wr(fQmp, kQmpDpTxA + kHwTxDrvLvl, 0x27u);
    wr(fQmp, kQmpDpTxB + kHwTxDrvLvl, 0x27u);
    wr(fQmp, kQmpDpTxA + kHwTxEmpPost1Lvl, 0x20u);
    wr(fQmp, kQmpDpTxB + kHwTxEmpPost1Lvl, 0x20u);
    wr(fQmp, kQmpDpTxA + kHwTxDrvLvl, settings.swing);
    wr(fQmp, kQmpDpTxB + kHwTxDrvLvl, settings.swing);
    wr(fQmp, kQmpDpTxA + kHwTxEmpPost1Lvl, settings.preemphasis);
    wr(fQmp, kQmpDpTxB + kHwTxEmpPost1Lvl, settings.preemphasis);

    // Reference order: QMP PLL/PHY ready first, then DISPCC link clocks, then controller link.
    if (!enableLinkClocks()) return false;
    live("phy-linkclk");
    if (!configureControllerLink(rateKhz, lanes)) return false;
    live("phy-ctrl");
    fPhyConfigured = true;
    fPhyRateKhz = rateKhz;
    fPhyLanes = lanes;
    fLinkUp = false;
    return true;
}

// -------------------------------------------------------------------------------------------------------- power

bool DpBridge::powerUp(const PortState &port, const PlugPlan &plan)
{
    if (!init()) return false;
    live("powerup");
    const uint32_t mdss = rd(fDispCc, kCcMdssGdsc);
    const uint32_t ahb = rd(fDispCc, kCcAhb);
    if (!(mdss & (1u << 31)) || (ahb & kCbcOff)) {
        note("MDSS is not clocked (gdsc=0x%08x ahb=0x%08x)", mdss, ahb);
        strlcpy(fLastError, "mdss-off", sizeof fLastError);
        return false;
    }
    fOrientation = port.orientation == 1 ? 1u : 0u;
    if (!qmpPowerUp()) return false;
    live("qmp-up");
    if (!qmpComConfig(port, plan)) return false;
    live("com-cfg");
    if (!auxInit()) return false;
    live("aux-init");
    IOSleep(20);
    fPowered = true;
    fProbed = false;
    fLinkUp = false;
    fStreamOn = false;
    fActiveMode = 0;
    fStatus = 0;
    fLastError[0] = '\0';
    live("aux-ready");
    note("AUX ready (rev=%u lanes=%u mode=%u usb3=%u)",
         fOrientation, plan.lanes, plan.qmpMode, plan.usb3 ? 1u : 0u);
    return true;
}

void DpBridge::stopStream()
{
    sm8750dpout::stop();
    if (!fMapped || !fDp) {
        fStreamOn = false;
        fLinkUp = false;
        return;
    }
    live("stop-stream");
    // Never touch a DP block whose clock is off: an unclocked ldr/str can hang the CPU on the bus
    // (this is the failure path after a failed configurePhy/training, so it must be safe first).
    if (fPixelClockOn) {
        wr(fDp, kHwDpP0 + kP0TimingEngineEn, 0u);
        wr(fDp, kHwDpP0 + kP0BistEnable, 0u);
        wr(fDp, kHwDpP0 + kP0TpgMain, 0u);
        if (fDispCc) wr(fDispCc, kCcDpPixel0, rd(fDispCc, kCcDpPixel0) & ~kCbcEnable);
        fPixelClockOn = false;
    }
    if (fLinkClocksOn) {
        // Reference s2TeardownLocked: tell the sink idle, clear state, pulse mainlink reset,
        // then reset the DP controller. Without this the next in-place retrain can never
        // raise MAINLINK_READY (observed after unplug/replug: 8 fallback rates all timed out).
        wr(fDp, kHwDpLink + kLinkStateCtrl, 0x100u);          // PUSH_IDLE
        (void)waitIntr2Ack(kHwIntr2IdleSent, 30u);            // wait IDLE_PATTERN_SENT (30 ms, ignore timeout)
        wr(fDp, kHwDpLink + kLinkStateCtrl, 0u);
        wr(fDp, kHwDpLink + kLinkMainlinkCtrl, 0u);
        wr(fDp, kHwDpLink + kLinkMainlinkCtrl, kLinkMainlinkReset);
        IODelay(200);
        wr(fDp, kHwDpLink + kLinkMainlinkCtrl, 0u);
        wr(fDp, kAhbSwReset, 1u);
        IOSleep(1);
        wr(fDp, kAhbSwReset, 0u);
        // AUX must stay usable for an in-place retrain / EDID read after this teardown.
        wr(fDp, kHwDpAux + kAuxTimeoutCount, 0xffffu);
        wr(fDp, kHwDpAux + kAuxLimits, 0xffffu);
        wr(fDp, kHwDpAux + kAuxCtrl,
           (rd(fDp, kHwDpAux + kAuxCtrl) & ~kHwAuxCtrlReset) | kHwAuxCtrlEnable);
        ackPendingIntr2();
        ackPendingIntr1();
        wr(fDispCc, kCcDpLinkIntf, rd(fDispCc, kCcDpLinkIntf) & ~kCbcEnable);
        wr(fDispCc, kCcDpLink, rd(fDispCc, kCcDpLink) & ~kCbcEnable);
        fLinkClocksOn = false;
        fPhyConfigured = false;   // teardown means the next configurePhy must take the full path
        if (fQmpPowered) wr(fQmp, kQmpDpPhy + kDpPhyPdCtl, kHwPdAll);   // 0x67: DP PHY off, AUX alive
    }
    fStreamOn = false;
    fLinkUp = false;
    live("stopped");
}

void DpBridge::powerDown()
{
    if (fOpened) {
        live("powerdown");
        if (fStreamOn) stopStream();
        if (fQmpPowered) {
            wr(fQmp, kQmpDpPhy + kDpPhyPdCtl, kPdPsr);
            wr(fQmp, kQmpDpPhy + kHwPhyAuxIntMask, 0u);
        }
        if (fQmpComConfigured && fQmp) {
            wr(fQmp, kHwComTypec, kHwTypecPortSelectMux);
            wr(fQmp, kHwComPhyMode, kHwQmpModeUsb3);
            const uint32_t ovrd = rd(fQmp, kHwComResetOvrd);
            wr(fQmp, kHwComResetOvrd, ovrd & ~(kOvrdDpReset | kOvrdDpResetMux));
            (void)erhai_usbss_set_dp_mode(false, true, fOrientation ? 1 : 0);
        }
        if (fLinkClocksOn) {
            wr(fDispCc, kCcDpLinkIntf, rd(fDispCc, kCcDpLinkIntf) & ~kCbcEnable);
            wr(fDispCc, kCcDpLink, rd(fDispCc, kCcDpLink) & ~kCbcEnable);
        }
        if (fPixelClockOn) {
            wr(fDispCc, kCcDpPixel0, rd(fDispCc, kCcDpPixel0) & ~kCbcEnable);
        }
    }
    fPowered = false;
    fLinkUp = false;
    fStreamOn = false;
    fPhyConfigured = false;
    fQmpComConfigured = false;
    fLinkClocksOn = false;
    fPixelClockOn = false;
    fQmpPowered = false;
    fAuxClocksOn = false;
    fQmpRateKhz = 0;
    fQmpVcoDivKhz = 0;
    fRetrainDirty = false;
    fProbed = false;
    fActiveMode = 0;
    fTimingId = 0;
    fStatus = 0;
    fLastError[0] = '\0';
    strlcpy(fStage, "off", sizeof fStage);
}

// -------------------------------------------------------------------------------------------------------- stream

namespace {
inline uint64_t q32Div(uint64_t n, uint64_t d)
{
    if (!d) return 0;
    const uint64_t q = n / d;
    uint64_t r = n % d;
    while (r >> 32) {
        r >>= 1;
        d >>= 1;
    }
    return (q << 32) | ((r << 32) / d);
}
inline uint32_t q32Ceil(uint64_t x) { return uint32_t((x + 0xffffffffULL) >> 32); }

// The DP stream timing behind a DpExternalTiming (same field mapping the TPG path always used).
DpTiming dpTimingFrom(const DpExternalTiming &timing)
{
    DpTiming timed;
    timed.pixelKhz = timing.pixelHz / 1000u;
    timed.hActive = timing.horizontal.active;
    timed.hBlank = uint16_t(timing.horizontal.total - timing.horizontal.active);
    timed.hSyncOffset = timing.horizontal.frontPorch;
    timed.hSyncWidth = timing.horizontal.syncWidth;
    timed.hSyncPositive = timing.horizontal.positiveSync;
    timed.vActive = timing.vertical.active;
    timed.vBlank = uint16_t(timing.vertical.total - timing.vertical.active);
    timed.vSyncOffset = timing.vertical.frontPorch;
    timed.vSyncWidth = timing.vertical.syncWidth;
    timed.vSyncPositive = timing.vertical.positiveSync;
    timed.separateSync = true;
    timed.interlaced = false;
    return timed;
}
}

DpBridge::Mnd DpBridge::solvePixelMnd(uint32_t targetKhz, uint32_t parentKhz)
{
    Mnd r;
    if (!targetKhz || !parentKhz) {
        r.m = r.n = r.d = 1;
        return r;
    }
    if (targetKhz >= parentKhz) {
        r.m = r.n = r.d = 1;
        return r;
    }
    uint32_t a = targetKhz, b = parentKhz;
    while (b) {
        const uint32_t g = a % b;
        a = b;
        b = g;
    }
    if (targetKhz / a <= 0xffffu && parentKhz / a <= 0xffffu) {
        r.m = targetKhz / a;
        r.n = parentKhz / a;
    } else {
        uint64_t bestErr = ~0ULL;
        uint64_t bestQ = 1;
        r.m = 1;
        r.n = 2;
        for (uint64_t q = 1; q <= 0xffffULL; ++q) {
            const uint64_t p = (q * targetKhz + parentKhz / 2ULL) / parentKhz;
            if (!p || p > 0xffffULL) continue;
            const uint64_t lhs = p * parentKhz;
            const uint64_t rhs = q * targetKhz;
            const uint64_t err = lhs > rhs ? lhs - rhs : rhs - lhs;
            if (err * bestQ < bestErr * q) {
                bestErr = err;
                bestQ = q;
                r.m = uint32_t(p);
                r.n = uint32_t(q);
            }
        }
    }
    r.useMnd = r.m != r.n;
    if (r.useMnd) {
        const uint32_t twoDiff = 2u * (r.n - r.m);
        r.d = r.n < r.m ? r.m : (r.n > twoDiff ? twoDiff : r.n);
        r.mReg = r.m & 0xffffu;
        r.nReg = (~(r.n - r.m)) & 0xffffu;
        r.dReg = (~r.d) & 0xffffu;
    }
    return r;
}

uint32_t DpBridge::calcTu(uint32_t pclkKhz, uint32_t hActive, uint32_t lanes, uint32_t rateKhz,
                          uint32_t *tuReg, uint32_t *validBoundary)
{
    if (!pclkKhz || !hActive || !lanes || !rateKhz || !tuReg || !validBoundary) return 0;
    const uint64_t r0 = q32Div(uint64_t(pclkKhz) * 24ULL,
                               uint64_t(rateKhz) * lanes * 8ULL);
    uint64_t r = r0;
    if ((hActive % lanes) != 0 && r < (1ULL << 32)) {
        r = (r / 1000ULL) * 1001ULL;
        if (r > (1ULL << 32)) r = 1ULL << 32;
    }
    uint32_t best = 64;
    uint64_t bestErr = ~0ULL;
    for (uint32_t t = 32; t <= 64; ++t) {
        const uint64_t s = r * t;
        const uint64_t e = (uint64_t(q32Ceil(s)) << 32) - s;
        if (e < bestErr) {
            bestErr = e;
            best = t;
        }
    }
    uint32_t v = q32Ceil(r * best);
    if (!v) v = 1;
    if (v > best) v = best;
    const uint32_t ntus = hActive * 3u / v;
    const uint64_t s0 = r0 * best;
    uint64_t d = (uint64_t(v) << 32) > s0 ? (uint64_t(v) << 32) - s0 : 0;
    d *= uint64_t(ntus) + 1ULL;
    const uint32_t xb = d >= (1ULL << 32) ? q32Ceil(d) : 0u;
    const uint32_t xp = (xb * 8u + 23u) / 24u;
    const uint32_t xl = xp ? uint32_t((uint64_t(xp) * rateKhz + pclkKhz - 1u) / pclkKhz) : 0u;
    uint32_t dl = xl + best - v + uint32_t((4ULL * rateKhz + pclkKhz - 1u) / pclkKhz);
    if (dl > 0xffffu) dl = 0xffffu;
    *tuReg = best - 1u;
    *validBoundary = v | (dl << 16);
    return 1;
}

bool DpBridge::startTpgStream(const DpLink &link, const DpExternalTiming &timing)
{
    if (!fPhyConfigured || !fMapped) return false;
    const bool dpuOut = enableMode() >= 3u;
    // Always leave the external pipeline before (re)programming the stream: mode 3->2 leaves the DPU for TPG,
    // and an in-place retime (120/100/60) stops INTF0 at a frame boundary before pixel0 RCG / MSA change.
    sm8750dpout::stop();
    if (fSkipTpg) {   // debug: verify configurePhy + link training without starting pixel clock/TPG/DPU
        note("TPG skipped by kern.sm8750_dp_skip_tpg");
        live("tpg-skipped");
        return true;
    }
    live("stream-start");
    wr(fDp, kHwDpLink + kLinkStateCtrl, 0u);   // leave SEND_VIDEO so a mode switch gets a clean 0->1 edge
    // Both the TPG path (mode 2) and the DPU INTF0 path (mode 3/4) use the timing passed in: the EDID mode
    // selected by the requested timing element ID (120/100/60 Hz; DpExt.h publishes the same three DTDs), so
    // source, DP MSA/TU and DPU INTF0 scanout stay in sync.
    const DpTiming timed = dpTimingFrom(timing);
    DpMsaTu msa;
    if (!computeDpMsaTu(timed, link, msa)) {
        note("stream does not fit link: %ux%u pclk=%u link=%u x%u",
             timed.hActive, timed.vActive, timed.pixelKhz, link.rateKhz, link.lanes);
        return false;
    }

    live("pixclk");
    const Mnd mnd = solvePixelMnd(timed.pixelKhz, fQmpVcoDivKhz);
    if (mnd.useMnd) {
        wr(fDispCc, kCcDpPixel0Rcg + kRcgM,
           (rd(fDispCc, kCcDpPixel0Rcg + kRcgM) & ~0xffffu) | mnd.mReg);
        wr(fDispCc, kCcDpPixel0Rcg + kRcgN,
           (rd(fDispCc, kCcDpPixel0Rcg + kRcgN) & ~0xffffu) | mnd.nReg);
        wr(fDispCc, kCcDpPixel0Rcg + kRcgD,
           (rd(fDispCc, kCcDpPixel0Rcg + kRcgD) & ~0xffffu) | mnd.dReg);
    }
    const uint32_t pcfg = (rd(fDispCc, kCcDpPixel0Rcg + kRcgCfg) & ~0x3700u) |
                          (2u << 8) | (mnd.useMnd ? 0x2000u : 0u);
    wr(fDispCc, kCcDpPixel0Rcg + kRcgCfg, pcfg);
    wr(fDispCc, kCcDpPixel0Rcg, rd(fDispCc, kCcDpPixel0Rcg) | kHwRcgUpdate);
    if (!waitBits(fDispCc, kCcDpPixel0Rcg, kHwRcgUpdate, 0u, 1000, 10) ||
        !branchOn(fDispCc, kCcDpPixel0)) {
        note("DP pixel0 clock failed (pclk=%u parent=%u m=%u n=%u)", timed.pixelKhz,
             fQmpVcoDivKhz, mnd.m, mnd.n);
        strlcpy(fLastError, "pix0-clk-timeout", sizeof fLastError);
        return false;
    }
    if (!waitBits(fDispCc, kCcDpPixel0Rcg, kHwRcgUpdate, 0u, 2000, 10)) {
        note("DP pixel0 RCG update did not settle");
        strlcpy(fLastError, "pix0-rcg-settle", sizeof fLastError);
        return false;
    }
    fPixelClockOn = true;
    live("stream-cfg");

    if (dpuOut) {
        // P0 is clocked by pixel0: only touch TPG/BIST/timing after the pixel clock is on, and stop it
        // before rewriting MSA (2->3 switch). Writing these before pixclk hangs the CPU (mode3 initial).
        wr(fDp, kHwDpP0 + kP0TpgMain, 0u);
        wr(fDp, kHwDpP0 + kP0BistEnable, 0u);
        wr(fDp, kHwDpP0 + kP0TimingEngineEn, 0u);
    }

    uint32_t tuReg = 0, validBoundary = 0;
    if (!calcTu(timed.pixelKhz, timed.hActive, link.lanes, link.rateKhz, &tuReg, &validBoundary)) {
        note("TU calculation failed");
        return false;
    }

    const uint32_t htot = msa.hTotal, vtot = msa.vTotal;
    const uint32_t hss = uint32_t(timed.hActive) + timed.hSyncOffset;
    const uint32_t vss = uint32_t(timed.vActive) + timed.vSyncOffset;
    const uint32_t vstart = (vtot - vss) * htot + (htot - hss);
    const uint32_t vend = (vtot - (vss - timed.vActive)) * htot - 1u - (hss - timed.hActive);

    wr(fDp, kHwDpLink + kLinkMainlinkCtrl,
       (rd(fDp, kHwDpLink + kLinkMainlinkCtrl) & ~kLinkMainlinkReset) |
           kLinkMainlinkEnable | kLinkMainlinkFbBoundary | (3u << 23));
    wr(fDp, kHwDpLink + kLinkMisc, (rd(fDp, kHwDpLink + kLinkMisc) & ~0xe0u) | kLinkMisc8bpcRgbSync);
    wr(fDp, kHwDpLink + kLinkTotalHorVer, (vtot << 16) | htot);
    wr(fDp, kHwDpLink + kHwLinkStartHorVer, ((vtot - vss) << 16) | (htot - hss));
    wr(fDp, kHwDpLink + kHwLinkSyncWidthPol,
       (timed.vSyncPositive ? 0u : (1u << 31)) |
       (uint32_t(msa.vSyncWidth) << 16) |
       (timed.hSyncPositive ? 0u : (1u << 15)) |
       uint32_t(msa.hSyncWidth));
    wr(fDp, kHwDpLink + kLinkActiveHorVer, (uint32_t(msa.vActive) << 16) | msa.hActive);
    wr(fDp, kHwDpP0 + kP0IntfConfig, rd(fDp, kHwDpP0 + kP0IntfConfig) & ~0x10u);
    wr(fDp, kHwDpLink + kHwLinkMvid, msa.mvid);
    wr(fDp, kHwDpLink + kHwLinkNvid, msa.nvid);
    wr(fDp, kHwDpP0 + kHwP0CompressionDto, 0u);
    wr(fDp, kHwDpLink + kHwLinkValidBoundary, validBoundary);
    wr(fDp, kHwDpLink + kLinkTu, tuReg);
    wr(fDp, kHwDpLink + kHwLinkValidBoundary2, 0u);

    if (dpuOut) {
        live("dpu-start");
        if (!sm8750dpout::start(timing)) {
            note("DPU INTF0 external scanout start failed");
            strlcpy(fLastError, "dpu-out-failed", sizeof fLastError);
            strlcpy(fStage, "dpu-out-fail", sizeof fStage);
            return false;
        }
        live("dpu-done");
    } else {
        wr(fDp, kHwDpP0 + kP0HsyncCtl, (htot << 16) | msa.hSyncWidth);
        wr(fDp, kHwDpP0 + kP0VsyncPeriodF0, vtot * htot);
        wr(fDp, kHwDpP0 + kHwP0VsyncPulseF0, uint32_t(msa.vSyncWidth) * htot);
        wr(fDp, kHwDpP0 + kHwP0VsyncPeriodF1, 0u);
        wr(fDp, kHwDpP0 + kHwP0VsyncPulseF1, 0u);
        wr(fDp, kHwDpP0 + kP0DisplayHctl,
           ((htot - (hss - timed.hActive) - 1u) << 16) | (htot - hss));
        wr(fDp, kHwDpP0 + kHwP0ActiveHctl, 0u);
        wr(fDp, kHwDpP0 + kHwP0DisplayVStartF0, vstart);
        wr(fDp, kHwDpP0 + kHwP0DisplayVEndF0, vend);
        for (uint32_t o = 0x30u; o <= 0x48u; o += 4u) {
            if (o != kHwP0DisplayVEndF0) wr(fDp, kHwDpP0 + o, 0u);
        }
        wr(fDp, kHwDpP0 + kHwP0HsyncSkew, 0u);
        wr(fDp, kHwDpP0 + kP0TpgMain, 0x100u);
        wr(fDp, kHwDpP0 + kHwP0TpgCfgCtrl, 0x05u);
        wr(fDp, kHwDpP0 + kP0BistEnable, 1u);
        wr(fDp, kHwDpP0 + kP0TimingEngineEn, 1u);
    }
    live("stream-send");
    wr(fDp, kHwDpLink + kLinkStateCtrl, kLinkStateSendVideo);

    const bool readyVideo = waitIntr2Ack(kHwIntr2ReadyVideo, 200u);
    const bool readyLink = waitBits(fDp, kHwDpLink + kLinkMainlinkReady, 1u, 1u, 1000, 10);
    ackPendingIntr2();
    ackPendingIntr1();
    live("stream-ready");
    fStreamOn = true;
    fLinkUp = true;
    fWidth = timed.hActive;
    fHeight = timed.vActive;
    fRefresh = (timing.refresh16_16 + 0x8000u) >> 16;
    strlcpy(fStage, dpuOut ? "dpu-stream" : "tpg-stream", sizeof fStage);
    note("%s stream %ux%u@%u pclk=%ukHz link=%u x%u mvid=0x%x nvid=0x%x tu=0x%x vb=0x%08x ready=%u/%u",
         dpuOut ? "DPU INTF0" : "TPG",
         timed.hActive, timed.vActive, fRefresh, timed.pixelKhz, link.lanes, link.rateKhz / 100u,
         msa.mvid, msa.nvid, tuReg, validBoundary, readyLink ? 1u : 0u, readyVideo ? 1u : 0u);
    return readyLink || readyVideo;
}

// The EDID mode behind a timing element ID: 2560x1440 at the requested refresh (rounded the same way fRefresh
// is). A monitor without that DTD, or an unknown ID, returns nullptr.
const DpExternalTiming *DpBridge::findTiming(uint32_t timingId) const
{
    const uint32_t wantHz = dpTimingRefreshHz(timingId);
    if (!wantHz) return nullptr;
    const DpExternalModes &modes = fHotplug.modes();
    for (size_t i = 0; i < modes.count; ++i) {
        const DpExternalTiming &m = modes.modes[i];
        if (m.horizontal.active != 2560u || m.vertical.active != 1440u) continue;
        if (((m.refresh16_16 + 0x8000u) >> 16) == wantHz) return &m;
    }
    return nullptr;
}

bool DpBridge::timingFits(const DpExternalTiming &timing, DpLink link) const
{
    return dpStreamFits(dpTimingFrom(timing), link);
}

// In-place stream retime for a live external stream: the link (HBR3 x2) and PHY stay trained, no AUX/HPD or
// retraining happens; only the DP pixel0 RCG, MSA/TU and the DPU INTF0 timing are reprogrammed.
// startTpgStream() stops INTF0 at a frame boundary, leaves SEND_VIDEO, updates the clocks/registers and
// restarts the pipeline (a short black gap of roughly one stream-start sequence; the link never drops).
bool DpBridge::retimeStream(uint32_t timingId)
{
    const DpLink link = fHotplug.link();
    const DpExternalTiming *timing = findTiming(timingId);
    if (!fStreamOn || fActiveMode < 3u || !fLinkUp || !fPhyConfigured || fHotplug.status() != DpHotplugStatus::Active) {
        note("retime %u: stream not live (status=%u active=%u stream=%u link=%u phy=%u)", timingId,
             uint32_t(fHotplug.status()), fActiveMode, fStreamOn ? 1u : 0u, fLinkUp ? 1u : 0u, fPhyConfigured ? 1u : 0u);
        return false;
    }
    if (!timing) {
        note("retime %u: EDID has no 2560x1440 mode at %u Hz", timingId, dpTimingRefreshHz(timingId));
        return false;
    }
    if (!timingFits(*timing, link)) {
        note("retime %u: %u Hz does not fit current link %u x%u", timingId,
             dpTimingRefreshHz(timingId), link.rateKhz / 100u, link.lanes);
        return false;
    }
    note("retime: timing %u -> %u Hz (link %u x%u stays up, no retrain)", timingId,
         dpTimingRefreshHz(timingId), link.rateKhz / 100u, link.lanes);
    live("retime");
    if (!startTpgStream(link, *timing)) {
        note("retime to timing %u failed", timingId);
        return false;
    }
    fTimingId = timingId;
    note("retimed: timing %u applied (%ux%u@%u, link unchanged)", timingId, fWidth, fHeight, fRefresh);
    return true;
}

// -------------------------------------------------------------------------------------------------------- probe

bool DpBridge::probeDpcdAndEdid()
{
    uint8_t caps[16] = {};
    if (fIo.auxRead(0x000, caps, sizeof caps) != DpAuxStatus::Ack) {
        note("DPCD 0x000 read failed (aux=%u intr=0x%08x)", fAuxTransfers, fAuxLastIntr);
        strlcpy(fStage, "dpcd-fail", sizeof fStage);
        return false;
    }
    note("DPCD rev=0x%02x maxRate=0x%02x lanes=%u enh=%u downspread=%u",
         caps[0], caps[1], caps[2] & 0x1fu, (caps[2] >> 7) & 1u, caps[3] & 1u);
    fDpcdMaxRate = caps[1];
    fDpcdMaxLanes = caps[2] & 0x1fu;

    uint8_t edid[256] = {};
    size_t length = 128;
    bool ok = true;
    for (size_t offset = 0; offset < length; offset += 16) {
        DpAuxStatus status = DpAuxStatus::Defer;
        for (int attempt = 0; attempt < 4; ++attempt) {
            status = fIo.readEdid(offset, edid + offset, 16);
            if (status == DpAuxStatus::Ack) break;
            if (status != DpAuxStatus::Defer && status != DpAuxStatus::Timeout) break;
        }
        if (status != DpAuxStatus::Ack) {
            ok = false;
            break;
        }
        if (offset == 112) {
            const uint8_t blocks = edid[126];
            length = (size_t(blocks) + 1u) * 128u;
            if (length > sizeof edid) {
                ok = false;
                break;
            }
        }
    }
    if (!ok) {
        note("EDID read failed");
        strlcpy(fStage, "edid-fail", sizeof fStage);
        return false;
    }
    const size_t stored = length <= sizeof fEdid ? length : sizeof fEdid;
    memcpy(fEdid, edid, stored);
    fEdidLength = stored;
    EdidInfo info;
    const EdidStatus parsed = parseEdid(edid, length, info);
    fEdidParseResult = int(parsed);
    if (parsed != EdidStatus::Ok) {
        note("EDID parse failed (%d, %u bytes)", int(parsed), unsigned(length));
        strlcpy(fStage, "edid-bad", sizeof fStage);
        return false;
    }
    note("EDID %u bytes mfg=%.4s product=0x%04x modes=%u",
         unsigned(length), info.manufacturer, info.productCode, unsigned(info.modeCount));
    for (size_t i = 0; i < info.modeCount && i < 8; ++i) {
        const DpTiming &t = info.modes[i].timing;
        const uint64_t pixels = uint64_t(t.hActive + t.hBlank) * (t.vActive + t.vBlank);
        const uint32_t hz = pixels ? uint32_t(uint64_t(t.pixelKhz) * 1000ULL / pixels) : 0u;
        note("  mode %u: %ux%u@%u pclk=%ukHz vic=%u", unsigned(i), t.hActive, t.vActive, hz,
             t.pixelKhz, unsigned(info.modes[i].vic));
    }
    if (info.modeCount) {
        const DpTiming &t = info.modes[0].timing;
        const uint64_t pixels = uint64_t(t.hActive + t.hBlank) * (t.vActive + t.vBlank);
        fWidth = t.hActive;
        fHeight = t.vActive;
        fRefresh = pixels ? uint32_t(uint64_t(t.pixelKhz) * 1000ULL / pixels) : 0u;
    }
    fModes = uint32_t(info.modeCount);
    strlcpy(fStage, "edid-ok", sizeof fStage);
    return true;
}

// -------------------------------------------------------------------------------------------------------- worker

void DpBridge::reconcile(const PortState &port, bool havePort, bool irq)
{
    live("reconcile");
    const uint32_t mode = enableMode();
    const bool prevHpdHigh = fLastHpdHigh;
    if (havePort) fLastHpdHigh = port.hpd && port.dp;
    PortState state = port;
    if (fForce) {
        state = {};
        state.seen = true;
        state.attached = true;
        state.dp = true;
        state.hpd = true;
        state.orientation = fForceOrientation ? 1u : 0u;
        const uint32_t lanes = fForceLanes;
        state.pin = lanes == 4u ? 3u : (lanes == 2u ? 4u : 5u);
        state.mux = lanes == 4u ? kMuxDp4 : kMuxUsb3Dp;
        // Prefer what PD actually negotiated when a notification exists; the
        // force switch only overrides a missing/low HPD, not the pin mapping.
        if (havePort && port.seen && port.orientation <= 1) {
            state.orientation = port.orientation;
            if (port.dp && port.pin && port.mux) {
                state.pin = port.pin;
                state.mux = port.mux;
            }
        }
        // force=1 may synthesize "plugged" for boot/no-HPD, but a real unplug must still
        // take effect once we have been live with a real HPD high.
        if (havePort && port.seen && prevHpdHigh && (!port.hpd || !port.dp) &&
            (fPowered || fStreamOn || fLinkUp)) {
            state.hpd = false;
            state.dp = false;
        }
    } else if (!havePort || !state.seen) {
        if (fPowered || fStreamOn || fLinkUp || fHotplug.status() != DpHotplugStatus::Disconnected) {
            (void)fHotplug.hpd(fIo, false, false, 0);
            powerDown();
        }
        fRetryCount = 0;
        fRetryWanted = false;
        fRetrainDirty = false;
        return;
    }

    const PlugPlan plan = plugPlan(state);
    const bool plugged = mode != 0u && state.dp && state.hpd && plan.drive;
    if (!plugged) {
        if (fPowered || fStreamOn || fLinkUp || fHotplug.status() != DpHotplugStatus::Disconnected) {
            (void)fHotplug.hpd(fIo, false, false, 0);
            powerDown();
        }
        fRetryCount = 0;
        fRetryWanted = false;
        fRetrainDirty = false;
        return;
    }

    const unsigned orientation = state.orientation == 1u ? 1u : 0u;
    if (fPowered && fOrientation != orientation) powerDown();
    if (fPowered && fRetrainDirty) {
        note("full rebuild before retrain (orientation=%u)", orientation);
        powerDown();
    }
    if (!fPowered) {
        if (!powerUp(state, plan)) return;
    }
    live("powered");

    if (mode == 1u) {
        if (fStreamOn) stopStream();    // mode 3/2->1: the output (TPG or DPU) must stop
        if (!fProbed) {
            fProbed = true;
            (void)probeDpcdAndEdid();
        }
        fRetryCount = 0;
        fRetryWanted = false;
        fRetrainDirty = false;
        fActiveMode = 1u;
        return;
    }

    const uint32_t phyOnly = __atomic_load_n(&fPhyOnly, __ATOMIC_ACQUIRE);
    if (mode >= 2u && phyOnly != 0u) {
        bool ok = false;
        if (phyOnly == 1u) {
            ok = enableLinkClocks();
            strlcpy(fStage, ok ? "linkclk-only-ok" : "linkclk-only-fail", sizeof fStage);
            note("debug link-clock-only: %s", ok ? "ok" : "fail");
        } else if (phyOnly == 2u) {
            ok = fIo.setPhy(270000u, plan.lanes, 0u, 0u);   // HBR 2700 Mbps/lane, swing/pre 0
            strlcpy(fStage, ok ? "phy-only-ok" : "phy-only-fail", sizeof fStage);
            note("debug PHY-only (HBR 2700, %u lanes): %s", plan.lanes, ok ? "ok" : "fail");
        }
        fStatus = ok ? 1u : 0u;
        fActiveMode = 0;
        fLinkUp = false;
        fStreamOn = false;
        return;
    }

    // An IRQ_HPD while video is running only needs a full rebuild if the sink's link status
    // says CR/EQ is no longer healthy; otherwise keep the running stream untouched.
    if (irq && mode >= 2u && fPowered && fHotplug.status() == DpHotplugStatus::Active &&
        fStreamOn && fActiveMode == mode) {
        uint8_t irqBytes[8] = {};
        const bool healthy =
            fIo.auxRead(kDpSinkCount, irqBytes, sizeof irqBytes) == DpAuxStatus::Ack &&
            dp_train_detail::linkEqualized(irqBytes + 2, plan.lanes);
        if (!healthy) {
            note("IRQ_HPD with unhealthy link: full rebuild");
            (void)fHotplug.hpd(fIo, false, false, 0);
            fRetrainDirty = true;
            irq = false;
        }
    }
    // A live stream plus a pending timing-element change (WindowServer selected another refresh rate through
    // NativeGopDisplay, or the sm8750_dp_timing debug sysctl): retime in place; the trained link is untouched.
    // This runs before the "running and healthy, nothing to do" return because the worker is woken only by the
    // request (irq=false).
    if (fHotplug.status() == DpHotplugStatus::Active && fStreamOn && fActiveMode == mode) {
        const uint32_t wantTiming = requestedTimingId();
        if (mode >= 3u && wantTiming != fTimingId) {
            if (retimeStream(wantTiming)) return;
            // The requested rate failed: fall back to the 120 Hz default so the display does not stay dark.
            note("retime to timing %u failed; falling back to 120 Hz", wantTiming);
            setRequestedTimingId(kDefaultTimingId);
            if (fTimingId == kDefaultTimingId || retimeStream(kDefaultTimingId)) return;
            // Even the rollback failed: tear the stream down like a failed start; the retry rebuilds at 120 Hz.
            note("retime rollback failed: hotplug left disconnected");
            (void)fHotplug.hpd(fIo, false, false, 0);
            fActiveMode = 0;
            fLinkUp = false;
            fStreamOn = false;
            fProbed = false;
            fTimingId = 0;
            fStatus = uint32_t(DpHotplugStatus::StreamFailed);
            strlcpy(fStage, "stream-failed", sizeof fStage);
            fRetrainDirty = true;
            if (fRetryCount < 2u) {
                ++fRetryCount;
                fRetryWanted = true;
            } else {
                fRetryWanted = false;
            }
            return;
        }
        if (!irq) return;
    }
    {
        const uint8_t d0 = 1; // DP_SET_POWER: D0, so a sleeping sink answers AUX
        (void)fIo.auxWrite(0x00600, &d0, 1);
    }
    live("hpd");
    if (mode >= 2u) fRetrainDirty = true;
    const DpHotplugStatus status = fHotplug.hpd(fIo, true, irq, plan.lanes);
    live("hpd-done");
    fStatus = uint32_t(status);
    if (status == DpHotplugStatus::Active) {
        // hpd() returns Active without calling startStream when the link is already up, so a mode change (3<->2, 2<->4)
        // must reconfigure the stream here: mode 2 stops the DPU and programs TPG, mode 3/4 starts DPU INTF0. Only publish
        // active/link after the stream really started; a failure must not make the hotplug poll think mode 3/4 is live.
        const bool streamChanged = !fStreamOn || fActiveMode != mode;
        if (streamChanged) {
            const DpLink link = fHotplug.link();
            const DpExternalModes &modes = fHotplug.modes();
            const uint32_t wantTiming = requestedTimingId();
            // The selected timing element first (1000=120, 1001=100, 1002=60). If the EDID has no DTD for it or
            // it does not fit the trained link, fall back to the 120 Hz default, as fix5 always ran.
            const DpExternalTiming *chosen = findTiming(wantTiming);
            uint32_t chosenId = chosen ? wantTiming : 0;
            if (chosen && !timingFits(*chosen, link)) {
                note("timing %u (%u Hz) does not fit link %u x%u", wantTiming, dpTimingRefreshHz(wantTiming),
                     link.rateKhz / 100u, link.lanes);
                chosen = nullptr;
                chosenId = 0;
            }
            if (!chosen) {
                for (size_t i = 0; i < modes.count; ++i) {
                    const DpExternalTiming &m = modes.modes[i];
                    if (m.horizontal.active == 2560u && m.vertical.active == 1440u &&
                        m.vertical.total == 1525u && timingFits(m, link)) {
                        chosen = &m;
                        chosenId = kDefaultTimingId;
                        break;
                    }
                }
                if (chosen && chosenId != wantTiming) {
                    note("timing %u (%u Hz) unavailable; using 120 Hz", wantTiming, dpTimingRefreshHz(wantTiming));
                    setRequestedTimingId(kDefaultTimingId);
                }
            }
            if (!chosen || !startTpgStream(link, *chosen)) {
                (void)fHotplug.hpd(fIo, false, false, 0);   // teardown + model Disconnected, so the next event re-activates
                fActiveMode = 0;
                fLinkUp = false;
                fStreamOn = false;
                fProbed = false;
                fTimingId = 0;
                fStatus = uint32_t(DpHotplugStatus::StreamFailed);
                note("mode %u stream start failed: hotplug left disconnected", mode);
                strlcpy(fStage, "stream-failed", sizeof fStage);
                fRetrainDirty = true;
                if (fRetryCount < 2u) {
                    ++fRetryCount;
                    fRetryWanted = true;
                } else {
                    fRetryWanted = false;
                }
                return;
            }
            fTimingId = chosenId;
        }
        fActiveMode = mode;
        fLinkUp = true;
        fStreamOn = true;
        fRetryCount = 0;
        fRetryWanted = false;
        fRetrainDirty = false;
        fLastLinkChangeMs = dpNowMs();
    } else {
        fActiveMode = 0;
        fLinkUp = false;
        fStreamOn = false;
        fProbed = false;
        fTimingId = 0;
        fRetrainDirty = true;
        if (fRetryCount < 2u) {
            ++fRetryCount;
            fRetryWanted = true;
        } else {
            fRetryWanted = false;
        }
        note("hotplug failed: status=%u (retry %u/2 pending=%u)", uint32_t(status), fRetryCount,
             fRetryWanted ? 1u : 0u);
        strlcpy(fStage, "hotplug-failed", sizeof fStage);
    }
}

} // namespace sm8750dpbridge
