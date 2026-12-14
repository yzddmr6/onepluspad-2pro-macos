// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "SwapChainTimeline.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#define CHECK(cond)                                                                                    \
    do {                                                                                               \
        if (!(cond)) {                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                       \
            std::abort();                                                                              \
        }                                                                                              \
    } while (0)

namespace {

using namespace gopswap;

constexpr uint64_t kVblank120HzNs = 8333333ULL;

void testTripleBuffered()
{
    SwapChainTimeline tl;
    uint32_t drawableSwap[3] = {0, 0, 0};

    const uint32_t skyLightOptions[] = {
        kSwapWaitBufferReleased,
        kSwapWaitNonBlocking | kSwapWaitBufferReleased,
        kSwapWaitCompleted,
        kSwapWaitNonBlocking | kSwapWaitCompleted,
        kSwapWaitAllCompleted,
        kSwapWaitNonBlocking | kSwapWaitAllCompleted,
        kSwapWaitForVblank,
        kSwapWaitNonBlocking | kSwapWaitForVblank,
        kSwapWaitForVblank | kSwapWaitCompleted,
        kSwapWaitNonBlocking | kSwapWaitForVblank | kSwapWaitAllCompleted,
    };

    uint64_t nowNs = 100000000ULL;
    for (uint32_t frame = 1; frame <= 1200; ++frame) {
        const uint32_t slot = frame % 3u;
        const uint32_t prevSwapOnSlot = drawableSwap[slot];

        if (prevSwapOnSlot != 0) {
            for (uint32_t opt : skyLightOptions) {
                const auto d = tl.evaluate(prevSwapOnSlot, opt, 0, tl.vblankCount, /*queueActive=*/true);
                CHECK(d.verdict == WaitVerdict::CompleteNow);
            }
        }

        tl.noteSubmit(frame);
        drawableSwap[slot] = frame;

        for (uint32_t baseMode : {kSwapWaitBufferReleased, kSwapWaitCompleted, kSwapWaitAllCompleted, kSwapWaitForVblank}) {
            const auto nb = tl.evaluate(frame, kSwapWaitNonBlocking | baseMode, 0, tl.vblankCount, /*queueActive=*/true);
            CHECK(nb.verdict == WaitVerdict::NonBlockingBusy);

            const auto blk = tl.evaluate(frame, baseMode, 0, tl.vblankCount, /*queueActive=*/true);
            CHECK(blk.verdict == WaitVerdict::BlockForRetirement);
            CHECK(blk.waitBudgetNs == 0);   // timeout 0: no deadline, as the family
            // The caller's deadline passing first is a timeout, never a completion of a swap that has not latched.
            CHECK(tl.evaluate(frame, baseMode, 0, tl.vblankCount, /*queueActive=*/true, /*deadlinePassed=*/true).verdict ==
                  WaitVerdict::TimedOut);
        }

        if (tl.hasCompleted) {
            for (uint32_t opt : skyLightOptions) {
                const auto latestDone = tl.evaluate(tl.completedSwapID, opt, 0, tl.vblankCount, /*queueActive=*/true);
                CHECK(latestDone.verdict == WaitVerdict::CompleteNow);
            }
        }

        nowNs += kVblank120HzNs;
        tl.noteVblank(frame, nowNs);
        if (frame >= 2) {
            tl.noteComplete(frame - 1, nowNs);
            CHECK(tl.lastVblankTimestampNs == nowNs);
            CHECK(tl.vblankCount == frame);
        }
    }

    nowNs += kVblank120HzNs;
    tl.noteVblank(1201, nowNs);
    tl.noteComplete(1200, nowNs);
    for (uint32_t opt : skyLightOptions) {
        const auto d = tl.evaluate(1200, opt, 0, tl.vblankCount - 1, /*queueActive=*/false);
        CHECK(d.verdict == WaitVerdict::CompleteNow);
    }
}

void testWraparoundAndRollback()
{
    SwapChainTimeline tl;
    const uint32_t seq[] = {0xfffffffdu, 0xfffffffeu, 0xffffffffu, 1u, 2u, 3u};

    tl.noteSubmit(seq[0]);
    tl.noteComplete(seq[0], 1000ULL);
    tl.noteSubmit(seq[1]);
    tl.noteComplete(seq[1], 2000ULL);
    tl.noteSubmit(seq[2]);
    tl.noteSubmit(seq[3]);

    CHECK(tl.evaluate(0xfffffffdu, kSwapWaitNonBlocking | kSwapWaitAllCompleted, 0, 0, true).verdict ==
          WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(0xfffffffeu, kSwapWaitNonBlocking | kSwapWaitBufferReleased, 0, 0, true).verdict ==
          WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(0xffffffffu, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict ==
          WaitVerdict::NonBlockingBusy);
    CHECK(tl.evaluate(1u, kSwapWaitCompleted, 100, 0, true).verdict == WaitVerdict::BlockForRetirement);

    tl.noteComplete(1u, 3000ULL);
    for (uint32_t retired : {0xfffffffdu, 0xfffffffeu, 0xffffffffu, 1u}) {
        const auto d = tl.evaluate(retired, kSwapWaitNonBlocking | kSwapWaitForVblank, 0, 0, false);
        CHECK(d.verdict == WaitVerdict::CompleteNow);
    }

    CHECK(tl.evaluate(2u, kSwapWaitCompleted, 0, 0, true).verdict == WaitVerdict::CompleteNow);

    const uint32_t prevSub = tl.submittedSwapID;
    const bool prevHad = tl.hasSubmitted;
    tl.noteSubmit(seq[4]);
    CHECK(tl.submittedSwapID == 2u);
    tl.rollbackSubmit(seq[4], prevSub, prevHad);
    CHECK(tl.submittedSwapID == 1u);

    tl.noteSubmit(seq[4]);
    tl.noteSubmit(seq[5]);
    tl.rollbackSubmit(seq[4], 1u, true);
    CHECK(tl.submittedSwapID == 3u);
}

void testAbortSwapAndDrainedQueueReconciliation()
{
    SwapChainTimeline tl;
    tl.noteSubmit(10u);
    tl.noteComplete(10u, 10000ULL);
    tl.noteSubmit(11u);
    tl.noteSubmit(12u);
    tl.noteSubmit(13u);

    // 1. Abort middle swap (12) while 11 (in kCurrentSwap) and 13 (in kFenceQueueFirst) remain active:
    //    swap 12 immediately retires without stalling 25 ms, while 11 and 13 remain in-flight!
    tl.onAbortSwap(12u, /*queueStillActive=*/true);
    CHECK(tl.evaluate(12u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict ==
          WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(12u, kSwapWaitCompleted, 0, 0, true).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(11u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict ==
          WaitVerdict::NonBlockingBusy);
    CHECK(tl.evaluate(13u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict ==
          WaitVerdict::NonBlockingBusy);

    // 2. Abort newest swap (13) while 11 remains active: 13 steps back out of submittedSwapID and succeeds at once.
    tl.onAbortSwap(13u, /*queueStillActive=*/true);
    CHECK(tl.evaluate(13u, kSwapWaitNonBlocking | kSwapWaitBufferReleased, 0, 0, true).verdict ==
          WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(11u, kSwapWaitNonBlocking | kSwapWaitBufferReleased, 0, 0, true).verdict ==
          WaitVerdict::NonBlockingBusy);

    // 3. Abort last remaining swap (11), draining all queues (kCurrentSwap / kSwapQueueFirst / kFenceQueueFirst empty):
    //    both swap_wait(11) and swap_wait(0, kSwapWaitAllCompleted) succeed immediately without getting stuck Busy.
    tl.onAbortSwap(11u, /*queueStillActive=*/false);
    CHECK(tl.hasCompleted && tl.completedSwapID == tl.submittedSwapID);
    CHECK(tl.evaluate(11u, kSwapWaitNonBlocking | kSwapWaitBufferReleased, 0, 0, false).verdict ==
          WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(0u, kSwapWaitNonBlocking | kSwapWaitAllCompleted, 0, 0, false).verdict ==
          WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(0u, kSwapWaitAllCompleted, 0, 0, false).verdict == WaitVerdict::CompleteNow);

    // 4. Even if an untracked queue drop left submittedSwapID > completedSwapID, !queueActive prevents permanent Busy.
    tl.noteSubmit(20u);
    CHECK(tl.evaluate(20u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, /*queueActive=*/false).verdict ==
          WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(0u, kSwapWaitNonBlocking | kSwapWaitAllCompleted, 0, 0, /*queueActive=*/false).verdict ==
          WaitVerdict::CompleteNow);

    // 5. Wraparound abort at UINT32_MAX -> 1 boundary.
    tl.reset();
    tl.noteSubmit(0xffffffffu);
    tl.noteComplete(0xffffffffu, 20000ULL);
    tl.noteSubmit(1u);
    tl.noteSubmit(2u);
    tl.onAbortSwap(1u, /*queueStillActive=*/true);   // oldest in-flight across wraparound
    CHECK(tl.completedSwapID == 1u);
    CHECK(tl.evaluate(1u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict ==
          WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(2u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict ==
          WaitVerdict::NonBlockingBusy);
    tl.onAbortSwap(2u, /*queueStillActive=*/false);
    CHECK(tl.completedSwapID == 2u);
}

void testOptionsAndBudgetBounds()
{
    SwapChainTimeline tl;
    tl.noteSubmit(10u);
    tl.noteComplete(9u, 50000ULL);

    for (uint32_t opt : {kSwapWaitPowerOn, kSwapWaitPowerOff,
                         kSwapWaitNonBlocking | kSwapWaitPowerOn,
                         kSwapWaitNonBlocking | kSwapWaitPowerOff}) {
        CHECK(tl.evaluate(0u, opt, 5000, 0, true).verdict == WaitVerdict::DelegatePowerState);
        CHECK(tl.evaluate(10u, opt, 5000, 0, true).verdict == WaitVerdict::DelegatePowerState);
    }

    // The caller's timeout in ms, never shortened; 0 is no deadline (IOMobileFramebufferLegacy::swap_wait_gated).
    const auto dDefault = tl.evaluate(10u, kSwapWaitCompleted, 0, 0, true);
    CHECK(dDefault.verdict == WaitVerdict::BlockForRetirement && dDefault.waitBudgetNs == 0);

    const auto dLong = tl.evaluate(10u, kSwapWaitCompleted, 5000, 0, true);
    CHECK(dLong.verdict == WaitVerdict::BlockForRetirement && dLong.waitBudgetNs == 5000000000ULL);

    const auto dShort = tl.evaluate(10u, kSwapWaitCompleted, 8, 0, true);
    CHECK(dShort.verdict == WaitVerdict::BlockForRetirement && dShort.waitBudgetNs == 8000000ULL);

    // Past the deadline: a swap still in flight, all-completed with a busy queue and a VBlank wait with none since entry time out.
    CHECK(tl.evaluate(10u, kSwapWaitCompleted, 8, 0, true, true).verdict == WaitVerdict::TimedOut);
    CHECK(tl.evaluate(0u, kSwapWaitAllCompleted, 8, 0, true, true).verdict == WaitVerdict::TimedOut);
    CHECK(tl.evaluate(0u, kSwapWaitForVblank, 8, tl.vblankCount, false, true).verdict == WaitVerdict::TimedOut);
    // ...but what already retired completes even then, and a non-blocking poll stays busy.
    CHECK(tl.evaluate(9u, kSwapWaitCompleted, 8, 0, true, true).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(10u, kSwapWaitNonBlocking | kSwapWaitCompleted, 8, 0, true, true).verdict == WaitVerdict::NonBlockingBusy);

    CHECK(tl.evaluate(0u, kSwapWaitNonBlocking | kSwapWaitAllCompleted, 0, 0, true).verdict ==
          WaitVerdict::NonBlockingBusy);
    CHECK(tl.evaluate(0u, kSwapWaitAllCompleted, 0, 0, true).verdict == WaitVerdict::BlockForRetirement);

    const uint64_t entryVbl = tl.vblankCount;
    CHECK(tl.evaluate(0u, kSwapWaitForVblank, 0, entryVbl, false).verdict == WaitVerdict::BlockForRetirement);
    tl.noteVblank(1, 58333333ULL);
    CHECK(tl.evaluate(0u, kSwapWaitForVblank, 0, entryVbl, false).verdict == WaitVerdict::CompleteNow);

    tl.noteComplete(10u, 58333333ULL);
    CHECK(tl.evaluate(0u, kSwapWaitNonBlocking | kSwapWaitAllCompleted, 0, entryVbl, false).verdict ==
          WaitVerdict::CompleteNow);
}

void testConcurrentInFlightWakeup()
{
    std::mutex lock;
    std::condition_variable cv;
    SwapChainTimeline tl;
    bool queueActive = true;

    tl.noteVblank(100, 800000000ULL);
    tl.noteComplete(40u, 800000000ULL);
    tl.noteSubmit(41u);
    tl.noteSubmit(42u);

    uint64_t observedVblank = 0;
    uint64_t observedTsNs = 0;

    std::thread waiter([&] {
        std::unique_lock<std::mutex> g(lock);
        const uint64_t entryVbl = tl.vblankCount;
        std::chrono::steady_clock::time_point deadline;
        bool hasDeadline = false;
        for (;;) {
            const auto decision = tl.evaluate(42u, kSwapWaitForVblank | kSwapWaitCompleted, 0, entryVbl, queueActive);
            if (decision.verdict == WaitVerdict::CompleteNow) {
                observedVblank = decision.vblankCount;
                observedTsNs = decision.vblankTimestampNs;
                break;
            }
            CHECK(decision.verdict == WaitVerdict::BlockForRetirement);
            if (!hasDeadline) {
                deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);   // the test's own bound only
                hasDeadline = true;
            }
            if (cv.wait_until(g, deadline) == std::cv_status::timeout)
                break;
        }
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    {
        std::lock_guard<std::mutex> g(lock);
        tl.noteVblank(101, 808333333ULL);
        tl.noteComplete(41u, 808333333ULL);
    }
    cv.notify_all();

    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    {
        std::lock_guard<std::mutex> g(lock);
        tl.noteVblank(102, 816666666ULL);
        tl.noteComplete(42u, 816666666ULL);
        queueActive = false;
    }
    cv.notify_all();

    waiter.join();
    CHECK(observedVblank == 102ULL);
    CHECK(observedTsNs == 816666666ULL);
}

struct FakeSwapNode {
    uint32_t id = 0;
    uint32_t tag = 0;
    FakeSwapNode *next = nullptr;
    FakeSwapNode **prev = nullptr;
};

struct FakeSwapTailq {
    FakeSwapNode *first = nullptr;
    FakeSwapNode **last = &first;

    void insertTail(FakeSwapNode *n)
    {
        n->next = nullptr;
        n->prev = last;
        *last = n;
        last = &n->next;
    }

    void insertHead(FakeSwapNode *n)
    {
        if (first) {
            CHECK(first->prev == &first);
            n->next = first;
            first->prev = &n->next;
        } else {
            n->next = nullptr;
            last = &n->next;
        }
        first = n;
        n->prev = &first;
    }

    FakeSwapNode *popHead()
    {
        FakeSwapNode *n = first;
        CHECK(n != nullptr);
        CHECK(n->prev == &first);
        if (n->next)
            n->next->prev = n->prev;
        else
            last = n->prev;
        *n->prev = n->next;
        n->next = nullptr;
        n->prev = nullptr;
        return n;
    }

    void verifyInvariants(std::initializer_list<uint32_t> expectedIds) const
    {
        FakeSwapNode *const *expectedPrev = &first;
        FakeSwapNode *cur = first;
        for (uint32_t id : expectedIds) {
            CHECK(cur != nullptr);
            CHECK(cur->id == id);
            CHECK(cur->prev == expectedPrev);
            CHECK(*cur->prev == cur);
            expectedPrev = &cur->next;
            cur = cur->next;
        }
        CHECK(cur == nullptr);
        CHECK(last == expectedPrev);
    }

    bool sort()
    {
        return sortSwapTailq(
            &first, &last,
            [](FakeSwapNode *n) -> FakeSwapNode *& { return n->next; },
            [](FakeSwapNode *n) -> FakeSwapNode **& { return n->prev; },
            [](const FakeSwapNode *n) -> uint32_t { return n->id; });
    }
};

void testSwapTailqOrdering()
{
    // Empty and single-element queues are already ordered.
    FakeSwapTailq q;
    CHECK(!q.sort());
    q.verifyInvariants({});

    FakeSwapNode n1{10u, 1u};
    q.insertTail(&n1);
    CHECK(!q.sort());
    q.verifyInvariants({10u});
    CHECK(q.popHead() == &n1);
    q.verifyInvariants({});

    // Already sorted FIFO queue takes the fast path without modifying links.
    FakeSwapNode f1{100u}, f2{101u}, f3{102u};
    q.insertTail(&f1);
    q.insertTail(&f2);
    q.insertTail(&f3);
    CHECK(!q.sort());
    q.verifyInvariants({100u, 101u, 102u});
    CHECK(q.popHead() == &f1);
    CHECK(q.popHead() == &f2);
    CHECK(q.popHead() == &f3);
    q.verifyInvariants({});

    // Reproduces IOMobileFramebufferLegacy::queue_move_entry_gated interleaving TAILQ_INSERT_HEAD (cursor/priority)
    // with TAILQ_INSERT_TAIL (desktop frames): sorting restores strict monotonic swapID order and valid BSD TAILQ links.
    FakeSwapNode s404{159404u}, s405{159405u}, s406{159406u}, s408{159408u}, s411{159411u}, s412{159412u}, s413{159413u};
    q.insertHead(&s404);
    q.insertHead(&s405);
    q.insertTail(&s406);
    q.insertTail(&s408);
    q.insertTail(&s411);
    q.insertHead(&s412);
    q.insertHead(&s413);
    q.verifyInvariants({159413u, 159412u, 159405u, 159404u, 159406u, 159408u, 159411u});
    CHECK(q.sort());
    q.verifyInvariants({159404u, 159405u, 159406u, 159408u, 159411u, 159412u, 159413u});
    CHECK(!q.sort());
    // Subsequent BSD TAILQ operations (insertHead, insertTail, popHead) remain intact after sorting.
    FakeSwapNode s414{159414u}, s415{159415u};
    q.insertTail(&s414);
    q.insertHead(&s415);
    CHECK(q.sort());
    q.verifyInvariants({159404u, 159405u, 159406u, 159408u, 159411u, 159412u, 159413u, 159414u, 159415u});
    for (uint32_t expected : {159404u, 159405u, 159406u, 159408u, 159411u, 159412u, 159413u, 159414u, 159415u})
        CHECK(q.popHead()->id == expected);
    q.verifyInvariants({});

    // Unnumbered internal/dummy swaps (id == 0) stay stably ahead of numbered swaps.
    FakeSwapNode d1{0u, 1u}, d2{0u, 2u}, m1{50u}, m2{51u};
    q.insertTail(&m2);
    q.insertTail(&d1);
    q.insertTail(&m1);
    q.insertTail(&d2);
    CHECK(q.sort());
    q.verifyInvariants({0u, 0u, 50u, 51u});
    CHECK(q.popHead()->tag == 1u);
    CHECK(q.popHead()->tag == 2u);
    CHECK(q.popHead()->id == 50u);
    CHECK(q.popHead()->id == 51u);
    q.verifyInvariants({});

    // Wraparound across UINT32_MAX -> 1 stays monotonic.
    FakeSwapNode w0{0xfffffffeu}, w1{0xffffffffu}, w2{1u}, w3{2u};
    q.insertTail(&w0);
    q.insertTail(&w1);
    q.insertHead(&w2);
    q.insertHead(&w3);
    CHECK(q.sort());
    q.verifyInvariants({0xfffffffeu, 0xffffffffu, 1u, 2u});
    for (uint32_t expected : {0xfffffffeu, 0xffffffffu, 1u, 2u})
        CHECK(q.popHead()->id == expected);
    q.verifyInvariants({});
}

}  // namespace

int main()
{
    testTripleBuffered();
    testWraparoundAndRollback();
    testAbortSwapAndDrainedQueueReconciliation();
    testOptionsAndBudgetBounds();
    testConcurrentInFlightWakeup();
    testSwapTailqOrdering();
    return 0;
}
