// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#if defined(KERNEL) || defined(KERNEL_PRIVATE)
#include <sys/errno.h>
#else
#include <errno.h>
#endif
#include <stdint.h>
#include "Sm8750Cdsp.h"

// SM8750 CDSP idle downscaling, DVFS vote pairing, and IOPM sleep/wake + SSR
// coordination state machine (N3-3).
//
// Hardware & Linux references:
// - Sm8750Cdsp::kProxyRails (cx.lvl, shared mxc.lvl with preserveOnDrop=true, nsp.lvl)
// - Linux drivers/misc/fastrpc.c FASTRPC_IOCTL_CONTROL & qcom_q6v5_pas.c suspend/resume
//
// Invariants:
// - Vote conservation: every non-shared rail boost (nsp.lvl, cx.lvl, interconnect)
//   is paired with a matching release; idle suspend, IOPM sleep, and SSR teardown
//   always leave zero residual votes.
// - Shared rail safety: mxc.lvl (preserveOnDrop=true) is NEVER zeroed on idle,
//   sleep, downscale, or SSR teardown.
// - Sleep vs SSR serialization: IOPM sleep waits for in-flight invokes to drain
//   (SleepQuiescing) and defers cleanly if an SSR is in progress; failed vote
//   teardown enters Quarantined fail-closed.
struct Sm8750CdspPowerPolicy {
    enum State : uint8_t {
        Off,
        Active,
        IdleSuspended,
        SleepQuiescing,
        Suspended,
        SsrInProgress,
        Quarantined,
    };

    // Mirrors FastRpcAbi.h Sm8750FastRpcPerfLevel / Sm8750FastRpcControlReq
    // (verified by static_assert in cdsp_power_policy_host.cpp) without adding
    // a cross-module header dependency from drivers/power to drivers/common/fastrpc.
    enum PerfLevel : uint32_t {
        PerfIdle,
        PerfLow,
        PerfNominal,
        PerfTurbo,
    };
    enum ControlOp : uint32_t {
        OpSetPerf = 1u,
        OpQueryPerf = 2u,
    };

    // Default idle windows derived from CDSP workload burst vs standby trade-off
    // (Linux drivers/misc/fastrpc.c & Sm8750GpuIdle.h hystereses).
    static constexpr uint64_t kDefaultIdleDownscaleMs = 500ull;
    static constexpr uint64_t kDefaultIdleSuspendMs = 2000ull;
    static constexpr uint32_t kMaxTrackedSessions = 16u;

    struct SessionVote {
        bool active = false;
        uint32_t sessionId = 0;
        uint32_t perfLevel = PerfIdle;
    };

    State state = Off;
    bool sleepPendingAfterSsr = false;
    uint32_t heldNspLevel = PerfIdle;
    uint32_t heldCxLevel = PerfIdle;
    uint32_t heldIcLevel = PerfIdle;
    uint32_t activeSessions = 0;
    uint32_t inflightInvokes = 0;
    uint32_t activeVoteCount = 0;
    uint64_t lastActivityMs = 0;
    uint64_t idleDownscaleMs = kDefaultIdleDownscaleMs;
    uint64_t idleSuspendMs = kDefaultIdleSuspendMs;
    SessionVote votes[kMaxTrackedSessions]{};

    static_assert(Sm8750Cdsp::kProxyRails[1].preserveOnDrop,
                  "shared mxc.lvl must never be zeroed by power policy");

    uint32_t maxRequestedLevel() const {
        uint32_t level = PerfIdle;
        for (const auto &v : votes) {
            if (v.active && v.perfLevel > level) level = v.perfLevel;
        }
        return level;
    }

    int findVote(uint32_t sessionId) const {
        if (!sessionId) return -1;
        for (uint32_t i = 0; i < kMaxTrackedSessions; ++i) {
            if (votes[i].active && votes[i].sessionId == sessionId) return int(i);
        }
        return -1;
    }

    void recountVotes() {
        uint32_t n = 0;
        for (const auto &v : votes) {
            if (v.active && v.perfLevel > PerfIdle) ++n;
        }
        activeVoteCount = n;
    }

    template<class VoteOps>
    bool applyTargetLevel(VoteOps &ops, uint32_t targetLevel) {
        // Apply non-shared rails (nsp.lvl, cx.lvl, interconnect) symmetrically.
        // Shared mxc.lvl (preserveOnDrop=true) is never zeroed.
        const uint32_t wantCx = (targetLevel > PerfIdle) ? targetLevel : 0u;
        const uint32_t wantNsp = targetLevel;
        const uint32_t wantIc = (targetLevel >= PerfNominal) ? targetLevel : 0u;

        if (wantCx != heldCxLevel) {
            if (!ops.voteRail("cx.lvl", wantCx)) {
                state = Quarantined;
                return false;
            }
            heldCxLevel = wantCx;
        }
        if (wantNsp != heldNspLevel) {
            if (!ops.voteRail("nsp.lvl", wantNsp)) {
                state = Quarantined;
                return false;
            }
            heldNspLevel = wantNsp;
        }
        if (wantIc != heldIcLevel) {
            if (!ops.voteInterconnect(wantIc)) {
                state = Quarantined;
                return false;
            }
            heldIcLevel = wantIc;
        }
        return true;
    }

    template<class VoteOps>
    bool dropAllNonSharedVotes(VoteOps &ops) {
        return applyTargetLevel(ops, PerfIdle);
    }

    void start(uint64_t nowMs) {
        if (state != Off) return;
        state = Active;
        lastActivityMs = nowMs;
    }

    struct ControlReq {
        uint32_t request;
        uint32_t perfLevel;
        uint32_t latencyUs;
        uint32_t reserved;
    };

    template<class VoteOps, class ControlIn = ControlReq, class ControlOut>
    int handleControl(VoteOps &ops, uint32_t sessionId, const ControlIn &in,
                      uint64_t nowMs, ControlOut &out) {
        out = {};
        if (!sessionId || in.reserved != 0u || in.perfLevel > PerfTurbo) return EINVAL;
        if (in.request == OpQueryPerf) {
            out = {heldNspLevel, activeVoteCount, state == IdleSuspended ? 1u : 0u, 0u};
            return 0;
        }
        if (in.request != OpSetPerf) return EINVAL;
        if (state == Off || state == Quarantined || state == SsrInProgress) return ENODEV;
        if (state == SleepQuiescing || state == Suspended) return EBUSY;

        int idx = findVote(sessionId);
        if (idx < 0) {
            for (uint32_t i = 0; i < kMaxTrackedSessions; ++i) {
                if (!votes[i].active) { idx = int(i); break; }
            }
            if (idx < 0) return ENOMEM;
            votes[idx].active = true;
            votes[idx].sessionId = sessionId;
            ++activeSessions;
        }
        votes[idx].perfLevel = in.perfLevel;
        recountVotes();
        lastActivityMs = nowMs;

        if (state == IdleSuspended && in.perfLevel > PerfIdle) {
            state = Active;
        }
        if (!applyTargetLevel(ops, maxRequestedLevel())) return EIO;
        out = {heldNspLevel, activeVoteCount, state == IdleSuspended ? 1u : 0u, 0u};
        return 0;
    }

    template<class VoteOps>
    int releaseSession(VoteOps &ops, uint32_t sessionId, uint64_t nowMs) {
        const int idx = findVote(sessionId);
        if (idx < 0) return ENOENT;
        votes[idx] = {};
        if (activeSessions) --activeSessions;
        recountVotes();
        lastActivityMs = nowMs;
        if (state == Active || state == SleepQuiescing) {
            if (!applyTargetLevel(ops, maxRequestedLevel())) return EIO;
        }
        return 0;
    }

    template<class VoteOps>
    bool beginInvoke(VoteOps &ops, uint64_t nowMs) {
        if (state != Active && state != IdleSuspended) return false;
        if (state == IdleSuspended) {
            state = Active;
            const uint32_t target = maxRequestedLevel();
            if (!applyTargetLevel(ops, target ? target : uint32_t(PerfLow))) return false;
        }
        ++inflightInvokes;
        lastActivityMs = nowMs;
        return true;
    }

    template<class VoteOps>
    void endInvoke(VoteOps &ops, uint64_t nowMs) {
        if (inflightInvokes) --inflightInvokes;
        lastActivityMs = nowMs;
        if (state == SleepQuiescing && inflightInvokes == 0u) {
            if (dropAllNonSharedVotes(ops)) state = Suspended;
        }
    }

    template<class VoteOps>
    void tickIdle(VoteOps &ops, uint64_t nowMs) {
        if (state != Active || inflightInvokes > 0u || nowMs < lastActivityMs) return;
        const uint64_t idleMs = nowMs - lastActivityMs;
        if (activeSessions == 0u && idleMs >= idleSuspendMs) {
            if (dropAllNonSharedVotes(ops)) state = IdleSuspended;
            return;
        }
        if (idleMs >= idleDownscaleMs) {
            const uint32_t floorLevel = activeSessions ? uint32_t(PerfLow) : uint32_t(PerfIdle);
            if (heldNspLevel > floorLevel) {
                applyTargetLevel(ops, floorLevel);
            }
        }
    }

    // IOPM sleep entry: returns true once safe to ACK sleep (zero residual votes).
    template<class VoteOps>
    bool beginSleep(VoteOps &ops, uint64_t nowMs) {
        if (state == Off || state == Suspended) return true;
        if (state == Quarantined) return false;
        if (state == SsrInProgress) {
            sleepPendingAfterSsr = true;
            return false;
        }
        lastActivityMs = nowMs;
        if (inflightInvokes > 0u) {
            state = SleepQuiescing;
            return false;
        }
        if (!dropAllNonSharedVotes(ops)) return false;
        state = Suspended;
        return true;
    }

    template<class VoteOps>
    bool completeWake(VoteOps &ops, uint64_t nowMs) {
        if (state == Quarantined) return false;
        sleepPendingAfterSsr = false;
        if (state != Suspended) return true;
        lastActivityMs = nowMs;
        if (activeSessions == 0u) {
            state = IdleSuspended;
            return true;
        }
        state = Active;
        return applyTargetLevel(ops, maxRequestedLevel());
    }

    template<class VoteOps>
    bool onSsrStart(VoteOps &ops) {
        if (state == Quarantined) return false;
        if (state == SleepQuiescing || state == Suspended) {
            sleepPendingAfterSsr = true;
        }
        state = SsrInProgress;
        for (auto &v : votes) v = {};
        activeSessions = 0;
        inflightInvokes = 0;
        activeVoteCount = 0;
        return dropAllNonSharedVotes(ops);
    }

    template<class VoteOps>
    bool onSsrComplete(VoteOps &ops, bool rebuilt, uint64_t nowMs) {
        if (state != SsrInProgress) return false;
        if (!rebuilt) {
            state = Quarantined;
            return false;
        }
        lastActivityMs = nowMs;
        if (sleepPendingAfterSsr) {
            sleepPendingAfterSsr = false;
            if (!dropAllNonSharedVotes(ops)) return false;
            state = Suspended;
            return true;
        }
        state = Active;
        return true;
    }

    bool hasZeroResidualVotes() const {
        return heldNspLevel == 0u && heldCxLevel == 0u && heldIcLevel == 0u;
    }
};
