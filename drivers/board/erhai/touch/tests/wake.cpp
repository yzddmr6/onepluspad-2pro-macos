// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for the NT36536 display sleep/wake, cascade firmware reload,
// and edge-latched GPIO162 state machine (including regression coverage for
// resting-low GPIO162 with bias-disable per sm8750-erhai.dts).
#include "TouchWake.h"
#include "TouchSetting.h"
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
    bool enterGestureOk = true;
    bool policyAcceptsWake = true;
    sm8750touch::GestureFrame nextGesture = sm8750touch::GestureFrame::Other;
    bool irqArmed = false;
    unsigned sleepCalls = 0;
    unsigned enterGestureCalls = 0;
    unsigned gestureReads = 0;
    unsigned doubleTapCalls = 0;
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

    bool enterGesture()
    {
        ++enterGestureCalls;
        if (!enterGestureOk) {
            irqArmed = false;
            return false;
        }
        irqArmed = true;
        return true;
    }

    sm8750touch::GestureFrame readGestureFrame()
    {
        ++gestureReads;
        const auto res = nextGesture;
        nextGesture = sm8750touch::GestureFrame::Other;
        if (res == sm8750touch::GestureFrame::Recovery) firmwareAlive = false;
        return res;
    }

    bool onDoubleTap()
    {
        ++doubleTapCalls;
        return policyAcceptsWake;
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
    using namespace sm8750touch;

    // 1. Display sleep -> wake after panel reset (SRAM lost) + latched falling edges:
    //    pauses cleanly on sleep, reloads cascade firmware on wake, drains latched edges,
    //    arms IRQ in Active, and returns bounded kActiveIdleWaitMs when idle.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;

        // Sleep: masks IRQ, returns bounded 60 s idle wait, zero SPI reads while asleep.
        assert(m.step(hw, true, false, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Asleep && m.sleeps == 1 && !hw.irqArmed);
        assert(m.step(hw, true, false, true) == kAsleepWaitMs);
        assert(m.sleeps == 1 && hw.sleepCalls == 2 && hw.checkCalls == 0 && hw.frameReads == 0);

        // Panel resets TDDI SRAM across sleep, 1 stale edge cleared on Wake, then 3 edges arrive.
        hw.firmwareAlive = false;
        hw.pendingEdges = 4;  // Wake maskAndClearIrq consumes 1, leaving 3 real edges
        hw.raceEdgeAfterDrain = true;

        const uint32_t waitMs = m.step(hw, false, false, true);
        assert(waitMs == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active);
        assert(m.wakes == 1 && m.aliveChecks == 0 && m.aliveSkips == 0 && m.reloads == 1);
        assert(m.drainedFrames == 3 && hw.frameReads == 3 && hw.irqArmed);
        // The edge arriving at armIrq() stays latched for the next pass and interrupts immediately.
        assert(hw.irqLatched());
        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(hw.frameReads == 4 && !hw.irqLatched() && hw.irqArmed);
    }

    // 2. Display sleep -> wake even when passive SRAM still holds stale 0xa0 (L12B stays powered across
    //    DCS 0x10/0x11): unconditionally reloads cascade firmware (500 ms TDDI settle) rather than trusting
    //    T=0 ms SRAM, then drains latched edges and re-arms cleanly.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        assert(m.step(hw, true, false, true) == kAsleepWaitMs);
        hw.firmwareAlive = true;
        hw.pendingEdges = 3;  // 1 cleared on Wake + 2 frames in Active

        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active);
        assert(m.wakes == 1 && m.aliveChecks == 0 && m.aliveSkips == 0 && m.reloads == 1);
        assert(m.drainedFrames == 2 && hw.frameReads == 2 && hw.irqArmed);

        // Non-sleep FwCheckOrReload probe (forceReload == false) uses checkFirmwareAlive().
        m.phase = WakePhase::FwCheckOrReload;
        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(m.aliveChecks == 1 && m.aliveSkips == 1 && m.reloads == 1);
    }

    // 3. Reload failure retries after 1500 ms (NVT_TOUCH_ESD_CHECK_PERIOD) without dropping to Active;
    //    succeeds on retry.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        m.step(hw, true, false, true);
        hw.firmwareAlive = false;
        hw.reloadOk = false;

        assert(m.step(hw, false, false, true) == kAwakeCheckMs);
        assert(m.phase == WakePhase::FwCheckOrReload && m.reloadFailures == 1 && m.forceReload);
        assert(!hw.irqArmed);

        hw.reloadOk = true;
        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active && m.reloads == 1 && !m.forceReload && hw.irqArmed);
    }

    // 4. Six-0x77 ESD recovery frame in Active transitions to FwCheckOrReload and reloads firmware.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        hw.pendingEdges = 1;
        hw.nextFrameRecovery = true;

        assert(m.step(hw, false, false, true) == kDrainYieldMs);
        assert(m.phase == WakePhase::FwCheckOrReload && m.forceReload);

        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active && m.reloads == 1 && !m.forceReload && hw.irqArmed);
    }

    // 5. Continuous latched burst (> kMaxDrainFrames) is bounded per pass and finishes next pass.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        hw.pendingEdges = kMaxDrainFrames + 3;

        assert(m.step(hw, false, false, true) == kDrainYieldMs);
        assert(m.phase == WakePhase::Active && hw.frameReads == kMaxDrainFrames && !hw.irqArmed);

        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active && hw.frameReads == kMaxDrainFrames + 3 && hw.irqArmed);
    }

    // 6. Regression for Issues #119/#122: GPIO162 rests physically LOW between falling-edge pulses
    //    (gpioRestingLow == true, pendingEdges == 0). Untouched boot & wake must immediately stay in
    //    Active with IRQ armed, perform ZERO SPI reads, and wait 60 s bounded when IRQ is live.
    {
        FakeTouchHw hw;
        hw.gpioRestingLow = true;
        hw.pendingEdges = 0;
        TouchWakeMachine m;

        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active && hw.irqArmed && hw.frameReads == 0);
        // IRQ-down fallback interval remains distinct from live Active.
        assert(m.step(hw, false, false, false) == kFallbackPollMs && hw.frameReads == 0);
    }

    // 7. Display-off gesture mode: enters once, keeps asleep() true, drains non-double-tap frames with
    //    maskAndClearIrq + armIrq, yields on burst > kMaxDrainFrames, and wakes once on accepted DoubleTap.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;

        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Gesture && m.asleep() && m.gestureArmed());
        assert(m.sleeps == 1 && m.gestureArms == 1 && hw.enterGestureCalls == 1 && hw.irqArmed);

        // Repeated idle passes while in Gesture must not re-send enterGesture().
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(hw.enterGestureCalls == 1 && hw.irqArmed && hw.armCalls == 1);

        // Non-double-tap gesture frame: masked/cleared before read, re-armed after drain, no wake requested.
        hw.pendingEdges = 1;
        hw.nextGesture = GestureFrame::Other;
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Gesture && hw.gestureReads == 1 && hw.maskClearCalls == 1 && hw.irqArmed);
        assert(hw.doubleTapCalls == 0 && hw.frameReads == 0);

        // Burst exceeding kMaxDrainFrames yields for kDrainYieldMs instead of stalling 60 s.
        hw.pendingEdges = kMaxDrainFrames + 2;
        assert(m.step(hw, true, true, true) == kDrainYieldMs);
        assert(m.phase == WakePhase::Gesture && hw.gestureReads == 1 + kMaxDrainFrames && !hw.irqArmed);
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(hw.gestureReads == 1 + kMaxDrainFrames + 2 && hw.irqArmed);

        // DoubleTap refused by policy (e.g. sm8750-policy=1 decisions-only) stays in Gesture and re-arms.
        hw.pendingEdges = 1;
        hw.nextGesture = GestureFrame::DoubleTap;
        hw.policyAcceptsWake = false;
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Gesture && hw.doubleTapCalls == 1 && hw.irqArmed);

        // DoubleTap accepted by policy parks cleanly to Asleep via onSleep() so no click leaks.
        hw.pendingEdges = 1;
        hw.nextGesture = GestureFrame::DoubleTap;
        hw.policyAcceptsWake = true;
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Asleep && !m.gestureArmed() && m.asleep());
        assert(hw.doubleTapCalls == 2 && hw.sleepCalls == 1 && !hw.irqArmed);

        // Subsequent Asleep passes (e.g. kIOMessageSystemWillSleep arriving before display turns on) still call onSleep().
        assert(m.step(hw, true, false, true) == kAsleepWaitMs);
        assert(hw.sleepCalls == 2);

        // Display turns on: reloads cascade firmware and returns to Active.
        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active && m.wakes == 1 && m.reloads == 1 && hw.irqArmed);
    }

    // 8. Disarm transitions: cover closed / setting off / system sleep / IRQ loss while in Gesture drops to Asleep
    //    and calls onSleep(); display-on directly from Gesture also reloads cascade firmware.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Gesture);

        // Cover closes or system sleep starts -> wantGesture becomes false -> immediate disarm to Asleep.
        assert(m.step(hw, true, false, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Asleep && hw.sleepCalls == 1 && !hw.irqArmed);

        // Even if wantGesture turns back true while still Asleep, do not arm without a fresh Active wake.
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Asleep && hw.enterGestureCalls == 1);

        // Display on -> reload -> Active, enter Gesture, then lose irqLive while wantGesture is still true -> Asleep.
        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active);
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Gesture && hw.enterGestureCalls == 2);
        assert(m.step(hw, true, true, false) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Asleep && !hw.irqArmed);

        // Display on -> Active -> Gesture -> display on directly from Gesture reloads cascade firmware.
        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Gesture && hw.enterGestureCalls == 3);
        assert(m.step(hw, false, false, true) == kActiveIdleWaitMs);
        assert(m.phase == WakePhase::Active && m.reloads == 3 && m.wakes == 3);
    }

    // 9. Failure and recovery paths: failed enterGesture() falls back to Asleep without retrying;
    //    unloaded firmware (FwCheckOrReload / forceReload) never sends enterGesture();
    //    Recovery frame in Gesture disarms to Asleep with forceReload set.
    {
        FakeTouchHw hw;
        TouchWakeMachine m;
        hw.enterGestureOk = false;
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(m.phase == WakePhase::Asleep && m.gestureArmFailures == 1 && hw.sleepCalls == 1);
        assert(m.step(hw, true, true, true) == kAsleepWaitMs);
        assert(hw.enterGestureCalls == 1 && hw.sleepCalls == 2);

        // Recovery pending in Active -> FwCheckOrReload -> sleep must skip enterGesture().
        FakeTouchHw hw2;
        TouchWakeMachine m2;
        m2.requestRecovery();
        assert(m2.step(hw2, true, true, true) == kAsleepWaitMs);
        assert(m2.phase == WakePhase::Asleep && hw2.enterGestureCalls == 0 && hw2.sleepCalls == 1);

        // Recovery frame while in Gesture drops to Asleep with forceReload = true.
        FakeTouchHw hw3;
        TouchWakeMachine m3;
        assert(m3.step(hw3, true, true, true) == kAsleepWaitMs);
        hw3.pendingEdges = 1;
        hw3.nextGesture = GestureFrame::Recovery;
        assert(m3.step(hw3, true, true, true) == kAsleepWaitMs);
        assert(m3.phase == WakePhase::Asleep && m3.forceReload && hw3.sleepCalls == 1 && !hw3.irqArmed);
    }

    // 10. NVRAM boolean parser for ErhaiTouchDoubleTapWake ("0"/"1", optional NUL).
    {
        bool val = true;
        assert(erhaitouch::parseNvramBool(reinterpret_cast<const uint8_t *>("0"), 1, val) && !val);
        assert(erhaitouch::parseNvramBool(reinterpret_cast<const uint8_t *>("1"), 1, val) && val);
        assert(erhaitouch::parseNvramBool(reinterpret_cast<const uint8_t *>("0"), 2, val) && !val);
        assert(erhaitouch::parseNvramBool(reinterpret_cast<const uint8_t *>("1"), 2, val) && val);
        assert(!erhaitouch::parseNvramBool(nullptr, 1, val));
        assert(!erhaitouch::parseNvramBool(reinterpret_cast<const uint8_t *>(""), 0, val));
        assert(!erhaitouch::parseNvramBool(reinterpret_cast<const uint8_t *>("2"), 1, val));
        assert(!erhaitouch::parseNvramBool(reinterpret_cast<const uint8_t *>("01"), 2, val));
        assert(!erhaitouch::parseNvramBool(reinterpret_cast<const uint8_t *>("true"), 4, val));
    }

    return 0;
}
