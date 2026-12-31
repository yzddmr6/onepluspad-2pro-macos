// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#if defined(KERNEL) || defined(KERNEL_PRIVATE)
#include <sys/errno.h>
#else
#include <errno.h>
#endif
#include <stdint.h>
#include "FastRpcAbi.h"

namespace fastrpc {

// Host-testable asynchronous completion queue (dspqueue) for FastRPC.
//
// Invariants:
// - Backpressure: submit() reserves both an inflight slot AND a guaranteed
//   completion-ring slot (activeCount + readyCount < CompletionCap), so no
//   accepted job can ever be silently dropped on timeout or disconnect.
// - Exact-once completion: every accepted ticket transitions Active -> Finished
//   at most once. Duplicate wire replies, late replies after timeout/cancel,
//   repeated disconnect() calls, or stale-generation completions never emit a
//   second Sm8750FastRpcAsyncEvent.
template<unsigned MaxInflight, unsigned CompletionCap>
class DspQueue {
    static_assert(MaxInflight > 0 && MaxInflight <= 128, "invalid inflight capacity");
    static_assert(CompletionCap >= MaxInflight && CompletionCap <= 256,
                  "completion ring must hold at least all in-flight jobs");

    struct Job {
        bool active = false;
        uint64_t ticket = 0;
        uint64_t jobId = 0;
        uint64_t wireCtx = 0;
        uint64_t submitUs = 0;
        uint64_t deadlineUs = 0;
    };

    Job inflight[MaxInflight]{};
    Sm8750FastRpcAsyncEvent ring[CompletionCap]{};
    uint32_t ringHead = 0;
    uint32_t ringCount = 0;
    uint32_t activeCount = 0;
    uint64_t epoch = 0;
    uint64_t nextTicket = 1;
    uint64_t submittedTotal = 0;
    uint64_t completedTotal = 0;
    bool disconnected = true;

    void pushCompletion(const Job &job, int32_t dspRet, uint32_t status, uint64_t nowUs) {
        if (ringCount >= CompletionCap) return;
        const uint32_t tail = (ringHead + ringCount) % CompletionCap;
        Sm8750FastRpcAsyncEvent &ev = ring[tail];
        ev.jobId = job.jobId;
        ev.ticket = job.ticket;
        ev.dspRet = dspRet;
        ev.status = status;
        ev.latencyUs = (nowUs >= job.submitUs) ? (nowUs - job.submitUs) : 0u;
        ++ringCount;
        ++completedTotal;
    }

    void finishSlot(unsigned idx, int32_t dspRet, uint32_t status, uint64_t nowUs) {
        Job copy = inflight[idx];
        inflight[idx] = {};
        if (activeCount) --activeCount;
        pushCompletion(copy, dspRet, status, nowUs);
    }

public:
    DspQueue() = default;
    DspQueue(const DspQueue &) = delete;
    DspQueue &operator=(const DspQueue &) = delete;

    bool reset(uint64_t generation) {
        if (!generation || generation <= epoch) return false;
        for (auto &j : inflight) j = {};
        for (auto &e : ring) e = {};
        ringHead = 0;
        ringCount = 0;
        activeCount = 0;
        epoch = generation;
        disconnected = false;
        return true;
    }

    int submit(uint64_t jobId, uint64_t wireCtx, uint64_t nowUs, uint32_t timeoutMs,
               uint64_t &outTicket) {
        if (disconnected || !epoch) return ENOTCONN;
        if (!jobId || !wireCtx) return EINVAL;
        if (activeCount >= MaxInflight || activeCount + ringCount >= CompletionCap) {
            return EAGAIN;
        }
        int freeSlot = -1;
        for (unsigned i = 0; i < MaxInflight; ++i) {
            if (inflight[i].active) {
                if (inflight[i].wireCtx == wireCtx) return EEXIST;
            } else if (freeSlot < 0) {
                freeSlot = int(i);
            }
        }
        if (freeSlot < 0) return EAGAIN;

        uint64_t deadline = 0;
        if (timeoutMs > 0u) {
            const uint64_t deltaUs = uint64_t(timeoutMs) * 1000ull;
            deadline = (nowUs <= UINT64_MAX - deltaUs) ? (nowUs + deltaUs) : UINT64_MAX;
        }
        Job &j = inflight[freeSlot];
        j.active = true;
        j.ticket = nextTicket++;
        j.jobId = jobId;
        j.wireCtx = wireCtx;
        j.submitUs = nowUs;
        j.deadlineUs = deadline;
        ++activeCount;
        ++submittedTotal;
        outTicket = j.ticket;
        return 0;
    }

    bool completeWire(uint64_t generation, uint64_t wireCtx, int32_t dspRet, uint64_t nowUs) {
        if (disconnected || generation != epoch || !wireCtx) return false;
        for (unsigned i = 0; i < MaxInflight; ++i) {
            if (inflight[i].active && inflight[i].wireCtx == wireCtx) {
                finishSlot(i, dspRet, Sm8750FastRpcAsyncOk, nowUs);
                return true;
            }
        }
        return false;
    }

    uint32_t tickTimeouts(uint64_t nowUs) {
        if (disconnected) return 0u;
        uint32_t expired = 0u;
        for (unsigned i = 0; i < MaxInflight; ++i) {
            if (inflight[i].active && inflight[i].deadlineUs && nowUs >= inflight[i].deadlineUs) {
                finishSlot(i, -ETIMEDOUT, Sm8750FastRpcAsyncTimeout, nowUs);
                ++expired;
            }
        }
        return expired;
    }

    bool cancel(uint64_t ticket, uint64_t nowUs) {
        if (!ticket) return false;
        for (unsigned i = 0; i < MaxInflight; ++i) {
            if (inflight[i].active && inflight[i].ticket == ticket) {
                finishSlot(i, -ECANCELED, Sm8750FastRpcAsyncCancelled, nowUs);
                return true;
            }
        }
        return false;
    }

    uint32_t disconnect(uint64_t nowUs, uint32_t status = Sm8750FastRpcAsyncDisconnected) {
        disconnected = true;
        uint32_t flushed = 0u;
        const int32_t rc = (status == Sm8750FastRpcAsyncSsrAborted) ? -ESHUTDOWN : -ECONNRESET;
        for (unsigned i = 0; i < MaxInflight; ++i) {
            if (inflight[i].active) {
                finishSlot(i, rc, status, nowUs);
                ++flushed;
            }
        }
        return flushed;
    }

    void poll(Sm8750FastRpcAsyncEvent *out, uint32_t maxEvents,
              uint32_t &outCount, uint32_t &outPending) {
        outCount = 0u;
        const uint32_t limit = (maxEvents > SM8750_FASTRPC_ASYNC_MAX_BATCH)
                                   ? SM8750_FASTRPC_ASYNC_MAX_BATCH
                                   : maxEvents;
        while (out && outCount < limit && ringCount > 0u) {
            out[outCount++] = ring[ringHead];
            ringHead = (ringHead + 1u) % CompletionCap;
            --ringCount;
        }
        outPending = activeCount;
    }

    bool hasRoom() const {
        return !disconnected && epoch != 0u &&
               activeCount < MaxInflight && (activeCount + ringCount) < CompletionCap;
    }
    bool isDisconnected() const { return disconnected; }
    uint32_t pendingCount() const { return activeCount; }
    uint32_t readyCount() const { return ringCount; }
    uint64_t generation() const { return epoch; }
    uint64_t totalSubmitted() const { return submittedTotal; }
    uint64_t totalCompleted() const { return completedTotal; }
};

} // namespace fastrpc
