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

// With a target ID even a VBlank flag waits for that swap's retirement, not an edge.
constexpr bool isVblankMode(uint32_t targetSwapID, uint32_t options)
{
    return !targetSwapID && (options & kSwapWaitModeMask) > kSwapWaitPowerOff;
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

// A swap is complete once the family completed, dropped or aborted that swap itself. Completions come out of submission order (the
// family puts priority swaps at the head of its queue, and a swap with no render fence passes one that waits for its renderer), so no
// single "last completed" number can stand for the swaps before it.
struct SwapChainTimeline {
    static constexpr unsigned kOutstanding = 64;   // the family keeps far fewer swaps queued and in flight
    uint32_t submittedSwapID = 0;
    uint32_t outstanding[kOutstanding]{};   // submitted and not finished; 0: a free entry
    unsigned outstandingCount = 0;
    uint64_t evicted = 0;      // outstanding swaps forgotten to make room
    uint64_t reconciled = 0;   // outstanding swaps an idle pipeline finished without their own completion
    uint64_t vblankCount = 0;
    uint64_t lastVblankTimestampNs = 0;
    uint32_t shownSwapID = 0;      // the swap whose frame the display reads
    uint32_t forgottenSwapID = 0;  // the last one submitted when the client forgot its buffers' swaps
    uint32_t vblankWaiters = 0;
    bool hasSubmitted = false;
    bool forgotten = false;        // none of the frames submitted since is on screen yet

    constexpr void reset()
    {
        *this = SwapChainTimeline{};
    }

    constexpr bool isOutstanding(uint32_t swapID) const
    {
        if (!swapID)
            return false;
        for (uint32_t id : outstanding) {
            if (id == swapID)
                return true;
        }
        return false;
    }

    constexpr void noteSubmit(uint32_t swapID)
    {
        if (!swapID)
            return;
        if (!hasSubmitted || seqAfter(swapID, submittedSwapID)) {
            submittedSwapID = swapID;
            hasSubmitted = true;
        }
        if (isOutstanding(swapID))
            return;
        if (outstandingCount == kOutstanding) {
            unsigned oldest = 0;
            for (unsigned i = 1; i < kOutstanding; ++i) {
                if (seqAfter(outstanding[oldest], outstanding[i]))
                    oldest = i;
            }
            outstanding[oldest] = 0;
            --outstandingCount;
            ++evicted;
        }
        for (uint32_t &id : outstanding) {
            if (!id) {
                id = swapID;
                ++outstandingCount;
                return;
            }
        }
    }

    constexpr void rollbackSubmit(uint32_t failedSwapID, uint32_t prevSubmitted, bool prevHadSubmitted)
    {
        noteFinished(failedSwapID);
        if (failedSwapID && hasSubmitted && submittedSwapID == failedSwapID) {
            submittedSwapID = prevSubmitted;
            hasSubmitted = prevHadSubmitted;
        }
    }

    constexpr void noteFinished(uint32_t swapID, uint64_t latchTimestampNs = 0)
    {
        if (latchTimestampNs > lastVblankTimestampNs)
            lastVblankTimestampNs = latchTimestampNs;
        if (!swapID)
            return;
        for (uint32_t &id : outstanding) {
            if (id == swapID) {
                id = 0;
                --outstandingCount;
                return;
            }
        }
    }

    constexpr void noteShown(uint32_t swapID)
    {
        shownSwapID = swapID;
        if (forgotten && (!forgottenSwapID || seqAfter(swapID, forgottenSwapID)))
            forgotten = false;
    }

    // WindowServer, before a mode change: it waits for every swap, then clears its buffers' swap IDs (QuartzCore 27.3
    // CA::WindowServer::IOMFBDisplay::idle) and draws into any of them unasked, the one on screen too.
    constexpr void noteWaitForAll(uint32_t swapID, uint32_t options)
    {
        if (swapID || options != kSwapWaitAllCompleted)
            return;
        forgotten = true;
        forgottenSwapID = hasSubmitted ? submittedSwapID : 0;
    }

    // The submission returns only once the swap is on screen: until then the client's next frame could land in the one that is.
    constexpr bool holds(uint32_t swapID, bool frame) const { return forgotten && swapID && frame; }

    // Nothing queued, in flight or being submitted: whatever is still outstanding finished unseen.
    constexpr void reconcileIdleQueue()
    {
        reconciled += outstandingCount;
        for (uint32_t &id : outstanding)
            id = 0;
        outstandingCount = 0;
    }

    constexpr bool retired(uint32_t swapID) const
    {
        return hasSubmitted && seqAtLeast(submittedSwapID, swapID) && !isOutstanding(swapID);
    }

    // Changes hold the wait lock. The work loop reads demand without taking it. One edge serves
    // all current clients, even if they do not get scheduled before the next one registers.
    bool requestVblank()
    {
        return __atomic_fetch_add(&vblankWaiters, 1u, __ATOMIC_RELEASE) == 0;
    }

    bool needsVblank() const { return __atomic_load_n(&vblankWaiters, __ATOMIC_ACQUIRE) != 0; }

    void endVblankWait(uint64_t entry)
    {
        if (entry == vblankCount)
            __atomic_fetch_sub(&vblankWaiters, 1u, __ATOMIC_RELEASE);
    }

    void noteVblank(uint64_t hwSeq, uint64_t edgeTimestampNs)
    {
        __atomic_store_n(&vblankWaiters, 0u, __ATOMIC_RELEASE);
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
            // A finished swapID succeeds at once across all SkyLight option modes and flag bits, but the buffer on screen is not
            // released before another one replaces it (swap_wait_gated: mode 0 of the swap completed last goes on waiting).
            const bool onScreen = mode == kSwapWaitBufferReleased && targetSwapID == shownSwapID;
            if (retired(targetSwapID) && !onScreen) {
                out.verdict = WaitVerdict::CompleteNow;
                return out;
            }
            const bool inFlight = onScreen || isOutstanding(targetSwapID) ||
                                  (queueActive && (!hasSubmitted || seqAtLeast(submittedSwapID, targetSwapID)));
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

        const bool pipelineIdle = !queueActive && !outstandingCount;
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

        if (isVblankMode(targetSwapID, options)) {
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
