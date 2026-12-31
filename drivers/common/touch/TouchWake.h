// SPDX-License-Identifier: BSD-2-Clause-Patent
// When a touch controller sleeps, is set up again and is read: the state machine behind a touch driver's thread, without hardware.
// ops.irqLatched() says whether a frame waits. With an edge interrupt that is the TLMM's latched status and never the pin's level: a
// line without a pull may rest low between pulses.
#pragma once
#include <stdint.h>

namespace sm8750touch {

enum class WakePhase : uint8_t {
    Active,
    Asleep,
    Wake,
    FwCheckOrReload,
};

// Sleep can supersede a wake during the panel settle, before any controller reset.
enum class ReloadResult : uint8_t { Ready, Deferred, Failed };

static constexpr unsigned kMaxDrainFrames = 8;

// Linux drivers/input/touchscreen/nt36536/nt36536.h NVT_TOUCH_ESD_CHECK_PERIOD (1500 ms).
static constexpr uint32_t kAwakeCheckMs = 1500;
// Bounded idle wait in healthy Active state when the interrupt is live (Sm8750Irq.h kWakeLogMs 60 s).
static constexpr uint32_t kActiveIdleWaitMs = 60000;
// Sm8750Irq.h kWakeLogMs 60 s idle window. An IRQ may wake the worker sooner.
static constexpr uint32_t kAsleepWaitMs = 60000;
// Sm8750Irq.h waitFor 20 ms fallback poll when the TLMM summary SPI is unavailable.
static constexpr uint32_t kFallbackPollMs = 20;
// Linux drivers/input/touchscreen/nt36536/nt36536.c 2 ms frame yield when latched burst exceeds 8 frames.
static constexpr uint32_t kDrainYieldMs = 2;

struct TouchWakeMachine {
    WakePhase phase = WakePhase::Active;
    bool forceReload = false;
    uint32_t sleeps = 0;
    uint32_t wakes = 0;
    uint32_t aliveChecks = 0;
    uint32_t aliveSkips = 0;
    uint32_t reloads = 0;
    uint32_t reloadFailures = 0;
    uint32_t drainedFrames = 0;

    constexpr bool asleep() const { return phase == WakePhase::Asleep; }
    constexpr bool reloading() const
    {
        return phase == WakePhase::Wake || phase == WakePhase::FwCheckOrReload || forceReload;
    }

    void requestRecovery()
    {
        forceReload = true;
        if (phase == WakePhase::Active)
            phase = WakePhase::FwCheckOrReload;
    }

    // Advances the wake/active state machine by one bounded pass and returns the
    // deadline duration (ms) for assert_wait_deadline_with_leeway.
    template <class Ops>
    uint32_t step(Ops &ops, bool wantSleep, bool irqLive)
    {
        if (wantSleep) {
            if (phase != WakePhase::Asleep) {
                phase = WakePhase::Asleep;
                ++sleeps;
            }
            ops.onSleep();
            return kAsleepWaitMs;
        }

        const bool waking = phase == WakePhase::Asleep;
        if (waking) {
            phase = WakePhase::Wake;
            // A controller's memory can still answer from before the sleep while the panel starts, so what it says now proves nothing:
            // always set it up again (as Linux drivers/input/touchscreen/nt36536/nt36536.c nvt_ts_resume).
            forceReload = true;
        }

        if (phase == WakePhase::Wake) {
            ops.maskAndClearIrq();
            phase = WakePhase::FwCheckOrReload;
        }

        if (phase == WakePhase::FwCheckOrReload) {
            bool ready = false;
            if (!forceReload) {
                ++aliveChecks;
                if (ops.checkFirmwareAlive()) {
                    ++aliveSkips;
                    ready = true;
                }
            }
            if (!ready) {
                const ReloadResult result = ops.reloadFirmware();
                if (result == ReloadResult::Deferred) {
                    phase = WakePhase::Asleep;
                    forceReload = true;
                    ops.onSleep();
                    return kAsleepWaitMs;
                }
                if (waking) ++wakes;
                if (result == ReloadResult::Ready) {
                    ++reloads;
                    forceReload = false;
                    ready = true;
                } else {
                    ++reloadFailures;
                    forceReload = true;
                    return kAwakeCheckMs;
                }
            }
            phase = WakePhase::Active;
        }

        ops.syncPen();
        unsigned serviced = 0;
        while (serviced < kMaxDrainFrames && ops.irqLatched()) {
            ops.maskAndClearIrq();
            ++serviced;
            ++drainedFrames;
            if (!ops.readFrame()) {
                forceReload = true;
                phase = WakePhase::FwCheckOrReload;
                return kDrainYieldMs;
            }
        }
        if (ops.irqLatched()) return kDrainYieldMs;
        ops.armIrq();
        return !irqLive ? kFallbackPollMs : kActiveIdleWaitMs;
    }
};

}  // namespace sm8750touch
