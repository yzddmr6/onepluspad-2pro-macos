// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdint.h>

namespace gopswap {

// IOMobileFramebufferLegacy::swap_wait_gated / IOMobileFramebufferAP::swap_wait options ABI:
// bit 31 requests a non-blocking poll; low mode values 0..4 and SkyLight VBlank/completion flag bits.
constexpr uint32_t kSwapWaitNonBlocking = 1u << 31;
constexpr uint32_t kSwapWaitModeMask = ~kSwapWaitNonBlocking;
constexpr uint32_t kSwapWaitBufferReleased = 0u;
// IOMobileFramebufferLegacy::swap_wait_gated completion modes 1..2 and power-on mode 3.
constexpr uint32_t kSwapWaitCompleted = 1u;
constexpr uint32_t kSwapWaitAllCompleted = 2u;
constexpr uint32_t kSwapWaitPowerOn = 3u;
// IOMobileFramebufferLegacy::swap_wait_gated power-off mode (4) and SkyLight VBlank sync bitflag (1 << 3).
constexpr uint32_t kSwapWaitPowerOff = 4u;
constexpr uint32_t kSwapWaitForVblank = 1u << 3;

// The caller's timeout is in ms and 0 sets no deadline: IOMobileFramebufferLegacy::swap_wait_gated (27.3, 0xfffffe000ac27bb4),
// clock_interval_to_deadline(timeout, kMillisecondScale).
constexpr uint64_t kNsPerMs = 1000000ULL;

constexpr bool isPowerWaitOption(uint32_t options)
{
    const uint32_t mode = options & kSwapWaitModeMask;
    return mode == kSwapWaitPowerOn || mode == kSwapWaitPowerOff;
}

// Wrap-safe 32-bit sequence ordering across IOMobileFramebufferLegacy::swap_start_gated wraparound (UINT32_MAX -> 1).
constexpr bool seqAtLeast(uint32_t a, uint32_t b)
{
    return static_cast<int32_t>(a - b) >= 0;
}

constexpr bool seqAfter(uint32_t a, uint32_t b)
{
    return static_cast<int32_t>(a - b) > 0;
}

// Strict weak ordering for queued swaps: unnumbered internal/dummy swaps (id == 0) stay ahead in arrival order;
// numbered swaps are ordered monotonically by wrap-safe 32-bit swapID.
constexpr bool swapIdBefore(uint32_t a, uint32_t b)
{
    if (a == b)
        return false;
    if (a == 0)
        return true;
    if (b == 0)
        return false;
    return seqAfter(b, a);
}

// Restore monotonic swapID order in IOMobileFramebufferLegacy's BSD TAILQ (kSwapQueueFirst / kSwapQueueLast).
// IOMobileFramebufferLegacy::queue_move_entry_gated uses TAILQ_INSERT_HEAD for priority/cursor swaps, which
// stacks newer swaps in front of older queued swaps, starves desktop frames, reverses cursor updates, and lets
// kLastCompletedSwap jump past still-queued swaps so swap_wait releases IOSurfaces before presentation.
template <typename Node, typename NextRef, typename PrevRef, typename GetId>
bool sortSwapTailq(Node **first, Node ***last, NextRef nextRef, PrevRef prevRef, GetId getId)
{
    Node *head = *first;
    if (!head || !nextRef(head))
        return false;
    bool ordered = true;
    for (Node *cur = head; Node *nxt = nextRef(cur); cur = nxt) {
        if (swapIdBefore(getId(nxt), getId(cur))) {
            ordered = false;
            break;
        }
    }
    if (ordered)
        return false;
    Node *out = nullptr;
    for (Node *cur = head; cur;) {
        Node *const next = nextRef(cur);
        const uint32_t curId = getId(cur);
        Node **pp = &out;
        while (*pp && !swapIdBefore(curId, getId(*pp)))
            pp = &nextRef(*pp);
        nextRef(cur) = *pp;
        *pp = cur;
        cur = next;
    }
    *first = out;
    Node **prevNext = first;
    for (Node *it = out; it; it = nextRef(it)) {
        prevRef(it) = prevNext;
        prevNext = &nextRef(it);
    }
    *last = prevNext;
    return true;
}

enum class WaitVerdict : uint8_t {
    CompleteNow,
    NonBlockingBusy,
    BlockForRetirement,
    DelegatePowerState,
    TimedOut,   // the caller's deadline passed before the swap retired or the VBlank came: kIOReturnTimeout
};

struct WaitDecision {
    WaitVerdict verdict = WaitVerdict::CompleteNow;
    uint64_t waitBudgetNs = 0;   // BlockForRetirement: the caller's timeout; 0 waits without a deadline
    uint64_t vblankCount = 0;
    uint64_t vblankTimestampNs = 0;
};

struct SwapChainTimeline {
    uint32_t submittedSwapID = 0;
    uint32_t completedSwapID = 0;
    uint64_t vblankCount = 0;
    uint64_t lastVblankTimestampNs = 0;
    uint32_t abortedIDs[4]{};
    uint8_t abortedWrite = 0;
    bool hasSubmitted = false;
    bool hasCompleted = false;

    constexpr void reset()
    {
        *this = SwapChainTimeline{};
    }

    constexpr bool isAborted(uint32_t swapID) const
    {
        if (!swapID)
            return false;
        for (uint32_t id : abortedIDs) {
            if (id == swapID)
                return true;
        }
        return false;
    }

    constexpr void noteSubmit(uint32_t swapID)
    {
        if (!swapID)
            return;
        for (uint32_t &id : abortedIDs) {
            if (id == swapID)
                id = 0;
        }
        if (!hasSubmitted || seqAfter(swapID, submittedSwapID)) {
            submittedSwapID = swapID;
            hasSubmitted = true;
        }
    }

    constexpr void rollbackSubmit(uint32_t failedSwapID, uint32_t prevSubmitted, bool prevHadSubmitted)
    {
        if (failedSwapID && hasSubmitted && submittedSwapID == failedSwapID) {
            submittedSwapID = prevSubmitted;
            hasSubmitted = prevHadSubmitted;
        }
    }

    constexpr void syncCompleted(uint32_t familyLastCompleted)
    {
        if (!familyLastCompleted)
            return;
        if (!hasCompleted || seqAfter(familyLastCompleted, completedSwapID)) {
            completedSwapID = familyLastCompleted;
            hasCompleted = true;
        }
        if (!hasSubmitted || seqAfter(completedSwapID, submittedSwapID)) {
            submittedSwapID = completedSwapID;
            hasSubmitted = true;
        }
        for (uint32_t &id : abortedIDs) {
            if (id && seqAtLeast(completedSwapID, id))
                id = 0;
        }
    }

    constexpr void reconcileIdleQueue()
    {
        if (hasSubmitted && (!hasCompleted || seqAfter(submittedSwapID, completedSwapID))) {
            completedSwapID = submittedSwapID;
            hasCompleted = true;
        }
        for (uint32_t &id : abortedIDs)
            id = 0;
    }

    // Reconcile swap_cancel / swap_cancel_all / abort_swap_gated removals from kSwapQueueFirst or kFenceQueueFirst,
    // which do not invoke swap_complete_gated or advance kLastCompletedSwap.
    constexpr void onAbortSwap(uint32_t abortedID, bool queueStillActive)
    {
        if (!queueStillActive) {
            if (hasSubmitted)
                reconcileIdleQueue();
            else if (abortedID)
                syncCompleted(abortedID);
            return;
        }
        if (!abortedID)
            return;
        const uint32_t nextAfterCompleted =
            hasCompleted ? (completedSwapID == UINT32_MAX ? 1u : completedSwapID + 1u) : 0u;
        if (hasCompleted && abortedID == nextAfterCompleted) {
            syncCompleted(abortedID);
            return;
        }
        if (hasSubmitted && abortedID == submittedSwapID) {
            if (!hasCompleted) {
                submittedSwapID = 0;
                hasSubmitted = false;
            } else if (seqAfter(submittedSwapID, completedSwapID)) {
                submittedSwapID = (submittedSwapID == 1u) ? UINT32_MAX : (submittedSwapID - 1u);
            }
            return;
        }
        abortedIDs[abortedWrite++ & 3u] = abortedID;
    }

    constexpr void noteComplete(uint32_t swapID, uint64_t latchTimestampNs = 0)
    {
        if (latchTimestampNs > lastVblankTimestampNs)
            lastVblankTimestampNs = latchTimestampNs;
        syncCompleted(swapID);
    }

    constexpr void noteVblank(uint64_t hwSeq, uint64_t edgeTimestampNs)
    {
        if (hwSeq > vblankCount)
            vblankCount = hwSeq;
        else
            ++vblankCount;
        if (edgeTimestampNs > lastVblankTimestampNs)
            lastVblankTimestampNs = edgeTimestampNs;
    }

    static constexpr uint64_t computeWaitBudgetNs(uint32_t timeoutMs) { return uint64_t(timeoutMs) * kNsPerMs; }

    constexpr WaitDecision evaluate(uint32_t targetSwapID, uint32_t options, uint32_t timeoutMs,
                                    uint64_t entryVblankCount, bool queueActive, bool deadlinePassed = false) const
    {
        WaitDecision out = decide(targetSwapID, options, timeoutMs, entryVblankCount, queueActive);
        if (out.verdict == WaitVerdict::BlockForRetirement && deadlinePassed)
            out.verdict = WaitVerdict::TimedOut;
        return out;
    }

private:
    constexpr WaitDecision decide(uint32_t targetSwapID, uint32_t options, uint32_t timeoutMs,
                                  uint64_t entryVblankCount, bool queueActive) const
    {
        WaitDecision out{};
        out.vblankCount = vblankCount;
        out.vblankTimestampNs = lastVblankTimestampNs;

        if (isPowerWaitOption(options)) {
            out.verdict = WaitVerdict::DelegatePowerState;
            return out;
        }

        const bool nonBlocking = (options & kSwapWaitNonBlocking) != 0;
        const uint32_t mode = options & kSwapWaitModeMask;

        if (targetSwapID != 0) {
            // Any retired or aborted swapID succeeds at once across all SkyLight option modes and flag bits.
            if ((hasCompleted && seqAtLeast(completedSwapID, targetSwapID)) || isAborted(targetSwapID)) {
                out.verdict = WaitVerdict::CompleteNow;
                return out;
            }
            const bool inFlight = queueActive && (!hasSubmitted || seqAtLeast(submittedSwapID, targetSwapID));
            if (inFlight) {
                if (nonBlocking) {
                    out.verdict = WaitVerdict::NonBlockingBusy;
                    return out;
                }
                out.verdict = WaitVerdict::BlockForRetirement;
                out.waitBudgetNs = computeWaitBudgetNs(timeoutMs);
                return out;
            }
            out.verdict = WaitVerdict::CompleteNow;
            return out;
        }

        const bool pipelineIdle = !queueActive;
        if (mode == kSwapWaitAllCompleted) {
            if (pipelineIdle) {
                out.verdict = WaitVerdict::CompleteNow;
                return out;
            }
            if (nonBlocking) {
                out.verdict = WaitVerdict::NonBlockingBusy;
                return out;
            }
            out.verdict = WaitVerdict::BlockForRetirement;
            out.waitBudgetNs = computeWaitBudgetNs(timeoutMs);
            return out;
        }

        if (mode > kSwapWaitPowerOff) {
            if (nonBlocking) {
                out.verdict = pipelineIdle ? WaitVerdict::CompleteNow : WaitVerdict::NonBlockingBusy;
                return out;
            }
            if (vblankCount > entryVblankCount) {
                out.verdict = WaitVerdict::CompleteNow;
                return out;
            }
            out.verdict = WaitVerdict::BlockForRetirement;
            out.waitBudgetNs = computeWaitBudgetNs(timeoutMs);
            return out;
        }

        out.verdict = WaitVerdict::CompleteNow;
        return out;
    }
};

}  // namespace gopswap
