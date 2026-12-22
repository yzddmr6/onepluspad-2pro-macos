// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 DisplayPort bring-up: the hardware side of the software model in
// DpHotplug.h / DpLinkTrain.h. One worker enters reconcile(); all MMIO happens
// there. The model owns caps / EDID / link training / mode selection; this
// object owns the QMP PHY, clocks, AUX, DP controller and the 8bpc TPG stream.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include "DpHotplug.h"

class IOService;

namespace sm8750dpbridge {

inline uint64_t dpNowMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ULL;
}

class DpBridge {
public:
    DpBridge();

    bool init();

    // 0 off, 1 power + AUX + DPCD/EDID, 2 + link training + DP controller TPG.
    void setEnableMode(uint32_t mode);
    uint32_t enableMode() const;

    // Debug-only: ignore PMIC GLINK HPD and use a synthetic plugged port.
    void setForce(bool force, uint32_t lanes, uint32_t orientation);
    bool force() const;

    // Called from Sm8750Dp's worker (never from the GLINK callback).
    void reconcile(const sm8750dp::PortState &port, bool havePort, bool irq);

    bool linkUp() const;
    uint32_t activeMode() const;
    void formatStatus(char *out, size_t size) const;
    // Debug: the raw EDID from the last probe and parseEdid's EdidStatus value
    // (Ok=0 .. BadExtension=7; -1 before any parse).
    const uint8_t *edidBytes(size_t *length) const;
    int edidParseResult() const;
    // Debug: skip the stream/TPG setup after PHY + link training (0/1).
    void setSkipTpg(bool skip);
    bool skipTpg() const;
    // Debug: 1 = only enableLinkClocks, 2 = full configurePhy, 0 = normal training/stream.
    void setPhyOnly(uint32_t value);
    uint32_t phyOnly() const;
    // Debug: publish the current stage immediately (DPStageLive/DPStageSeq) and update fStage.
    void setOwner(IOService *owner);
    void live(const char *stage);
    // Training failure retry / HPD debounce helpers (worker thread).
    bool retryWanted() const { return fRetryWanted; }
    void cancelRetry() { fRetryWanted = false; fRetryCount = 0; }
    uint64_t lastLinkChangeMs() const { return fLastLinkChangeMs; }
    uint32_t dpcdMaxRate() const { return fDpcdMaxRate; }
    uint32_t dpcdMaxLanes() const { return fDpcdMaxLanes; }
    // External stream timing element: the ID WindowServer selected through NativeGopDisplay (or the
    // sm8750_dp_timing debug sysctl); 1000 = 120 Hz, 1001 = 100 Hz, 1002 = 60 Hz (DpExt.h / DpExternalModes.h).
    // fTimingId is the one the running stream was started at; the request persists across unplug/replug and is
    // applied by the worker (a live stream is retimed in place at 120/100/60, the link stays HBR3 x2).
    uint32_t timingId() const { return fTimingId; }
    uint32_t requestedTimingId() const { return __atomic_load_n(&fRequestedTimingId, __ATOMIC_ACQUIRE); }
    void setRequestedTimingId(uint32_t id) { __atomic_store_n(&fRequestedTimingId, id, __ATOMIC_RELEASE); }
    // Debug: raw AHB interrupt status words while powered (0 when off).
    uint32_t intrStatus1();
    uint32_t intrStatus2();

private:
    struct Io {
        DpBridge *bridge = nullptr;
        sm8750dp::DpAuxStatus auxRead(uint32_t addr, uint8_t *buf, size_t len);
        sm8750dp::DpAuxStatus auxWrite(uint32_t addr, const uint8_t *buf, size_t len);
        sm8750dp::DpAuxStatus readEdid(size_t offset, uint8_t *buf, size_t size);
        bool setPhy(uint32_t rateKhz, unsigned lanes, unsigned swing, unsigned preemphasis);
        void setPattern(sm8750dp::DpTrainingPattern pattern);
        void delayUs(unsigned us);
        bool startStream(sm8750dp::DpLink link, const sm8750dp::DpExternalTiming &timing);
        void teardown();
    };

    struct Mnd {
        uint32_t m = 0, n = 0, d = 0, mReg = 0, nReg = 0, dReg = 0;
        bool useMnd = false;
    };

    bool openWindows();
    void closeWindows();
    uint32_t rd(volatile uint8_t *base, uint32_t off);
    void wr(volatile uint8_t *base, uint32_t off, uint32_t value);
    bool waitBits(volatile uint8_t *base, uint32_t off, uint32_t mask, uint32_t value,
                  uint32_t tries, uint32_t delayUs);
    bool waitIntr2Ack(uint32_t bit, uint32_t msLimit);
    void ackPendingIntr1();
    void ackPendingIntr2();
    bool branchOn(volatile uint8_t *base, uint32_t off);
    bool gdscOn(volatile uint8_t *base, uint32_t off);

    bool powerUp(const sm8750dp::PortState &port, const sm8750dp::PlugPlan &plan);
    void powerDown();
    bool qmpPowerUp();
    bool qmpComConfig(const sm8750dp::PortState &port, const sm8750dp::PlugPlan &plan);
    bool auxInit();
    bool enableLinkClocks();
    bool configurePhy(uint32_t rateKhz, unsigned lanes, unsigned swing, unsigned preemphasis);
    bool configureControllerLink(uint32_t rateKhz, unsigned lanes);
    bool startTpgStream(const sm8750dp::DpLink &link, const sm8750dp::DpExternalTiming &timing);
    void stopStream();
    bool probeOnly();
    bool probeDpcdAndEdid();
    const sm8750dp::DpExternalTiming *findTiming(uint32_t timingId) const;
    bool timingFits(const sm8750dp::DpExternalTiming &timing, sm8750dp::DpLink link) const;
    bool retimeStream(uint32_t timingId);
    sm8750dp::DpAuxStatus auxTransfer(bool native, bool read, bool noStop, uint32_t addr,
                                    uint8_t *buf, size_t len, uint32_t tries);
    sm8750dp::DpAuxStatus auxRaw(bool native, bool read, bool noStop, uint32_t addr,
                               uint8_t *buf, size_t len);
    uint32_t calcTu(uint32_t pclkKhz, uint32_t hActive, uint32_t lanes, uint32_t rateKhz,
                    uint32_t *tuReg, uint32_t *validBoundary);
    Mnd solvePixelMnd(uint32_t targetKhz, uint32_t parentKhz);
    void note(const char *fmt, ...) __printflike(2, 3);

    // MMIO windows are opened lazily so an unused driver touches no hardware.
    bool fOpened = false;
    bool fMapped = false;
    IOMemoryMap *fGccMap = nullptr;
    IOMemoryMap *fTcsrMap = nullptr;
    IOMemoryMap *fDispCcMap = nullptr;
    IOMemoryMap *fQmpMap = nullptr;
    IOMemoryMap *fDpMap = nullptr;
    volatile uint8_t *fGcc = nullptr;
    volatile uint8_t *fTcsr = nullptr;
    volatile uint8_t *fDispCc = nullptr;
    volatile uint8_t *fQmp = nullptr;
    volatile uint8_t *fDp = nullptr;

    volatile uint32_t fEnableMode = 0;
    volatile uint32_t fForce = 0;
    volatile uint32_t fForceLanes = 4;
    volatile uint32_t fForceOrientation = 0;
    volatile bool fSkipTpg = false;
    volatile uint32_t fPhyOnly = 0;

    bool fPowered = false;
    bool fLinkUp = false;
    bool fStreamOn = false;
    bool fPhyConfigured = false;
    bool fQmpComConfigured = false;
    bool fLinkClocksOn = false;
    bool fAuxClocksOn = false;
    bool fQmpPowered = false;
    bool fPixelClockOn = false;
    bool fEnhanced = false;
    bool fDownspread = false;
    uint32_t fPhyRateKhz = 0;
    unsigned fPhyLanes = 0;
    unsigned fOrientation = 0;
    uint32_t fActiveMode = 0;
    uint32_t fStatus = 0;          // DpHotplugStatus
    uint32_t fAuxTransfers = 0;
    uint32_t fAuxErrors = 0;
    uint32_t fAuxLastIntr = 0;
    uint32_t fQmpRateKhz = 0;
    uint32_t fQmpVcoDivKhz = 0;
    uint32_t fLinkConfig = 0;
    uint32_t fModes = 0;
    uint32_t fWidth = 0, fHeight = 0, fRefresh = 0;
    uint32_t fTimingId = 0;            // applied timing element ID (0 before the first stream)
    uint32_t fRequestedTimingId = sm8750dp::kDefaultTimingId;   // WindowServer / sysctl selection, kept across replug
    bool fProbed = false;
    char fStage[48]{};
    IOService *fOwner = nullptr;
    uint32_t fStageSeq = 0;
    bool fRetrainDirty = false;      // a training/stream attempt happened since the last powerDown
    bool fRetryWanted = false;       // ask the worker for a delayed full-rebuild retry
    uint32_t fRetryCount = 0;        // retries already scheduled (max 2)
    bool fLastHpdHigh = false;       // real port HPD+DP was high on the last reconcile
    uint64_t fLastLinkChangeMs = 0;  // time of the last successful stream start
    uint8_t fDpcdMaxRate = 0;        // DPCD 0x001, from the last EDID/caps probe
    uint8_t fDpcdMaxLanes = 0;       // DPCD 0x002[4:0]
    char fLastError[80]{};
    uint8_t fEdid[256]{};
    size_t fEdidLength = 0;
    int fEdidParseResult = -1;

    sm8750dp::DpHotplug fHotplug;
    Io fIo;
};

} // namespace sm8750dpbridge
