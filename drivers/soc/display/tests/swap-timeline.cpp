// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "SwapChainTimeline.h"
#include "NativeGopDisplay/GopPanelPower.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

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

        nowNs += kVblank120HzNs;
        tl.noteVblank(frame, nowNs);
        if (frame >= 2) {
            tl.noteFinished(frame - 1, nowNs);
            CHECK(tl.lastVblankTimestampNs == nowNs);
            CHECK(tl.vblankCount == frame);
            CHECK(tl.outstandingCount == 1);
        }
    }

    nowNs += kVblank120HzNs;
    tl.noteVblank(1201, nowNs);
    tl.noteFinished(1200, nowNs);
    for (uint32_t opt : skyLightOptions) {
        const auto d = tl.evaluate(1200, opt, 0, tl.vblankCount - 1, /*queueActive=*/false);
        CHECK(d.verdict == WaitVerdict::CompleteNow);
    }
}

// #263: a cursor swap the family put at the head of its queue completes before the desktop frame submitted earlier. The frame's
// buffer is still to be shown, so waiting on it (or on everything) must not return until the frame itself completed.
void testCompletionOutOfSubmissionOrder()
{
    SwapChainTimeline tl;
    tl.noteSubmit(10u);   // desktop frame, waits for its commit
    tl.noteSubmit(11u);   // cursor move, programmed first
    tl.noteFinished(11u, 1000ULL);
    CHECK(tl.evaluate(11u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(10u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict == WaitVerdict::NonBlockingBusy);
    CHECK(tl.evaluate(10u, kSwapWaitBufferReleased, 0, 0, true).verdict == WaitVerdict::BlockForRetirement);
    // Nothing queued any more, yet 10 waits for its latch in flight: not idle.
    CHECK(tl.evaluate(10u, kSwapWaitCompleted, 0, 0, /*queueActive=*/false).verdict == WaitVerdict::BlockForRetirement);
    CHECK(tl.evaluate(0u, kSwapWaitNonBlocking | kSwapWaitAllCompleted, 0, 0, false).verdict == WaitVerdict::NonBlockingBusy);
    tl.noteFinished(10u, 2000ULL);
    CHECK(tl.evaluate(10u, kSwapWaitCompleted, 0, 0, false).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(0u, kSwapWaitAllCompleted, 0, 0, false).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.reconciled == 0 && tl.outstandingCount == 0);
}

void testWraparoundAndRollback()
{
    SwapChainTimeline tl;
    tl.noteSubmit(0xfffffffdu);
    tl.noteFinished(0xfffffffdu, 1000ULL);
    tl.noteSubmit(0xfffffffeu);
    tl.noteFinished(0xfffffffeu, 2000ULL);
    tl.noteSubmit(0xffffffffu);
    tl.noteSubmit(1u);

    CHECK(tl.evaluate(0xfffffffdu, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(0xfffffffeu, kSwapWaitNonBlocking | kSwapWaitBufferReleased, 0, 0, true).verdict ==
          WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(0xffffffffu, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict ==
          WaitVerdict::NonBlockingBusy);
    CHECK(tl.evaluate(1u, kSwapWaitCompleted, 100, 0, true).verdict == WaitVerdict::BlockForRetirement);

    tl.noteFinished(1u, 3000ULL);
    CHECK(tl.evaluate(1u, kSwapWaitNonBlocking | kSwapWaitForVblank, 0, 0, true).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(0xffffffffu, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict ==
          WaitVerdict::NonBlockingBusy);
    tl.noteFinished(0xffffffffu, 4000ULL);
    CHECK(tl.evaluate(0xffffffffu, kSwapWaitCompleted, 0, 0, true).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(2u, kSwapWaitCompleted, 0, 0, /*queueActive=*/false).verdict == WaitVerdict::CompleteNow);

    const uint32_t prevSub = tl.submittedSwapID;
    const bool prevHad = tl.hasSubmitted;
    tl.noteSubmit(2u);
    CHECK(tl.submittedSwapID == 2u && tl.isOutstanding(2u));
    tl.rollbackSubmit(2u, prevSub, prevHad);
    CHECK(tl.submittedSwapID == 1u && !tl.isOutstanding(2u));

    tl.noteSubmit(2u);
    tl.noteSubmit(3u);
    tl.rollbackSubmit(2u, 1u, true);
    CHECK(tl.submittedSwapID == 3u && tl.isOutstanding(3u) && !tl.isOutstanding(2u));
}

void testAbortEvictionAndIdleReconciliation()
{
    SwapChainTimeline tl;
    tl.noteSubmit(11u);
    tl.noteSubmit(12u);
    tl.noteSubmit(13u);
    tl.noteFinished(12u);   // aborted from the middle: 11 and 13 still busy
    CHECK(tl.evaluate(12u, kSwapWaitCompleted, 0, 0, true).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(11u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict == WaitVerdict::NonBlockingBusy);
    CHECK(tl.evaluate(13u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, true).verdict == WaitVerdict::NonBlockingBusy);

    // Queues drained with two still outstanding: they finished unseen, and the count says so.
    tl.reconcileIdleQueue();
    CHECK(tl.reconciled == 2 && tl.outstandingCount == 0);
    CHECK(tl.evaluate(11u, kSwapWaitCompleted, 0, 0, false).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(0u, kSwapWaitAllCompleted, 0, 0, false).verdict == WaitVerdict::CompleteNow);

    tl.reset();
    for (uint32_t id = 1; id <= SwapChainTimeline::kOutstanding + 1; ++id)
        tl.noteSubmit(id);
    CHECK(tl.evicted == 1 && tl.outstandingCount == SwapChainTimeline::kOutstanding && !tl.isOutstanding(1u) &&
          tl.isOutstanding(2u) && tl.isOutstanding(SwapChainTimeline::kOutstanding + 1));
}

void testOptionsAndBudgetBounds()
{
    SwapChainTimeline tl;
    tl.noteSubmit(9u);
    tl.noteSubmit(10u);
    tl.noteFinished(9u, 50000ULL);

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

    tl.noteFinished(10u, 58333333ULL);
    CHECK(tl.evaluate(0u, kSwapWaitNonBlocking | kSwapWaitAllCompleted, 0, entryVbl, false).verdict ==
          WaitVerdict::CompleteNow);
}

void testVblankWithoutSwaps()
{
    SwapChainTimeline tl;
    CHECK(isVblankMode(0, kSwapWaitForVblank | kSwapWaitCompleted));
    CHECK(!isVblankMode(1, kSwapWaitForVblank));
    CHECK(!isVblankMode(0, kSwapWaitPowerOff));
    CHECK(!isVblankMode(0, kSwapWaitNonBlocking | kSwapWaitAllCompleted));

    // A wake with no swap, only two next-edge clients. One times out before scanout resumes.
    const auto entry = tl.vblankCount;
    CHECK(!tl.needsVblank());
    CHECK(tl.requestVblank());
    CHECK(!tl.requestVblank());
    CHECK(tl.evaluate(0, kSwapWaitForVblank, 8, entry, false, true).verdict == WaitVerdict::TimedOut);
    tl.endVblankWait(entry);
    CHECK(tl.needsVblank());
    CHECK(tl.evaluate(0, kSwapWaitForVblank, 0, entry, false).verdict == WaitVerdict::BlockForRetirement);
    tl.noteVblank(1, kVblank120HzNs);
    CHECK(!tl.needsVblank());
    CHECK(tl.evaluate(0, kSwapWaitForVblank, 0, entry, false).verdict == WaitVerdict::CompleteNow);

    // A late exit from the first edge cannot withdraw the next client's demand.
    const auto next = tl.vblankCount;
    CHECK(tl.requestVblank());
    tl.endVblankWait(entry);
    CHECK(tl.needsVblank());
    tl.endVblankWait(next);
    CHECK(!tl.needsVblank());
}

void testConcurrentInFlightWakeup()
{
    std::mutex lock;
    std::condition_variable cv;
    SwapChainTimeline tl;
    bool queueActive = true;

    tl.noteVblank(100, 800000000ULL);
    tl.noteSubmit(40u);
    tl.noteFinished(40u, 800000000ULL);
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
        tl.noteFinished(41u, 808333333ULL);
    }
    cv.notify_all();

    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    {
        std::lock_guard<std::mutex> g(lock);
        tl.noteVblank(102, 816666666ULL);
        tl.noteFinished(42u, 816666666ULL);
        queueActive = false;
    }
    cv.notify_all();

    waiter.join();
    CHECK(observedVblank == 102ULL);
    CHECK(observedTsNs == 816666666ULL);
}

// The buffer on screen is not released before another frame replaces it, whatever else completes.
void testShownBufferStaysTaken()
{
    constexpr uint32_t poll = kSwapWaitNonBlocking | kSwapWaitBufferReleased;
    SwapChainTimeline tl;
    tl.noteSubmit(10u);
    tl.noteShown(10u);
    tl.noteFinished(10u);
    CHECK(tl.evaluate(10u, kSwapWaitNonBlocking | kSwapWaitCompleted, 0, 0, false).verdict == WaitVerdict::CompleteNow);
    CHECK(tl.evaluate(10u, poll, 0, 0, false).verdict == WaitVerdict::NonBlockingBusy);
    CHECK(tl.evaluate(10u, kSwapWaitBufferReleased, 0, 0, false).verdict == WaitVerdict::BlockForRetirement);
    tl.noteSubmit(11u);   // a cursor move
    tl.noteFinished(11u);
    CHECK(tl.evaluate(10u, poll, 0, 0, false).verdict == WaitVerdict::NonBlockingBusy);
    CHECK(tl.evaluate(11u, poll, 0, 0, false).verdict == WaitVerdict::CompleteNow);
    tl.noteSubmit(12u);
    CHECK(tl.evaluate(10u, poll, 0, 0, true).verdict == WaitVerdict::NonBlockingBusy);
    tl.noteShown(12u);
    tl.noteFinished(12u);
    CHECK(tl.evaluate(10u, poll, 0, 0, false).verdict == WaitVerdict::CompleteNow);
}

// WindowServer's page flipping as QuartzCore 27.3 does it (CA::WindowServer::IOMFBDisplay can_update_, finish_update and idle), on a
// display that shows a frame some refreshes after its submission. A page without a swap ID is taken without asking.
struct PageFlipModel {
    struct Swap {
        uint32_t id;
        int page;   // -1: the cursor alone
        unsigned due;
    };
    unsigned pages, latency;
    bool held;   // the driver holds the submission as it says
    SwapChainTimeline tl;
    uint32_t pageSwap[3]{};
    unsigned next = 1, now = 0, waited = 0, overwrites = 0;
    int shown = 0;
    uint32_t id = 0;
    std::vector<Swap> queue;

    void refresh()
    {
        ++now;
        bool frame = false;
        for (size_t i = 0; i < queue.size();) {
            const Swap s = queue[i];
            if (s.due > now || (s.page >= 0 && frame)) {
                frame |= s.page >= 0;
                ++i;
                continue;
            }
            if (s.page >= 0) {
                frame = true;
                shown = s.page;
                tl.noteShown(s.id);
            }
            tl.noteFinished(s.id);
            queue.erase(queue.begin() + long(i));
        }
    }
    bool ready(uint32_t swapID, uint32_t options)
    {
        return tl.evaluate(swapID, options, 0, 0, !queue.empty()).verdict == WaitVerdict::CompleteNow;
    }
    void block(uint32_t swapID, uint32_t options)
    {
        for (waited = 0; !ready(swapID, options); ++waited) {
            CHECK(waited < 100);
            refresh();
        }
    }
    bool submit(int page)
    {
        tl.noteSubmit(++id);
        if (page == shown)   // the family drops a swap that shows what is on screen, as completed
            tl.noteFinished(id);
        else
            queue.push_back({id, page, now + (page < 0 ? 1 : latency)});
        return page != shown;
    }
    void idle()
    {
        tl.noteWaitForAll(0, kSwapWaitAllCompleted);
        block(0, kSwapWaitAllCompleted);
        for (uint32_t &swap : pageSwap)
            swap = 0;
    }
    bool free(unsigned page)
    {
        const uint32_t own = pageSwap[page], after = pageSwap[(page + 1) % pages];
        if (own && !(after > own ? ready(after, kSwapWaitNonBlocking | kSwapWaitCompleted)
                                 : ready(own, kSwapWaitNonBlocking | kSwapWaitBufferReleased)))
            return false;
        pageSwap[page] = 0;
        return true;
    }
    void draw()
    {
        while (!free(next))
            refresh();
        if (pages > 2)
            free((next + 1) % pages);
        bool taken = int(next) == shown;
        for (const Swap &s : queue)
            taken |= s.page == int(next);
        overwrites += taken;
        submit(int(next));
        pageSwap[next] = id;
        next = (next + 1) % pages;
        if (held && tl.holds(id, true)) {
            block(id, kSwapWaitCompleted);
            CHECK(waited <= latency);
        }
    }
};

void testModeChangeKeepsShownBuffer()
{
    for (unsigned pages : {2u, 3u}) {
        for (unsigned latency = 1; latency <= 4; ++latency) {
            for (bool held : {false, true}) {
                PageFlipModel m{pages, latency, held, {}, {}, 1, 0, 0, 0, 0, 0, {}};
                m.idle();
                unsigned heldFrames = 0;
                uint32_t random = 1;
                for (unsigned step = 0; step < 20000; ++step) {
                    random = random * 1664525u + 1013904223u;
                    switch (random >> 28) {
                    case 0: m.idle(); break;   // a mode change, also right after another one
                    case 1: case 2: m.refresh(); break;
                    case 3: m.submit(-1); break;
                    default:
                        heldFrames += held && m.tl.forgotten;
                        m.draw();
                    }
                }
                CHECK(held ? m.overwrites == 0 && heldFrames < 2000 : m.overwrites > 0);
            }
        }
    }
}

}  // namespace

static void testWakePublication()
{
  gopcompose::PanelPower power;
  bool on = false;
  CHECK(power.request(false) && power.begin(on) && !on);
  power.finish(on, true);
  CHECK(!power.canPresent());
  CHECK(power.request(true) && power.begin(on) && on);
  power.finish(on, false);  // The original touch worker or the panel did not confirm the wake.
  // The work loop must make swap_wait see the failed wake even though it cannot present.
  CHECK(!power.canPresent() && power.wakeComplete && !power.request(true));
  CHECK(power.request(false) && !power.wakeComplete && power.begin(on));
  power.finish(on, true);
  CHECK(power.request(true) && power.begin(on) && on);
  CHECK(power.request(false) && power.request(true));
  power.finish(on, false);  // The next wake superseded the failed one before it returned.
  CHECK(!power.canPresent() && !power.wakeComplete);
  CHECK(power.begin(on) && on && power.request(false));
  power.finish(on, true);
  CHECK(!power.canPresent() && !power.wakeComplete);
  CHECK(power.begin(on) && !on);
  power.finish(on, true);
  CHECK(power.request(true) && power.begin(on) && on);
  power.finish(on, true);
  CHECK(power.canPresent() && power.wakeComplete);
}

int main()
{
    testShownBufferStaysTaken();
    testModeChangeKeepsShownBuffer();
  testWakePublication();
    testTripleBuffered();
    testCompletionOutOfSubmissionOrder();
    testWraparoundAndRollback();
    testAbortEvictionAndIdleReconciliation();
    testOptionsAndBudgetBounds();
    testVblankWithoutSwaps();
    testConcurrentInFlightWakeup();
    return 0;
}
