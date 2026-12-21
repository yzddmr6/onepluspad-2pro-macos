// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure display/system sleep-wake and TLMM falling-edge latched state machine for the
// RAM-only Novatek NT36536 dual-chip cascade TDDI touch controller (master + slave over
// SPI4, GPIO162 IRQ_TYPE_EDGE_FALLING with bias-disable).
// Hardware reference: arch/arm64/boot/dts/qcom/sm8750-erhai.dts and
// drivers/input/touchscreen/nt36536/nt36536.c
// (linux-sm8750 658c139dd9f3f51acd019545febb65f7a7956be2).
// Note: GPIO162 rests LOW between falling-edge pulses when idle (bias-disable). Never
// poll GPIO_IN_OUT level; rely exclusively on TLMM INTR_RAW_STATUS_EN (kCfgRawStatus)
// edge latching into INTR_STATUS (ops.irqLatched()).
#pragma once
#include <stdint.h>

namespace erhaitouch {

enum class WakePhase : uint8_t {
    Active,
    Asleep,
    Wake,
    FwCheckOrReload,
};

// Linux drivers/input/touchscreen/nt36536/nt36536.h RST_COMPLETE_STATE (0xA0..0xAF).
static constexpr uint8_t kResetStateInit = 0xa0;
static constexpr uint8_t kResetStateMax = 0xaf;
// Linux drivers/input/touchscreen/nt36536/nt36536.c nvt_fw_recovery (six 0x77 bytes).
static constexpr uint8_t kRecoveryByte = 0x77;
static constexpr unsigned kRecoveryBytes = 6;
static constexpr unsigned kMaxDrainFrames = 8;

// Linux drivers/input/touchscreen/nt36536/nt36536.h NVT_TOUCH_ESD_CHECK_PERIOD (1500 ms).
static constexpr uint32_t kAwakeCheckMs = 1500;
// Bounded idle wait in healthy Active state when GPIO162 IRQ is live (Sm8750Irq.h wakeLogMs 60 s).
static constexpr uint32_t kActiveIdleWaitMs = 60000;
// Sm8750Irq.h wakeLogMs 60 s idle window; zero SPI or GPIO polling while display is asleep.
static constexpr uint32_t kAsleepWaitMs = 60000;
// Sm8750Irq.h waitFor 20 ms fallback poll when the TLMM summary SPI is unavailable.
static constexpr uint32_t kFallbackPollMs = 20;
// Linux drivers/input/touchscreen/nt36536/nt36536.c 2 ms frame yield when latched burst exceeds 8 frames.
static constexpr uint32_t kDrainYieldMs = 2;

constexpr bool isRecoveryFrame(const uint8_t *bytes, unsigned len)
{
    if (!bytes || len < kRecoveryBytes) return false;
    for (unsigned i = 0; i < kRecoveryBytes; ++i)
        if (bytes[i] != kRecoveryByte) return false;
    return true;
}

// Verifies NT36536 boot signature: EVENT_MAP_RESET_COMPLETE (0x130960) in 0xA0..0xAF,
// EVENT_MAP_FWINFO (0x130978) complement fwVer + fwVerBar == 0xFF (and matching the
// loaded image version when known), and optional report header free of 0x77 recovery bytes.
constexpr bool bootSignatureOk(uint8_t resetState, uint8_t fwVer, uint8_t fwVerBar,
                               const uint8_t *head6 = nullptr, uint8_t expectedFwVer = 0)
{
    if (resetState < kResetStateInit || resetState > kResetStateMax) return false;
    if (!fwVer || fwVer == 0xffu || unsigned(fwVer) + unsigned(fwVerBar) != 255u) return false;
    if (expectedFwVer && fwVer != expectedFwVer) return false;
    if (head6 && isRecoveryFrame(head6, kRecoveryBytes)) return false;
    return true;
}

struct TouchWakeMachine {
    WakePhase phase = WakePhase::Active;
    bool forceReload = false;
    uint8_t expectedFwVer = 0;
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

        if (phase == WakePhase::Asleep) {
            phase = WakePhase::Wake;
            // Match Linux drivers/input/touchscreen/nt36536/nt36536.c nvt_ts_resume: L12B stays up across
            // display sleep so passive SRAM bytes remain stale at T=0 ms while Sm8750Dpu runs DCS 0x11
            // Sleep-Out (~135 ms); always wait the 500 ms TDDI settle and reload cascade SRAM on wake.
            forceReload = true;
            ++wakes;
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
                if (ops.reloadFirmware()) {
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

}  // namespace erhaitouch
