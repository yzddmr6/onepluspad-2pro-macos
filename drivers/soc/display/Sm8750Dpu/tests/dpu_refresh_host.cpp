// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel's refresh rate: DpuTiming.h's change from mode to mode against a model of what the hosts and the timing engines take when.
// The slices change none: their store guard refuses the timing words, and the old switch arguments start no slice.
#include "DpuSliceArgs.h"
#include "DpuSlices.h"
#include "DpuTiming.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <utility>
#include <vector>

using namespace sm8750dpu;
using namespace sm8750dpu::slices;
static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

constexpr double kPixelNs = 6e9 / 1362553947.0;   // the link's one clock, the stock device tree's
constexpr unsigned kCtl = 2;

// What a lit panel scans out of what was written: a timing word counts from the end of the frame, a host's once its double buffer is
// flushed, an engine's with the CTL's flush, which stays pending until the next frame's fetch starts.
struct Lit {
  std::map<uint64_t, uint32_t> regs, live;
  static constexpr double never = 1e300;
  double ns = 0, frame = 0, clears = never;
  uint32_t frames = 7, flush = 0;
  unsigned mixed = 0;       // frames whose words are not one mode's, and flushes on top of a pending one
  unsigned stores = 0;
  bool deaf = false, granted = true, lateOnce = false, frozen = false;
  unsigned settles = 0;
  std::vector<std::pair<uint32_t, unsigned>> votes;   // and the stores before each

  static void words(std::map<uint64_t, uint32_t> &r, const Mode &m)
  {
    cold::Image im;
    CHECK(cold::image(m, &im));
    for (unsigned l = 0; l < 2; ++l) {
      const uint32_t dsi[][2] = {{kDsiActiveH, im.dsi.activeH}, {kDsiActiveV, im.dsi.activeV}, {kDsiTotal, im.dsi.total},
                                 {kDsiActiveHsync, im.dsi.activeHsync}, {kDsiVsyncVpos, im.dsi.vsyncVpos}};
      for (auto &w : dsi) r[dsiReg(l, w[0])] = w[1];
      const uint32_t intf[][2] = {{kIntfHsyncCtl, im.intf.hsyncCtl}, {kIntfVsyncPeriod, im.intf.vsyncPeriod}, {kIntfVsyncWidth, im.intf.vsyncWidth},
                                  {kIntfDispVStart, im.intf.dispVStart}, {kIntfDispVEnd, im.intf.dispVEnd}, {kIntfDispHctl, im.intf.dispHctl},
                                  {kIntfDataHctl, im.intf.dataHctl}};
      for (auto &w : intf) r[intfReg(l + 1, w[0])] = w[1];
    }
  }
  explicit Lit(double phase)
  {
    words(live, kModes[0]);
    for (unsigned i = 1; i <= 2; ++i) {   // the boot loader's, from the survey of this tablet
      live[intfReg(i, kIntfConfig2)] = 0x1111;
      live[intfReg(i, kIntfProgFetch)] = 0x1c9b09;
    }
    regs = live;
    pass(phase * period());
  }
  double period() { return live[intfReg(1, kIntfVsyncPeriod)] * kPixelNs; }
  uint32_t line() { return uint32_t((ns - frame) / kPixelNs / (live[intfReg(1, kIntfHsyncCtl)] >> 16)); }
  bool scans(const Mode &m)
  {
    auto want = live;
    words(want, m);
    return want == live;
  }
  void end()
  {
    frame += period();
    ++frames;
    for (unsigned l = 0; l < 2; ++l)
      if (regs[dsiReg(l, kDsiTimingDb)] && regs[dsiReg(l, kDsiTimingFlush)])
        for (auto &w : live)
          if (w.first >= kDsi[l] && w.first < kDsi[l] + kDsiBytes) w.second = regs[w.first];
    if ((flush & kFlushIntf) && !deaf) {
      for (unsigned i = 1; i <= 2; ++i)
        if (regs[ctlReg(kCtl, kCtlIntfFlush)] >> i & 1)
          for (auto &w : regs)
            if (w.first >= intfReg(i, 0) && w.first < intfReg(i, kIntfStride)) live[w.first] = w.second;
      clears = frame + live[intfReg(1, kIntfProgFetch)] * kPixelNs;
    }
    flush &= kFlushIntf;
    bool one = false;
    for (const Mode &m : kModes) one |= scans(m);
    mixed += !one;
  }
  void pass(double by)
  {
    for (ns += by;;)
      if (clears < frame + period() && clears <= ns) {
        flush = 0;
        clears = never;
      } else if (frame + period() <= ns) {
        end();
      } else {
        return;
      }
  }

  uint32_t rd(uint64_t pa)
  {
    pass(200);
    if (pa == intfReg(1, kIntfLineCount)) return frozen ? 0 : line();
    if (pa == intfReg(1, kIntfFrameCount) || pa == intfReg(2, kIntfFrameCount)) return frames;
    if (pa == ctlReg(kCtl, kCtlFlush)) return flush;
    return regs[pa];
  }
  void wr(uint64_t pa, uint32_t v)
  {
    pass(200);
    ++stores;
    if (pa == ctlReg(kCtl, kCtlFlush)) {
      mixed += flush != 0;
      flush |= v;
      return;
    }
    regs[pa] = v;
    for (unsigned l = 0; l < 2; ++l)   // no double buffer: at once
      if (pa >= kDsi[l] && pa < kDsi[l] + kDsiBytes && live.count(pa) && !regs[dsiReg(l, kDsiTimingDb)]) {
        live[pa] = v;
        ++mixed;
      }
  }
  void delayUs(uint32_t us) { pass(us * 1e3); }
  void sleepMs(uint32_t ms) { pass(ms * 1e6); }
  uint64_t nowUs() { return uint64_t(ns / 1e3); }
  uintptr_t irqOff()
  {
    if (lateOnce) pass(frame + period() - ns - 2000);   // another thread had the CPU until 2 us before the frame's end
    lateOnce = false;
    return 0;
  }
  void irqRestore(uintptr_t) {}
  void restoreBandwidth(uint32_t kbps) { votes.push_back({kbps, stores}); }
  bool bandwidth(uint32_t kbps)
  {
    votes.push_back({kbps, stores});
    ++settles;
    return granted;
  }
};

static void checkStillPeriod(Lit &p, const Mode &mode)
{
  for (unsigned i = 1; i <= kPanelLinks; ++i) {
    const uint32_t line = p.live.at(intfReg(i, kIntfHsyncCtl)) >> 16;
    const uint32_t period = p.live[intfReg(i, kIntfAvrVtotal)];
    const uint64_t clocks = uint64_t(p.live.at(intfReg(i, kIntfVsyncPeriod))) * mode.hz / timing::kStillHz;
    CHECK(period == clocks - clocks % line);
  }
}

static void testModes()
{
  constexpr unsigned n = sizeof kModes / sizeof kModes[0];
  for (unsigned phase = 0; phase < 16; ++phase)
    for (unsigned a = 0; a < n; ++a)
      for (unsigned b = 0; b < n; ++b) {
        if (a == b) continue;
        Lit p(phase / 16.0);
        if (a) CHECK(!timing::change(p, kCtl, kModes[0], kModes[a]));
        p.votes.clear();
        p.stores = 0;
        p.lateOnce = phase & 1;
        p.flush |= p.flush ? 0 : 1u << 13;   // the pointer's
        CHECK(!timing::change(p, kCtl, kModes[a], kModes[b]));
        CHECK(!p.mixed && p.scans(kModes[b]) && !p.flush);
        checkStillPeriod(p, kModes[b]);
        CHECK(!p.regs[dsiReg(0, kDsiTimingDb)] && !p.regs[dsiReg(1, kDsiTimingDb)]);
        CHECK(kModes[b].hz != 120 || p.live[intfReg(2, kIntfProgFetch)] == 0x1c9b09);
        // As long before the sync at every rate.
        const uint32_t line = p.live.at(intfReg(1, kIntfHsyncCtl)) >> 16;
        CHECK(p.live.at(intfReg(1, kIntfVsyncPeriod)) - p.live[intfReg(1, kIntfProgFetch)] == 25 * line - 1);
        // The DRAM serves the mode that reads more before the first store of it and until the last of the change to another. 60 Hz
        // has the lines of 120 at the same pace, and a longer pause.
        const uint32_t from = scanoutKbps(kModes[a]), to = scanoutKbps(kModes[b]);
        if (from == to) CHECK(p.votes.empty());
        else CHECK(p.votes.size() == 1 && p.votes[0].first == to && p.votes[0].second == (to > from ? 0 : p.stores));
      }

  for (const Mode &from : kModes)
    for (const Mode &to : kModes) {
      const bool raise = scanoutKbps(to) > scanoutKbps(from);
      for (bool frozen : {false, true}) {
        if (!raise && !frozen) continue;
        Lit p(0);
        if (&from != kModes) CHECK(!timing::change(p, kCtl, kModes[0], from));
        p.stores = p.settles = 0;
        p.votes.clear();
        if (frozen) p.frozen = true;
        else p.granted = false;
        const char *why = timing::change(p, kCtl, from, to);
        CHECK(why && !std::strcmp(why, frozen ? "the panel is not scanned" : "no DRAM bandwidth"));
        CHECK(!p.stores && p.scans(from));
        if (raise) {
          CHECK(p.settles == 1 && p.votes.size() == 2 && p.votes.front().first == scanoutKbps(to) &&
                p.votes.back().first == scanoutKbps(from));
        } else {
          CHECK(!p.settles && p.votes.empty());
        }
      }
    }

  Lit deaf(0);
  deaf.deaf = true;
  CHECK(timing::change(deaf, kCtl, kModes[0], kModes[1]) && !deaf.regs[dsiReg(0, kDsiTimingDb)]);
  // Nothing of the refused mode stays in the registers, which a wake starts the engines with, or in what the hosts took meanwhile.
  auto before = deaf.regs;
  Lit::words(before, kModes[0]);
  CHECK(deaf.regs == before && deaf.scans(kModes[0]) && deaf.votes.back().first == scanoutKbps(kModes[0]));
}

// A mode asked for in the panel's sleep and refused as it wakes: what is told is the mode that is scanned out, and nothing is left to ask for.
static void testWake()
{
  unsigned mode = 0, asked = 1;
  Lit p(0);
  p.deaf = true;
  const auto change = [&](const Mode &from, const Mode &to) { return timing::change(p, kCtl, from, to); };
  CHECK(timing::take(mode, asked, change) && !mode && !asked && p.scans(kModes[0]));
  p.deaf = false;
  p.stores = 0;
  CHECK(!timing::take(mode, asked, change) && !p.stores);
  asked = 2;
  CHECK(!timing::take(mode, asked, change) && mode == 2 && asked == 2 && p.scans(kModes[2]));
}

static void testStill()
{
  for (const Mode &m : kModes) {
    Lit p(0.3);
    if (&m != kModes) CHECK(!timing::change(p, kCtl, kModes[0], m));
    p.live[intfReg(1, kIntfAvrVtotal)] = p.live[intfReg(2, kIntfAvrVtotal)] = 0;
    CHECK(timing::prepareStill(p, kCtl, m) && !p.flush);
    checkStillPeriod(p, m);
    for (unsigned i = 1; i <= 2; ++i) CHECK(p.live[intfReg(i, kIntfAvrVtotal)] * kPixelNs * timing::kStillHz > 0.99e9 &&
                                            p.live[intfReg(i, kIntfAvrVtotal)] * kPixelNs * timing::kStillHz < 1.01e9);
    CHECK((p.regs[dsiReg(0, kDsiVidCfg0)] & p.regs[dsiReg(1, kDsiVidCfg0)]) == kDsiVidAvr);
  }
  Lit deaf(0);
  deaf.deaf = true;
  CHECK(!timing::prepareStill(deaf, kCtl, kModes[0]));
}

static void testGuard()
{
  for (unsigned i = 0; i < 2; ++i) {
    for (uint32_t off = 0; off < kIntfStride; off += 4) CHECK(!storeAllowed(intfReg(i + 1, off), 1));
    for (uint32_t off = 0; off < 0x400; off += 4) CHECK(!storeAllowed(dsiReg(i, off), 1));
  }
  for (unsigned c = 0; c < kCtlCount; ++c) {
    for (uint32_t off : {kCtlFlush, kCtlIntfFlush, kCtlDspp0Flush}) CHECK(storeAllowed(ctlReg(c, off), 1));
    for (uint32_t off : {kCtlTop, kCtlStart, kCtlSwReset, kCtlIntfActive}) CHECK(!storeAllowed(ctlReg(c, off), 1));
  }
  for (unsigned d = 0; d < kDsppCount; ++d) {
    for (uint32_t off : {0x0u, 0x10u, 0x30u}) CHECK(storeAllowed(pccReg(d, off), 1));
    for (uint32_t off : {0x4u, 0x34u}) CHECK(!storeAllowed(pccReg(d, off), 1));
  }
  CHECK(!storeAllowed(ctlReg(0, kCtlFlush) + 2, 1));   // unaligned
}

static void testArgs()
{
  const auto args = [](std::initializer_list<std::pair<const char *, const char *>> set) {
    return readStartupArgs(
        [&](const char *name, void *out, int) {
          for (auto &kv : set)
            if (!std::strcmp(kv.first, name)) {
              *static_cast<uint32_t *>(out) = uint32_t(std::atoi(kv.second));
              return true;
            }
          return false;
        });
  };
  CHECK(!args({{"sm8750-dpu", "2"}, {"sm8750-dpu-refresh", "auto"}, {"sm8750-dpu-modes", "144"}}).wanted());
  CHECK(args({{"sm8750-dpu", "2"}, {"native-gop-display-night-shift", "1"}}).wanted());
  CHECK(args({{"sm8750-dpu", "2"}, {"sm8750-dpu-modes", "144"}}).ahbVote == 0);   // no slice that writes: no vote
}

int main()
{
  testModes();
  testWake();
  testStill();
  testGuard();
  testArgs();
  std::printf(failures ? "Sm8750Dpu refresh host tests: %d failures\n" : "Sm8750Dpu refresh host tests: all passed\n", failures);
  return failures ? 1 : 0;
}
