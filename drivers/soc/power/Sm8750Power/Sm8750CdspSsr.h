// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include "Sm8750Cdsp.h"

// CDSP Sub-System Restart (SSR) circuit-breaker and rebuild state machine.
//
// Ordering invariants (N3-1):
// 1. Block first: trip() immediately flips acceptsNewRequests() to false and
//    notifies active FastRPC clients BEFORE any drain or PAS shutdown occurs.
// 2. Drain before shutdown: step() waits until clients acknowledge abort/drain
//    readiness, then shuts down PAS 18 -> PAS 37 (preserving shared mxc.lvl).
// 3. Quarantine on teardown failure: if PAS shutdown or Stage-1 release fails,
//    enter Quarantined permanently rather than unpinning live DMA or rebooting.
// 4. Stale generation invalidation: every successful rebuild strictly increments
//    activeGeneration (edge.generation > faultGeneration); completions tagged
//    with <= faultGeneration are permanently rejected.
// 5. Circuit-breaker fuse: exceeding maxRestarts within windowMs permanently
//    trips the fuse to Quarantined so crashing firmware cannot boot-loop or
//    disturb ADSP.
struct Sm8750CdspSsr {
    enum Phase : uint8_t {
        Idle = 0,
        Online = 1,
        Blocking = 2,
        Draining = 3,
        ShuttingDown = 4,
        Rebuilding = 5,
        Quarantined = 6,
    };

    enum Reason : uint8_t {
        ReasonNone = 0,
        ReasonSmp2pFatal = 1,
        ReasonGlinkBroken = 2,
        ReasonWatchdog = 3,
    };

    static constexpr uint32_t kDefaultMaxRestarts = 3u;
    static constexpr uint64_t kDefaultWindowMs = 60000ull;

    Phase phase = Idle;
    Reason lastReason = ReasonNone;
    bool blocked = true;
    bool fuseTripped = false;
    uint32_t maxRestarts = kDefaultMaxRestarts;
    uint32_t restartsInWindow = 0;
    uint32_t totalRestarts = 0;
    uint64_t windowMs = kDefaultWindowMs;
    uint64_t windowStartMs = 0;
    uint64_t activeGeneration = 0;
    uint64_t faultGeneration = 0;

    void markOnline(uint64_t generation) {
        if (!generation || generation <= faultGeneration || phase == Quarantined) return;
        activeGeneration = generation;
        blocked = false;
        phase = Online;
    }

    bool acceptsNewRequests() const {
        return phase == Online && !blocked;
    }

    bool completionValid(uint64_t generation) const {
        return phase == Online && !blocked &&
               generation == activeGeneration && generation > faultGeneration;
    }

    template<class NotifyBlock>
    bool trip(Reason reason, uint64_t nowMs, NotifyBlock &&notifyBlock) {
        if (phase != Online || reason == ReasonNone) return false;
        // Step 1: Block all new requests before notifying or draining.
        blocked = true;
        lastReason = reason;
        faultGeneration = activeGeneration;
        phase = Blocking;
        notifyBlock(faultGeneration);
        phase = Draining;
        if (!windowStartMs || nowMs < windowStartMs || nowMs - windowStartMs >= windowMs) {
            windowStartMs = nowMs;
            restartsInWindow = 0;
        }
        return true;
    }

    template<class Owner, class ClientMgr>
    bool step(Sm8750Cdsp &edge, Owner &owner, ClientMgr &clients, uint64_t nowMs, bool verified) {
        if (phase == Quarantined || phase == Idle || phase == Online) return false;

        if (phase == Draining) {
            if (!clients.readyForPasShutdown(faultGeneration)) return false;
            phase = ShuttingDown;
        }

        if (phase == ShuttingDown) {
            if (edge.state != Sm8750Cdsp::Fault && edge.state != Sm8750Cdsp::Quarantined) {
                edge.stop(owner, true);
            }
            if (edge.state != Sm8750Cdsp::Fault) {
                phase = Quarantined;
                return false;
            }
            if (!clients.onRemoteStopped(faultGeneration)) {
                phase = Quarantined;
                return false;
            }
            if (nowMs >= windowStartMs && nowMs - windowStartMs >= windowMs) {
                windowStartMs = nowMs;
                restartsInWindow = 0;
            }
            if (restartsInWindow >= maxRestarts) {
                fuseTripped = true;
                phase = Quarantined;
                return false;
            }
            ++restartsInWindow;
            ++totalRestarts;
            phase = Rebuilding;
        }

        if (phase == Rebuilding) {
            if (!verified || !edge.rearmForSsr()) {
                phase = Quarantined;
                return false;
            }
            if (!edge.boot(owner, verified)) {
                phase = Quarantined;
                return false;
            }
            edge.handshake(owner);
            if (edge.state != Sm8750Cdsp::Online || edge.generation <= faultGeneration) {
                phase = Quarantined;
                return false;
            }
            activeGeneration = edge.generation;
            blocked = false;
            phase = Online;
            clients.onRebuilt(activeGeneration);
            return true;
        }

        return false;
    }

    bool isQuarantined() const { return phase == Quarantined; }
    bool isFuseTripped() const { return fuseTripped; }
    uint64_t currentGeneration() const { return activeGeneration; }
    uint64_t lastFaultGeneration() const { return faultGeneration; }
};
