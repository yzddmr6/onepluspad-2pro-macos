// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host tests for SM8750 DPU s2idle scanout stop/resume (SleepScanout.h) and its
// contract with PianoA830 suspend floor withdrawal.

#include "SleepScanout.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace pianodpu::sleep_scanout;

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

struct FakeIntf {
  uint32_t te[2] = {1, 1};
  uint32_t st[2] = {1, 1};
  uint32_t cen[2] = {1, 1};
  uint32_t f[2] = {100, 100};
  uint32_t stopDelayMs[2] = {3, 4};
  uint32_t startDelayMs[2] = {2, 3};
  uint32_t elapsedStopMs[2] = {};
  uint32_t elapsedStartMs[2] = {};
  bool stuckOn[2] = {false, false};
  bool stuckOff[2] = {false, false};
  bool busDead = false;
  unsigned writes = 0;

  uint32_t rd(uint32_t off) const
  {
    if (busDead) return 0xffffffffu;
    const unsigned i = off / kIntfStride;
    const uint32_t reg = off % kIntfStride;
    if (i >= 2) return 0xffffffffu;
    if (reg == kIntfTe) return te[i];
    if (reg == kIntfStatus) return st[i];
    if (reg == kIntfCountEn) return cen[i];
    if (reg == kIntfFrames) return f[i];
    return 0;
  }

  void wr(uint32_t off, uint32_t v)
  {
    ++writes;
    const unsigned i = off / kIntfStride;
    const uint32_t reg = off % kIntfStride;
    if (i < 2 && reg == kIntfTe) {
      te[i] = v;
      if (v == 0) elapsedStopMs[i] = 0;
      else elapsedStartMs[i] = 0;
    }
  }

  void delayUs(uint32_t us)
  {
    const uint32_t ms = (us + 999u) / 1000u;
    for (int i = 0; i < 2; ++i) {
      if ((te[i] & 1u) == 0) {
        elapsedStopMs[i] += ms;
        if (!stuckOn[i] && elapsedStopMs[i] >= stopDelayMs[i]) st[i] = 0;
      } else {
        elapsedStartMs[i] += ms;
        if (!stuckOff[i] && elapsedStartMs[i] >= startDelayMs[i]) st[i] = 1;
      }
      if ((st[i] & 1u) && (cen[i] & 1u)) f[i] += (ms >= 8 ? ms / 8 : 1);
    }
  }
};

static void testPolicyAndGate()
{
  // Priority ordering: PianoDpu PreSleep runs before PianoA830 (100000); PostResume runs after PianoA830.
  CHECK(kPlatformActionPriority < 100000u);

  // Display policy checks
  CHECK(evaluatePolicy({false, false, false, false}) == PolicyAction::KeepRunning);
  CHECK(evaluatePolicy({true, false, false, false}) == PolicyAction::KeepRunning); // lit screen: NEVER stop!
  CHECK(evaluatePolicy({true, true, true, false}) == PolicyAction::KeepRunning);   // external display active
  CHECK(evaluatePolicy({true, true, true, true}) == PolicyAction::KeepRunning);    // external active overrides panel sleep
  CHECK(evaluatePolicy({true, true, false, true}) == PolicyAction::AlreadyStopped);
  CHECK(evaluatePolicy({true, true, false, false}) == PolicyAction::StopEngines);

  // Clock gate checks (including hardware-gated GCC_DISP_AHB_CBCR = 0x88000003)
  const char *why = nullptr;
  CHECK(clockGateOpen({0x00000001u, 0x80000000u, 0x00000001u, 0x00000001u}, &why) && !std::strcmp(why, "open"));
  CHECK(clockGateOpen({0x88000003u, 0x80000000u, 0x80000003u, 0x00000001u}, &why) && !std::strcmp(why, "open"));
  CHECK(!clockGateOpen({0x80000000u, 0x80000000u, 0x00000001u, 0x00000001u}, &why) && !std::strcmp(why, "gcc-disp-ahb"));
  CHECK(!clockGateOpen({0xffffffffu, 0x80000000u, 0x00000001u, 0x00000001u}, &why) && !std::strcmp(why, "gcc-disp-ahb"));
  CHECK(!clockGateOpen({0x88000003u, 0x00000000u, 0x00000001u, 0x00000001u}, &why) && !std::strcmp(why, "mdss-gdsc"));
  CHECK(!clockGateOpen({0x88000003u, 0xffffffffu, 0x00000001u, 0x00000001u}, &why) && !std::strcmp(why, "mdss-gdsc"));
  CHECK(!clockGateOpen({0x88000003u, 0x80000000u, 0x80000000u, 0x00000001u}, &why) && !std::strcmp(why, "mdss-clocks"));
  CHECK(!clockGateOpen({0x88000003u, 0x80000000u, 0x00000001u, 0x80000000u}, &why) && !std::strcmp(why, "mdss-clocks"));
}

static void testStopResumeLifecycle()
{
  // 1. Happy path: dual-DSI INTF1+INTF2 stop cleanly, then resume cleanly
  {
    FakeIntf hw;
    State st;
    auto rd = [&](uint32_t o) { return hw.rd(o); };
    auto wr = [&](uint32_t o, uint32_t v) { hw.wr(o, v); };
    auto dl = [&](uint32_t us) { hw.delayUs(us); };

    const Outcome s = stop(rd, wr, dl, true, "open", st);
    CHECK(s.ok && s.wroteMask == 3u && !std::strcmp(s.why, "stopped"));
    CHECK(st.stopped && st.stoppedMask == 3u && st.seq == 1u);
    CHECK(hw.te[0] == 0 && hw.te[1] == 0 && hw.st[0] == 0 && hw.st[1] == 0);

    const Outcome r = start(rd, wr, dl, st);
    CHECK(r.ok && r.wroteMask == 3u && !std::strcmp(r.why, "running"));
    CHECK(!st.stopped && st.stoppedMask == 0u);
    CHECK(hw.te[0] == 1 && hw.te[1] == 1 && hw.st[0] == 1 && hw.st[1] == 1);
    CHECK(r.after.f[0] > r.before.f[0] && r.after.f[1] > r.before.f[1]);
  }

  // 2. Already stopped engines: zero writes on both stop and start
  {
    FakeIntf hw;
    hw.te[0] = hw.te[1] = 0;
    hw.st[0] = hw.st[1] = 0;
    State st;
    auto rd = [&](uint32_t o) { return hw.rd(o); };
    auto wr = [&](uint32_t o, uint32_t v) { hw.wr(o, v); };
    auto dl = [&](uint32_t us) { hw.delayUs(us); };

    const Outcome s = stop(rd, wr, dl, true, "open", st);
    CHECK(s.ok && s.wroteMask == 0u && !std::strcmp(s.why, "already-stopped"));
    CHECK(st.stopped && st.stoppedMask == 0u && hw.writes == 0u);

    const Outcome r = start(rd, wr, dl, st);
    CHECK(r.ok && r.wroteMask == 0u && !std::strcmp(r.why, "nothing-to-start") && hw.writes == 0u);
  }

  // 3. Closed clock gate: zero INTF writes
  {
    FakeIntf hw;
    State st;
    auto rd = [&](uint32_t o) { return hw.rd(o); };
    auto wr = [&](uint32_t o, uint32_t v) { hw.wr(o, v); };
    auto dl = [&](uint32_t us) { hw.delayUs(us); };

    const Outcome s = stop(rd, wr, dl, false, "mdss-gdsc", st);
    CHECK(!s.ok && !st.stopped && st.stoppedMask == 0u && hw.writes == 0u && !std::strcmp(s.why, "mdss-gdsc"));
  }

  // 4. Dead bus (0xffffffff): zero INTF writes
  {
    FakeIntf hw;
    hw.busDead = true;
    State st;
    auto rd = [&](uint32_t o) { return hw.rd(o); };
    auto wr = [&](uint32_t o, uint32_t v) { hw.wr(o, v); };
    auto dl = [&](uint32_t us) { hw.delayUs(us); };

    const Outcome s = stop(rd, wr, dl, true, "open", st);
    CHECK(!s.ok && !st.stopped && hw.writes == 0u && !std::strcmp(s.why, "bus-reads-ones"));
  }

  // 5. Stuck engine fails to stop -> rolls back TE to original value so display is never left broken
  {
    FakeIntf hw;
    hw.stuckOn[1] = true;
    State st;
    auto rd = [&](uint32_t o) { return hw.rd(o); };
    auto wr = [&](uint32_t o, uint32_t v) { hw.wr(o, v); };
    auto dl = [&](uint32_t us) { hw.delayUs(us); };

    const Outcome s = stop(rd, wr, dl, true, "open", st);
    CHECK(!s.ok && !st.stopped && st.stoppedMask == 0u && !std::strcmp(s.why, "still-running"));
    CHECK(hw.te[0] == 1u && hw.te[1] == 1u); // restored!
  }
}

int main()
{
  testPolicyAndGate();
  testStopResumeLifecycle();
  if (gFailures) {
    std::fprintf(stderr, "sleep-scanout: %u failures in %u checks\n", gFailures, gChecks);
    return 1;
  }
  std::printf("sleep-scanout: ok (%u checks, 0 failures)\n", gChecks);
  return 0;
}
