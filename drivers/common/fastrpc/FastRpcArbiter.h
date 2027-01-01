// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#if defined(KERNEL) || defined(KERNEL_PRIVATE)
#include <sys/errno.h>
#else
#include <errno.h>
#endif
#include <stdint.h>
#include "../smmu/Sm8750Dsp/CdspStage1.h"

namespace fastrpc {

// SM8750 Hexagon v79 compute domain constants (sm8750.dtsi compute-cb@1..8,12..14
// and Linux drivers/misc/fastrpc.c VTCM reservation semantics).
static constexpr uint32_t kSm8750VtcmBytes = 8u * 1024u * 1024u;
static constexpr uint32_t kVtcmGranuleBytes = 4096u;
static constexpr uint32_t kMaxArbiterSessions = 16u;
static constexpr uint32_t kMaxStarveSkips = 6u;

// Exclusive compute-CB allocator + bounded VTCM & anti-starvation scheduler.
//
// Invariants:
// - Cross-domain isolation: each active session owns a unique, non-ambiguous
//   SMMU compute-cb from cdsp::streams (never sharing a CB or IOVA window).
// - Bounded VTCM: sum(reservedBytes) <= totalVtcmBytes at all times; any
//   over-allocation deterministically fails with ENOSPC.
// - Zero-leak reclamation: clientDied() and onSsrFault(faultGen) deterministically
//   reclaim both CB ownership and reserved VTCM.
// - Anti-starvation fairness: weighted virtual-runtime scheduling with a hard
//   skip ceiling guarantees every runnable session makes bounded progress.
class MultiSessionArbiter {
    struct CbSlot {
        uint32_t cb = 0;
        bool inUse = false;
        uint32_t ownerSession = 0;
        uint64_t ownerGen = 0;
    };

    struct SessionSlot {
        bool active = false;
        uint32_t sessionId = 0;
        uint64_t generation = 0;
        uint32_t cb = 0;
        uint32_t vtcmBytes = 0;
        uint32_t weight = 1;
        bool runnable = false;
        uint64_t vruntime = 0;
        uint32_t skips = 0;
        uint32_t maxSkipsSeen = 0;
        uint64_t dispatches = 0;
    };

    CbSlot cbs[kMaxArbiterSessions]{};
    uint32_t cbCount = 0;
    SessionSlot sessions[kMaxArbiterSessions]{};
    uint32_t totalVtcm = kSm8750VtcmBytes;
    uint32_t usedVtcm = 0;
    uint64_t minVruntime = 0;

    static uint32_t alignUp(uint32_t bytes) {
        if (!bytes || bytes > UINT32_MAX - (kVtcmGranuleBytes - 1u)) return 0u;
        return (bytes + kVtcmGranuleBytes - 1u) & ~(kVtcmGranuleBytes - 1u);
    }

    int findSession(uint32_t sessionId) const {
        if (!sessionId) return -1;
        for (uint32_t i = 0; i < kMaxArbiterSessions; ++i) {
            if (sessions[i].active && sessions[i].sessionId == sessionId) return int(i);
        }
        return -1;
    }

    int findCbIndex(uint32_t cb) const {
        for (uint32_t i = 0; i < cbCount; ++i) {
            if (cbs[i].cb == cb) return int(i);
        }
        return -1;
    }

    void releaseSlot(uint32_t idx) {
        SessionSlot &s = sessions[idx];
        if (!s.active) return;
        const int cbIdx = findCbIndex(s.cb);
        if (cbIdx >= 0 && cbs[cbIdx].ownerSession == s.sessionId) {
            cbs[cbIdx].inUse = false;
            cbs[cbIdx].ownerSession = 0;
            cbs[cbIdx].ownerGen = 0;
        }
        if (usedVtcm >= s.vtcmBytes) usedVtcm -= s.vtcmBytes;
        else usedVtcm = 0;
        s = {};
    }

public:
    explicit MultiSessionArbiter(uint32_t vtcmCapacityBytes = kSm8750VtcmBytes)
        : totalVtcm(vtcmCapacityBytes) {
        // Discover unique, non-ambiguous selectable CBs from board.toml streams.
        for (const auto &st : cdsp::streams) {
            if (!cdsp::selectable(st.context)) continue;
            if (findCbIndex(st.context) >= 0) continue;
            if (cbCount >= kMaxArbiterSessions) break;
            cbs[cbCount++].cb = st.context;
        }
    }

    MultiSessionArbiter(const MultiSessionArbiter &) = delete;
    MultiSessionArbiter &operator=(const MultiSessionArbiter &) = delete;

    uint32_t selectableCbCount() const { return cbCount; }
    uint32_t vtcmTotalBytes() const { return totalVtcm; }
    uint32_t vtcmUsedBytes() const { return usedVtcm; }
    uint32_t vtcmFreeBytes() const { return totalVtcm - usedVtcm; }

    // Allocate an exclusive compute-cb for sessionId at generation.
    // If preferredCb != 0, attempts that exact CB (failing if ambiguous or busy).
    int allocateSession(uint32_t sessionId, uint64_t generation, uint32_t preferredCb,
                        uint32_t weight, uint32_t &outCb) {
        if (!sessionId || !generation || weight == 0u || weight > 8u) return EINVAL;
        if (findSession(sessionId) >= 0) return EEXIST;

        int sessIdx = -1;
        for (uint32_t i = 0; i < kMaxArbiterSessions; ++i) {
            if (!sessions[i].active) { sessIdx = int(i); break; }
        }
        if (sessIdx < 0) return ENOSPC;

        int cbIdx = -1;
        if (preferredCb != 0u) {
            if (!cdsp::selectable(preferredCb)) return EINVAL;
            cbIdx = findCbIndex(preferredCb);
            if (cbIdx < 0) return EINVAL;
            if (cbs[cbIdx].inUse) return EBUSY;
        } else {
            for (uint32_t i = 0; i < cbCount; ++i) {
                if (!cbs[i].inUse) { cbIdx = int(i); break; }
            }
            if (cbIdx < 0) return ENOSPC;
        }

        cbs[cbIdx].inUse = true;
        cbs[cbIdx].ownerSession = sessionId;
        cbs[cbIdx].ownerGen = generation;

        SessionSlot &s = sessions[sessIdx];
        s.active = true;
        s.sessionId = sessionId;
        s.generation = generation;
        s.cb = cbs[cbIdx].cb;
        s.vtcmBytes = 0;
        s.weight = weight;
        s.runnable = false;
        s.vruntime = minVruntime;
        s.skips = 0;
        s.maxSkipsSeen = 0;
        s.dispatches = 0;

        outCb = s.cb;
        return 0;
    }

    bool verifyOwnership(uint32_t sessionId, uint32_t cb, uint64_t generation) const {
        const int idx = findSession(sessionId);
        if (idx < 0) return false;
        const SessionSlot &s = sessions[idx];
        return s.cb == cb && s.generation == generation;
    }

    int reserveVtcm(uint32_t sessionId, uint32_t bytes) {
        const int idx = findSession(sessionId);
        if (idx < 0) return ENOENT;
        const uint32_t aligned = alignUp(bytes);
        if (!aligned || aligned > totalVtcm) return (bytes == 0u) ? EINVAL : ENOSPC;
        if (aligned > totalVtcm - usedVtcm) return ENOSPC;
        sessions[idx].vtcmBytes += aligned;
        usedVtcm += aligned;
        return 0;
    }

    int releaseVtcm(uint32_t sessionId, uint32_t bytes) {
        const int idx = findSession(sessionId);
        if (idx < 0) return ENOENT;
        const uint32_t aligned = alignUp(bytes);
        if (!aligned || aligned > sessions[idx].vtcmBytes) return EINVAL;
        sessions[idx].vtcmBytes -= aligned;
        usedVtcm -= aligned;
        return 0;
    }

    int setRunnable(uint32_t sessionId, bool isRunnable) {
        const int idx = findSession(sessionId);
        if (idx < 0) return ENOENT;
        sessions[idx].runnable = isRunnable;
        if (!isRunnable) sessions[idx].skips = 0;
        return 0;
    }

    // Weighted fair dispatch with hard anti-starvation skip ceiling.
    bool pickNext(uint32_t &outSessionId, uint32_t &outCb) {
        int chosen = -1;
        // 1. Starvation guard: any runnable session at or above kMaxStarveSkips wins immediately.
        for (uint32_t i = 0; i < kMaxArbiterSessions; ++i) {
            const SessionSlot &s = sessions[i];
            if (!s.active || !s.runnable) continue;
            if (s.skips >= kMaxStarveSkips) {
                if (chosen < 0 || s.skips > sessions[chosen].skips ||
                    (s.skips == sessions[chosen].skips && s.vruntime < sessions[chosen].vruntime)) {
                    chosen = int(i);
                }
            }
        }
        // 2. Otherwise pick runnable session with lowest weighted virtual runtime.
        if (chosen < 0) {
            for (uint32_t i = 0; i < kMaxArbiterSessions; ++i) {
                const SessionSlot &s = sessions[i];
                if (!s.active || !s.runnable) continue;
                if (chosen < 0 || s.vruntime < sessions[chosen].vruntime) {
                    chosen = int(i);
                }
            }
        }
        if (chosen < 0) return false;

        // Advance vruntime inversely proportional to weight (scaled by 24 = LCM(1,2,3,4,6,8)).
        constexpr uint64_t kWeightQuantum = 24u;
        SessionSlot &winner = sessions[chosen];
        winner.vruntime += kWeightQuantum / winner.weight;
        winner.skips = 0;
        ++winner.dispatches;

        uint64_t newMin = UINT64_MAX;
        for (uint32_t i = 0; i < kMaxArbiterSessions; ++i) {
            SessionSlot &s = sessions[i];
            if (!s.active || !s.runnable) continue;
            if (int(i) != chosen) {
                ++s.skips;
                if (s.skips > s.maxSkipsSeen) s.maxSkipsSeen = s.skips;
            }
            if (s.vruntime < newMin) newMin = s.vruntime;
        }
        if (newMin != UINT64_MAX) minVruntime = newMin;

        outSessionId = winner.sessionId;
        outCb = winner.cb;
        return true;
    }

    int releaseSession(uint32_t sessionId) {
        const int idx = findSession(sessionId);
        if (idx < 0) return ENOENT;
        releaseSlot(uint32_t(idx));
        return 0;
    }

    // Reclaim all sessions & VTCM bound to faultGen or older during CDSP SSR.
    uint32_t reclaimOnSsr(uint64_t faultGen) {
        uint32_t reclaimed = 0;
        for (uint32_t i = 0; i < kMaxArbiterSessions; ++i) {
            if (sessions[i].active && sessions[i].generation <= faultGen) {
                releaseSlot(i);
                ++reclaimed;
            }
        }
        return reclaimed;
    }

    uint32_t activeSessionCount() const {
        uint32_t n = 0;
        for (const auto &s : sessions) if (s.active) ++n;
        return n;
    }

    uint32_t sessionVtcmBytes(uint32_t sessionId) const {
        const int idx = findSession(sessionId);
        return (idx >= 0) ? sessions[idx].vtcmBytes : 0u;
    }

    uint64_t sessionDispatches(uint32_t sessionId) const {
        const int idx = findSession(sessionId);
        return (idx >= 0) ? sessions[idx].dispatches : 0u;
    }

    uint32_t sessionMaxSkips(uint32_t sessionId) const {
        const int idx = findSession(sessionId);
        return (idx >= 0) ? sessions[idx].maxSkipsSeen : 0u;
    }
};

} // namespace fastrpc
