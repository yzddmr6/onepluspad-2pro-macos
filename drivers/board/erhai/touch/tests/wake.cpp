// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for the NT36536 display sleep/wake, cascade firmware reload,
// and edge-latched GPIO162 state machine (including regression coverage for
// resting-low GPIO162 with bias-disable per sm8750-erhai.dts).
#include "ErhaiTouchWake.h"
#include <assert.h>
#include <stdint.h>

namespace {

struct FakeTouchHw {
    bool firmwareAlive = true;
    bool reloadOk = true;
    bool gpioRestingLow = true;   // Physical GPIO162 rests LOW between falling-edge pulses!
    unsigned pendingEdges = 0;    // Latched falling edges visible via TLMM kCfgRawStatus INTR_STATUS
    bool raceEdgeAfterDrain = false;  // Latched right after drain clears, before/at armIrq
    bool nextFrameRecovery = false;
    bool irqArmed = false;
    unsigned sleepCalls = 0;
    unsigned syncCalls = 0;
    unsigned checkCalls = 0;
    unsigned reloadCalls = 0;
    unsigned frameReads = 0;
    unsigned maskClearCalls = 0;
    unsigned armCalls = 0;

    void onSleep()
    {
        irqArmed = false;
        ++sleepCalls;
    }

    void syncPen() { ++syncCalls; }

    bool checkFirmwareAlive()
    {
        ++checkCalls;
        return firmwareAlive;
    }

    bool reloadFirmware()
    {
        ++reloadCalls;
        if (!reloadOk) return false;
        firmwareAlive = true;
        return true;
    }

    bool irqLatched() const { return pendingEdges > 0; }

    void maskAndClearIrq()
    {
        irqArmed = false;
        if (pendingEdges > 0) --pendingEdges;
        ++maskClearCalls;
    }

    void armIrq()
    {
        irqArmed = true;
        ++armCalls;
        if (raceEdgeAfterDrain) {
            raceEdgeAfterDrain = false;
            ++pendingEdges;
        }
    }

    bool readFrame()
    {
        ++frameReads;
        if (nextFrameRecovery) {
            nextFrameRecovery = false;
            firmwareAlive = false;
            return false;
        }
        return true;
    }
};

}  // namespace

int main()
{
    using namespace erhaitouch;

    // 1. Boot signature & recovery frame verification.
    {
        const uint8_t okHead[6] = {0x09, 0x10, 0x20, 0x30, 0x40, 0x00};
        const uint8_t recHead[6] = {0x77, 0x77, 0x77, 0x77, 0x77, 0x77};
        assert(isRecoveryFrame(recHead, 6));
        assert(!isRecoveryFrame(okHead, 6));
        assert(bootSignatureOk(0xa0, 0x12, 0xed, okHead, 0x12));
        assert(bootSignatureOk(0xaf, 0x12, 0xed, nullptr, 0x12));
        // Reset / unprogrammed SRAM (0x00 or 0xff) is rejected.
        assert(!bootSignatureOk(0x00, 0x12, 0xed, okHead, 0x12));
        assert(!bootSignatureOk(0xa3, 0x00, 0xff, okHead, 0));
        assert(!bootSignatureOk(0xa3, 0xff, 0x00, okHead, 0));
        assert(!bootSignatureOk(0xa3, 0x12, 0xec, okHead, 0x12));
        assert(!bootSignatureOk(0xa3, 0x13, 0xec, okHead, 0x12));
        assert(!bootSignatureOk(0xa3, 0x12, 0xed, recHead, 0x12));
    }

    // 2. Display sleep -> wake after panel reset (SRAM lost) + latched falling edges:
    //    pauses cleanly on sleep, reloads cascade firmware on wake, drains latched edges,
    //    arms IRQ in Active, and returns bounded kActiveIdleWaitMs when idle.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        m.expectedFwVer = 0x12;

        // Sleep: masks IRQ, returns bounded 60 s idle wait, zero SPI reads while asleep.
        assert(m.step(hw, true, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Asleep && m.sleeps == 1 && !hw.irqArmed);
        assert(m.step(hw, true, true) == kAsleepWaitMs);
        assert(m.sleeps == 1 && hw.sleepCalls == 2 && hw.checkCalls == 0 && hw.frameReads == 0);

        // Panel resets TDDI SRAM across sleep, 1 stale edge cleared on Wake, then 3 edges arrive.
        hw.firmwareAlive = false;
        hw.pendingEdges = 4;  // Wake maskAndClearIrq consumes 1, leaving 3 real edges
        hw.raceEdgeAfterDrain = true;

        const uint32_t waitMs = m.step(hw, false, true);
        assert(waitMs == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active);
        assert(m.wakes == 1 && m.aliveChecks == 0 && m.aliveSkips == 0 && m.reloads == 1);
        assert(m.drainedFrames == 3 && hw.frameReads == 3 && hw.irqArmed);
        // The edge arriving at armIrq() stays latched for the next pass and interrupts immediately.
        assert(hw.irqLatched());
        assert(m.step(hw, false, true) == kActiveIdleWaitMs);
        assert(hw.frameReads == 4 && !hw.irqLatched() && hw.irqArmed);
    }

    // 3. Display sleep -> wake even when passive SRAM still holds stale 0xa0 (L12B stays powered across
    //    DCS 0x10/0x11): unconditionally reloads cascade firmware (500 ms TDDI settle) rather than trusting
    //    T=0 ms SRAM, then drains latched edges and re-arms cleanly.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        assert(m.step(hw, true, true) == kAsleepWaitMs);
        hw.firmwareAlive = true;
        hw.pendingEdges = 3;  // 1 cleared on Wake + 2 frames in Active

        assert(m.step(hw, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active);
        assert(m.wakes == 1 && m.aliveChecks == 0 && m.aliveSkips == 0 && m.reloads == 1);
        assert(m.drainedFrames == 2 && hw.frameReads == 2 && hw.irqArmed);

        // Non-sleep FwCheckOrReload probe (forceReload == false) uses checkFirmwareAlive().
        m.phase = WakePhase::FwCheckOrReload;
        assert(m.step(hw, false, true) == kActiveIdleWaitMs);
        assert(m.aliveChecks == 1 && m.aliveSkips == 1 && m.reloads == 1);
    }

    // 4. Reload failure retries after 1500 ms (NVT_TOUCH_ESD_CHECK_PERIOD) without dropping to Active;
    //    succeeds on retry.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        m.step(hw, true, true);
        hw.firmwareAlive = false;
        hw.reloadOk = false;

        assert(m.step(hw, false, true) == kAwakeCheckMs);
        assert(m.phase == WakePhase::FwCheckOrReload && m.reloadFailures == 1 && m.forceReload);
        assert(!hw.irqArmed);

        hw.reloadOk = true;
        assert(m.step(hw, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active && m.reloads == 1 && !m.forceReload && hw.irqArmed);
    }

    // 5. Six-0x77 ESD recovery frame in Active transitions to FwCheckOrReload and reloads firmware.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        hw.pendingEdges = 1;
        hw.nextFrameRecovery = true;

        assert(m.step(hw, false, true) == kDrainYieldMs);
        assert(m.phase == WakePhase::FwCheckOrReload && m.forceReload);

        assert(m.step(hw, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active && m.reloads == 1 && !m.forceReload && hw.irqArmed);
    }

    // 6. Continuous latched burst (> kMaxDrainFrames) is bounded per pass and finishes next pass.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        hw.pendingEdges = kMaxDrainFrames + 3;

        assert(m.step(hw, false, true) == kDrainYieldMs);
        assert(m.phase == WakePhase::Active && hw.frameReads == kMaxDrainFrames && !hw.irqArmed);

        assert(m.step(hw, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active && hw.frameReads == kMaxDrainFrames + 3 && hw.irqArmed);
    }

    // 7. Regression for Issues #119/#122: GPIO162 rests physically LOW between falling-edge pulses
    //    (gpioRestingLow == true, pendingEdges == 0). Untouched boot & wake must immediately stay in
    //    Active with IRQ armed, perform ZERO SPI reads, and wait 60 s bounded when IRQ is live.
    {
        FakeTouchHw hw;
        hw.gpioRestingLow = true;
        hw.pendingEdges = 0;
        TouchWakeMachine m;

        assert(m.step(hw, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active && hw.irqArmed && hw.frameReads == 0);
        // IRQ-down fallback interval remains distinct from live Active.
        assert(m.step(hw, false, false) == kFallbackPollMs && hw.frameReads == 0);
    }

    return 0;
}
