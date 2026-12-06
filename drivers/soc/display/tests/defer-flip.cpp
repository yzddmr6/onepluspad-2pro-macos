// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host tests for scanout-aware kDeferWhenRead (native-gop-display-defer=1) in flip mode:
//   - unit coverage of scansReleased(), nextShownBase(), takeJob() busy.flip, and admitSwap(..., shownBase);
//   - event-driven 2-buffer and 3-buffer flip + cursor-transition + GPU-fence + DPU-VSYNC-latch simulation proving
//     0 torn reads/scanouts, 0 unfinished-frame reads, 0 flipped-under-cursor frames, 0 queue stalls, and measurably
//     fewer deferred swaps / lower swap-to-complete latency than kDeferAlways;
//   - negative control proving naive kDeferWhenRead (ignoring shownBase / busy.flip) tears under the same flip workload.

#include "GopCompose.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <queue>
#include <vector>

using namespace gopcompose;

static unsigned gChecks = 0;
static unsigned gFailures = 0;

#define CHECK(cond)                                                                                              \
  do {                                                                                                           \
    ++gChecks;                                                                                                   \
    if (!(cond)) {                                                                                               \
      ++gFailures;                                                                                               \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
    }                                                                                                            \
  } while (0)

static void testUnit()
{
  const void *A = reinterpret_cast<const void *>(0x1000);
  const void *B = reinterpret_cast<const void *>(0x2000);
  const void *C = reinterpret_cast<const void *>(0x3000);
  const void *K1 = reinterpret_cast<const void *>(0x4000);
  const void *K2 = reinterpret_cast<const void *>(0x5000);

  // nextShownBase transitions
  CHECK(nextShownBase(nullptr, A, true, true) == A);
  CHECK(nextShownBase(A, B, true, true) == B);
  CHECK(nextShownBase(A, B, false, false) == nullptr); // booted back to boot FB
  CHECK(nextShownBase(A, B, false, true) == A);        // skipped refresh / boot-back refused keeps A

  // 1. First frame (shownBase=null, busy=idle, released=null): completes immediately in kDeferWhenRead
  {
    Slot slot;
    Busy busy;
    LayerChange ch;
    ch.base = true;
    Job j;
    j.kind = Job::kFull;
    j.base = A;
    j.flip = true;
    j.serial = 1;
    const Admission ad = admitSwap(slot, busy, j, ch, kDeferWhenRead, nullptr);
    CHECK(ad.hadJob && ad.offer == Offer::Taken && ad.waitSerial == 0 && !ad.abortBusy);

    // takeJob records busy.flip = true for a swap's full flip job with non-null base
    Job taken;
    CHECK(takeJob(slot, busy, &taken) && busy.serial == 1 && busy.base == A && busy.flip);

    // 2. Pipelined swap B releasing A while Job 1 (A) is still in flight on copy thread:
    //    must wait for Job 2 (replacement latches), NOT just busy.serial (1), because Job 1 latches A onto INTF!
    LayerChange ch2;
    ch2.base = true;
    ch2.released[0] = A;
    Job j2;
    j2.kind = Job::kFull;
    j2.base = B;
    j2.flip = true;
    j2.serial = 2;
    const Admission ad2 = admitSwap(slot, busy, j2, ch2, kDeferWhenRead, nullptr);
    CHECK(ad2.hadJob && ad2.waitSerial == 2);
  }

  // 3. Steady-state flip (shownBase=A, busy=idle, swap B releasing A): must wait for Job(B) to latch
  {
    Slot slot;
    Busy busy;
    LayerChange ch;
    ch.base = true;
    ch.released[0] = A;
    Job j;
    j.kind = Job::kFull;
    j.base = B;
    j.flip = true;
    j.serial = 10;
    const Admission ad = admitSwap(slot, busy, j, ch, kDeferWhenRead, A);
    CHECK(ad.waitSerial == 10);
    // Negative control: without shownBase, naive kDeferWhenRead would return 0 and release A while DPU scans it.
    Slot slotNaive;
    CHECK(admitSwap(slotNaive, busy, j, ch, kDeferWhenRead, nullptr).waitSerial == 0);
  }

  // 4. Superseded slot job: C is on screen, A was waiting in slot (never taken), swap B releases A -> immediate!
  {
    Slot slot;
    Busy busy;
    Job jA;
    jA.kind = Job::kFull;
    jA.base = A;
    jA.flip = true;
    jA.serial = 11;
    Job displaced;
    CHECK(offer(slot, jA, &displaced) == Offer::Taken);

    LayerChange chB;
    chB.base = true;
    chB.released[0] = A;
    Job jB;
    jB.kind = Job::kFull;
    jB.base = B;
    jB.flip = true;
    jB.serial = 12;
    const Admission ad = admitSwap(slot, busy, jB, chB, kDeferWhenRead, C);
    CHECK(ad.offer == Offer::Merged && ad.displaced.base == A && ad.waitSerial == 0);
  }

  // 5. Copy-mode busy (flip=false): releasing busy.base waits only for busy.serial, not job.serial
  {
    Slot slot;
    Busy busy;
    Job jA;
    jA.kind = Job::kFull;
    jA.base = A;
    jA.flip = false;
    jA.serial = 20;
    Job displaced;
    offer(slot, jA, &displaced);
    Job taken;
    CHECK(takeJob(slot, busy, &taken) && !busy.flip);

    LayerChange chB;
    chB.base = true;
    chB.released[0] = A;
    Job jB;
    jB.kind = Job::kFull;
    jB.base = B;
    jB.flip = false;
    jB.serial = 21;
    const Admission ad = admitSwap(slot, busy, jB, chB, kDeferWhenRead, nullptr);
    CHECK(ad.waitSerial == 20);
  }

  // 6. Cursor-only swap while A is flipped on screen (released[0]=null): immediate unless busy reads old cursor
  {
    Slot slot;
    Busy busy;
    LayerChange chK;
    chK.overlay = true;
    chK.released[1] = K1;
    Job jK;
    jK.kind = Job::kCursor;
    jK.base = A;
    jK.overlay = K2;
    jK.flip = true;
    jK.serial = 30;
    CHECK(admitSwap(slot, busy, jK, chK, kDeferWhenRead, A).waitSerial == 0);
    CHECK(admitSwap(slot, busy, jK, chK, kDeferAlways, A).waitSerial == 30);

    busy.serial = 29;
    busy.base = A;
    busy.overlay = K1;
    busy.flip = false;
    Slot slot2;
    CHECK(admitSwap(slot2, busy, jK, chK, kDeferWhenRead, A).waitSerial == 29);
  }

  // 7. Layer 0 turned off while A is scanned on DPU: must wait for boot-back job before releasing A
  {
    Slot slot;
    Busy busy;
    LayerChange chOff;
    chOff.baseOff = true;
    chOff.released[0] = A;
    Job jOff;
    jOff.kind = Job::kFull;
    jOff.base = nullptr;
    jOff.flip = true;
    jOff.serial = 40;
    CHECK(admitSwap(slot, busy, jOff, chOff, kDeferWhenRead, A).waitSerial == 40);
  }

  // 8. Refresh job never marks busy.flip = true, and is still aborted when in the way
  {
    Slot slot;
    Busy busy;
    Job jRef;
    jRef.kind = Job::kFull;
    jRef.base = A;
    jRef.flip = true;
    jRef.refresh = true;
    jRef.serial = 50;
    Job displaced;
    offer(slot, jRef, &displaced);
    Job taken;
    CHECK(takeJob(slot, busy, &taken) && busy.refresh && !busy.flip);

    LayerChange chB;
    chB.base = true;
    chB.released[0] = A;
    Job jB;
    jB.kind = Job::kFull;
    jB.base = B;
    jB.flip = true;
    jB.serial = 51;
    const Admission ad = admitSwap(slot, busy, jB, chB, kDeferWhenRead, A);
    CHECK(ad.waitSerial == 51 && ad.abortBusy);
  }
}

namespace {

struct SimConfig {
  uint32_t defer = kDeferWhenRead;
  uint32_t buffers = 3;
  uint32_t seed = 1;
  bool trackShown = true;      // false: negative control (naive defer=1 without scanout guard)
  bool toggleCursor = true;    // alternate cursor hidden (flip) and visible (copy)
  int64_t durationUs = 400000; // 400 ms
};

struct SimResult {
  unsigned frames = 0;
  unsigned swaps = 0;
  unsigned deferred = 0;
  unsigned immediate = 0;
  unsigned flips = 0;
  unsigned copies = 0;
  unsigned tornScanout = 0;
  unsigned tornCopy = 0;
  unsigned garbage = 0;
  unsigned flippedWithCursor = 0;
  unsigned stalled = 0;
  uint64_t deferUsTotal = 0;
};

struct Event {
  int64_t at;
  uint64_t order;
  std::function<void()> fn;
  bool operator>(const Event &o) const { return at != o.at ? at > o.at : order > o.order; }
};

struct Surface {
  unsigned id = 0;
  bool claimed = false;
  bool writing = false;
  int64_t readFrom = 0;
  int64_t readUntil = 0;
};

struct FlipWorld {
  static constexpr int32_t kW = 128, kH = 96;
  static constexpr int64_t kVsyncUs = 8333; // 120 Hz

  SimConfig cfg;
  SimResult res;
  uint64_t rng = 0;
  int64_t now = 0;
  uint64_t nextOrder = 0;
  std::priority_queue<Event, std::vector<Event>, std::greater<Event>> ev;

  std::vector<Surface> surfs;
  std::vector<int64_t> lastUse;
  Surface cursorSurf[2];
  unsigned cursorIdx = 0;
  bool cursorOn = false;
  int32_t cursorX = 16, cursorY = 16;

  // GPU
  uint32_t gpuSubmitted = 0;
  uint32_t gpuRetired = 0;
  int64_t gpuBusyUntil = 0;

  // IOMFB family state
  LayerState familyShown;
  bool hasCurrent = false;
  SwapLayers currentSwap;
  int64_t currentDeferStart = 0;
  std::deque<SwapLayers> queue;

  // NativeGopDisplay state
  Pipeline pipe;
  Slot slot;
  Busy busy;
  const void *shownBase = nullptr; // protected by fCopyLock in kernel
  PanelState panel;
  uint64_t doneSerial = 0;
  bool copyBusy = false;
  bool waitingFence = false;
  uint32_t fenceWanted = 0;
  Job activeJob;

  // Hardware DPU ground truth (what INTF1/2 is actively scanning right now)
  const void *hwScannedBase = nullptr;

  explicit FlipWorld(SimConfig c) : cfg(c), rng(c.seed * 0x9e3779b97f4a7c15ull + 1), surfs(c.buffers), lastUse(c.buffers, -1)
  {
    for (unsigned i = 0; i < cfg.buffers; ++i) surfs[i].id = i;
    cursorSurf[0].id = 100;
    cursorSurf[1].id = 101;
  }

  uint64_t rand64()
  {
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return rng * 2685821657736338717ull;
  }

  void at(int64_t t, std::function<void()> fn) { ev.push({t, ++nextOrder, std::move(fn)}); }

  bool inUse(const Surface *s) const
  {
    for (unsigned i = 0; i < kLayers; ++i)
      if (familyShown.surface[i] == s) return true;
    if (hasCurrent)
      for (unsigned i = 0; i < kLayers; ++i)
        if (currentSwap.surface[i] == s) return true;
    for (const SwapLayers &q : queue)
      for (unsigned i = 0; i < kLayers; ++i)
        if (q.surface[i] == s) return true;
    return s->claimed || s->writing;
  }

  void checkWrite(const Surface &s)
  {
    if (now >= s.readFrom && now < s.readUntil) ++res.tornCopy;
    if (&s == hwScannedBase) ++res.tornScanout;
  }

  void wsFrame()
  {
    if (now > cfg.durationUs) return;
    Surface *pick = nullptr;
    for (unsigned i = 0; i < cfg.buffers; ++i)
      if (!inUse(&surfs[i]) && (!pick || lastUse[i] < lastUse[pick->id])) pick = &surfs[i];
    if (pick) {
      Surface &s = *pick;
      lastUse[s.id] = now;
      s.claimed = true;
      const int64_t gpuStart = std::max(now, gpuBusyUntil);
      const int64_t gpuEnd = gpuStart + 1200 + int64_t(rand64() % 3800); // 1.2–5.0 ms GPU render
      gpuBusyUntil = gpuEnd;
      const uint32_t fence = ++gpuSubmitted;
      at(gpuStart, [this, &s] {
        checkWrite(s);
        s.writing = true;
      });
      at(gpuEnd, [this, &s, fence] {
        s.writing = false;
        gpuRetired = std::max(gpuRetired, fence);
        if (waitingFence && gpuRetired >= fenceWanted) {
          waitingFence = false;
          runActiveJob();
        }
      });
      at(now + 150, [this, &s] {
        s.claimed = false;
        SwapLayers l;
        l.mask = 1;
        l.surface[0] = &s;
        submit(l);
      });
      ++res.frames;
    }
    at(now + 5500 + int64_t(rand64() % 3500), [this] { wsFrame(); });
  }

  void wsCursor()
  {
    if (now > cfg.durationUs || !cfg.toggleCursor) return;
    const unsigned roll = unsigned(rand64() % 12);
    if (roll == 0) cursorOn = !cursorOn;
    if (roll == 1 && !inUse(&cursorSurf[cursorIdx ^ 1])) {
      Surface &next = cursorSurf[cursorIdx ^ 1];
      checkWrite(next);
      cursorIdx ^= 1;
    }
    cursorX = (cursorX + 5) % (kW - 16);
    SwapLayers l;
    l.mask = 2;
    l.surface[1] = cursorOn ? &cursorSurf[cursorIdx] : nullptr;
    l.x1 = cursorX;
    l.y1 = cursorY;
    submit(l);
    at(now + 7000, [this] { wsCursor(); });
  }

  void submit(const SwapLayers &l)
  {
    queue.push_back(l);
    ++res.swaps;
    swapBegin();
  }

  void completeSwap()
  {
    for (unsigned i = 0; i < kLayers; ++i)
      if ((currentSwap.mask >> i) & 1u) familyShown.surface[i] = currentSwap.surface[i];
    hasCurrent = false;
  }

  void swapBegin()
  {
    while (!hasCurrent && !queue.empty()) {
      currentSwap = queue.front();
      queue.pop_front();
      hasCurrent = true;
      program();
    }
    if (queueTick(!queue.empty(), hasCurrent) == QueueTick::Stalled) ++res.stalled;
  }

  void program()
  {
    LayerChange change;
    const Job job = pipe.swapJob(currentSwap, true, gpuSubmitted, true, &change);
    Busy admitBusy = busy;
    if (!cfg.trackShown) admitBusy.flip = false;
    const Admission a = admitSwap(slot, admitBusy, job, change, cfg.defer, cfg.trackShown ? shownBase : nullptr);
    if (a.waitSerial && doneSerial < a.waitSerial) {
      pipe.pending = true;
      pipe.waitSerial = a.waitSerial;
      currentDeferStart = now;
      ++res.deferred;
    } else {
      ++res.immediate;
      completeSwap();
    }
    kick();
  }

  void kick()
  {
    if (copyBusy) return;
    if (!takeJob(slot, busy, &activeJob)) return;
    copyBusy = true;
    if (activeJob.fenced && gpuRetired < activeJob.fence) {
      waitingFence = true;
      fenceWanted = activeJob.fence;
      return;
    }
    runActiveJob();
  }

  void runActiveJob()
  {
    const Rect whole = panelRect(kW, kH);
    const Rect curRect = activeJob.overlay ? Rect{activeJob.x1, activeJob.y1, 16, 16} : Rect{};
    const Plan plan = planJob(panel, activeJob, curRect, whole, false);
    int64_t finishTime = now;

    if (plan.tryFlip) {
      // Wait for next hardware INTF1 VSYNC edge to latch the flip.
      const Surface *s = static_cast<const Surface *>(activeJob.base);
      if (s && s->writing) ++res.garbage;
      const int64_t nextVsync = ((now / kVsyncUs) + 1) * kVsyncUs;
      at(nextVsync, [this, base = activeJob.base, curRect, plan] {
        hwScannedBase = base;
        if (!curRect.empty()) ++res.flippedWithCursor;
        commitJob(panel, plan, true, curRect);
        ++res.flips;
        finishActiveJob(true);
      });
      return;
    }

    if (plan.count) {
      const int64_t copyUs = plan.full ? 2400 : 400;
      const auto markRead = [&](const void *p) {
        if (!p) return;
        Surface *s = const_cast<Surface *>(static_cast<const Surface *>(p));
        if (s->writing) ++res.garbage;
        s->readFrom = now;
        s->readUntil = now + copyUs;
      };
      markRead(activeJob.base);
      markRead(activeJob.overlay);
      finishTime = now + copyUs;
      if (plan.bootBack) finishTime = ((finishTime / kVsyncUs) + 1) * kVsyncUs;
      at(finishTime, [this, plan, curRect] {
        if (plan.bootBack) hwScannedBase = nullptr;
        commitJob(panel, plan, false, curRect);
        ++res.copies;
        finishActiveJob(false);
      });
      return;
    }

    finishActiveJob(false);
  }

  void finishActiveJob(bool flipped)
  {
    shownBase = nextShownBase(shownBase, activeJob.base, flipped, panel.flipped);
    const bool signal = finishJob(busy, &doneSerial, pipe.pending ? pipe.waitSerial : 0);
    copyBusy = false;
    activeJob = Job();
    if (signal && pipe.pending && doneSerial >= pipe.waitSerial) {
      res.deferUsTotal += uint64_t(now - currentDeferStart);
      pipe.swapDone(flipped);
      completeSwap();
      swapBegin();
    }
    kick();
  }

  SimResult run()
  {
    at(0, [this] { wsFrame(); });
    if (cfg.toggleCursor) at(1000, [this] { wsCursor(); });
    while (!ev.empty()) {
      Event e = std::move(const_cast<Event &>(ev.top()));
      ev.pop();
      now = e.at;
      e.fn();
    }
    return res;
  }
};

} // namespace

static void testSimulation()
{
  // 1. Positive tests: scanout-aware kDeferWhenRead (1) vs kDeferAlways (2) across 2 & 3 buffers and multiple seeds
  uint64_t totalDeferredWhenRead = 0, totalDeferredAlways = 0;
  uint64_t totalDeferUsWhenRead = 0, totalDeferUsAlways = 0;

  for (unsigned seed = 1; seed <= 4; ++seed) {
    for (uint32_t buffers : {2u, 3u}) {
      SimConfig c1;
      c1.defer = kDeferWhenRead;
      c1.buffers = buffers;
      c1.seed = seed;
      c1.trackShown = true;
      c1.toggleCursor = true;
      const SimResult r1 = FlipWorld(c1).run();
      CHECK(r1.tornScanout == 0);
      CHECK(r1.tornCopy == 0);
      CHECK(r1.garbage == 0);
      CHECK(r1.flippedWithCursor == 0);
      CHECK(r1.stalled == 0);
      CHECK(r1.flips > 0 && r1.copies > 0);
      CHECK(r1.immediate > 0);

      SimConfig c2 = c1;
      c2.defer = kDeferAlways;
      const SimResult r2 = FlipWorld(c2).run();
      CHECK(r2.tornScanout == 0);
      CHECK(r2.tornCopy == 0);
      CHECK(r2.garbage == 0);
      CHECK(r2.flippedWithCursor == 0);
      CHECK(r2.stalled == 0);

      totalDeferredWhenRead += r1.deferred;
      totalDeferredAlways += r2.deferred;
      totalDeferUsWhenRead += r1.deferUsTotal;
      totalDeferUsAlways += r2.deferUsTotal;
    }
  }

  // Scanout-aware kDeferWhenRead must defer strictly fewer swaps and accumulate strictly less wait time than kDeferAlways
  CHECK(totalDeferredWhenRead < totalDeferredAlways);
  CHECK(totalDeferUsWhenRead < totalDeferUsAlways);

  // 2. Pure flip workload (cursor never visible, 2 & 3 buffers): 0 torn scanouts under scanout-aware kDeferWhenRead
  for (uint32_t buffers : {2u, 3u}) {
    SimConfig pure;
    pure.defer = kDeferWhenRead;
    pure.buffers = buffers;
    pure.seed = 7;
    pure.trackShown = true;
    pure.toggleCursor = false;
    const SimResult rp = FlipWorld(pure).run();
    CHECK(rp.flips > 15);
    CHECK(rp.tornScanout == 0 && rp.tornCopy == 0 && rp.garbage == 0 && rp.stalled == 0);
  }

  // 3. Negative control: naive kDeferWhenRead without shownBase / busy.flip tears against live INTF scanout!
  SimConfig naive;
  naive.defer = kDeferWhenRead;
  naive.buffers = 2;
  naive.seed = 7;
  naive.trackShown = false;
  naive.toggleCursor = false;
  const SimResult rn = FlipWorld(naive).run();
  CHECK(rn.tornScanout > 0);

  std::printf("defer-flip sim: defer=1 deferred=%llu (%llu ms) vs defer=2 deferred=%llu (%llu ms); naive tears=%u\n",
              static_cast<unsigned long long>(totalDeferredWhenRead),
              static_cast<unsigned long long>(totalDeferUsWhenRead / 1000),
              static_cast<unsigned long long>(totalDeferredAlways),
              static_cast<unsigned long long>(totalDeferUsAlways / 1000),
              rn.tornScanout);
}

int main()
{
  testUnit();
  testSimulation();
  if (gFailures) {
    std::fprintf(stderr, "defer-flip: %u failures in %u checks\n", gFailures, gChecks);
    return 1;
  }
  std::printf("defer-flip: ok (%u checks, 0 failures)\n", gChecks);
  return 0;
}
