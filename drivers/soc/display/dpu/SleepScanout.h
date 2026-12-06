// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 DPU scanout sleep/wake state machine for s2idle (PreSleep / PostResume).
// Register offsets: Linux dpu_hw_intf.c, gcc-sm8750.c, dispcc-sm8750.c.
#pragma once
#include <stdint.h>

namespace pianodpu {
namespace sleep_scanout {

// Software priority (XNU iokit/Kernel/IOPlatformExpert.cpp; below package/PianoA830/board/PianoA830.cpp kActionPriority 100000).
constexpr uint32_t kPlatformActionPriority = 50000u;
constexpr uint64_t kGccDispPage = 0x00127000ull, kDispccPage = 0x0af08000ull, kIntfPage = 0x0ae36000ull;
constexpr uint32_t kGccDispPageSize = 0x1000u, kDispccPageSize = 0x2000u, kIntfPageSize = 0x2000u;
constexpr uint32_t kGccDispAhbOff = 0x004u, kDispccMdpOff = 0x010u, kDispccAhbOff = 0x0b0u, kDispccGdscOff = 0x1000u;
constexpr uint32_t kIntfStride = 0x1000u, kIntfTe = 0x000u, kIntfCountEn = 0x0a8u, kIntfFrames = 0x0acu, kIntfStatus = 0x26cu;
// Software confirmation windows (> 1 frame at 90/120 Hz) for Linux drivers/gpu/drm/msm/disp/dpu1/dpu_encoder_phys_vid.c enable_timing(0/1).
constexpr uint32_t kPollMaxMs = 40u, kConfirmWindowUs = 12000u;

struct DisplayPolicy { bool internalKnown = false, internalOff = false, externalActive = false, panelAlreadyStopped = false; };
enum class PolicyAction : uint8_t { KeepRunning = 0, AlreadyStopped = 1, StopEngines = 2 };

inline PolicyAction evaluatePolicy(const DisplayPolicy &p)
{
  if (!p.internalKnown || !p.internalOff || p.externalActive) return PolicyAction::KeepRunning;
  return p.panelAlreadyStopped ? PolicyAction::AlreadyStopped : PolicyAction::StopEngines;
}

inline bool branchUsable(uint32_t cbcr) { return cbcr != 0xffffffffu && (!(cbcr & 0x80000000u) || (cbcr & 3u) == 3u); }
inline bool gdscOn(uint32_t gdscr) { return gdscr != 0xffffffffu && (gdscr & 0x80000000u) != 0; }

struct GateRegs { uint32_t gccDispAhb = 0xffffffffu, mdssGdsc = 0xffffffffu, mdssAhb = 0xffffffffu, mdssMdp = 0xffffffffu; };

inline bool clockGateOpen(const GateRegs &g, const char **why)
{
  if (!branchUsable(g.gccDispAhb)) return why && (*why = "gcc-disp-ahb"), false;
  if (!gdscOn(g.mdssGdsc)) return why && (*why = "mdss-gdsc"), false;
  if (!branchUsable(g.mdssAhb) || !branchUsable(g.mdssMdp)) return why && (*why = "mdss-clocks"), false;
  if (why) *why = "open";
  return true;
}

struct IntfSample { uint32_t te[2] = {}, st[2] = {}, cen[2] = {}, f[2] = {}; };
inline bool engineStill(const IntfSample &a, const IntfSample &b, int i) { return !(b.st[i] & 1u) && (!(a.cen[i] & 1u) || a.f[i] == b.f[i]); }
inline bool engineMoving(const IntfSample &a, const IntfSample &b, int i) { return (b.st[i] & 1u) && (!(a.cen[i] & 1u) || a.f[i] != b.f[i]); }

struct State { uint32_t stoppedMask = 0; bool stopped = false; unsigned seq = 0; };
struct Outcome { bool ok = false; uint32_t wroteMask = 0; IntfSample before{}, after{}; const char *why = "ok"; };

template <class Rd>
inline IntfSample sampleIntf(Rd rd)
{
  IntfSample s;
  for (int i = 0; i < 2; ++i) {
    const uint32_t b = kIntfStride * uint32_t(i);
    s.te[i] = rd(b + kIntfTe); s.st[i] = rd(b + kIntfStatus);
    s.cen[i] = rd(b + kIntfCountEn); s.f[i] = rd(b + kIntfFrames);
  }
  return s;
}

template <class Rd, class Wr, class DelayUs>
inline Outcome stop(Rd rd, Wr wr, DelayUs delayUs, bool gateOpen, const char *gateWhy, State &st)
{
  Outcome out;
  ++st.seq; st.stoppedMask = 0; st.stopped = false;
  if (!gateOpen) { out.why = gateWhy ? gateWhy : "clock-gate"; return out; }
  const IntfSample a = sampleIntf(rd);
  out.before = a;
  if (a.st[0] == 0xffffffffu || a.st[1] == 0xffffffffu) { out.why = "bus-reads-ones"; return out; }
  uint32_t mask = (a.te[0] & 1u) | ((a.te[1] & 1u) << 1);
  for (int i = 0; i < 2; ++i)
    if (mask & (1u << i)) wr(kIntfStride * uint32_t(i) + kIntfTe, 0u);
  out.wroteMask = mask;
  for (uint32_t ms = 0; mask && ms < kPollMaxMs; ++ms) {
    delayUs(1000u);
    const IntfSample s = sampleIntf(rd);
    if (!(s.st[0] & 1u) && !(s.st[1] & 1u)) break;
  }
  const IntfSample b = sampleIntf(rd);
  delayUs(kConfirmWindowUs);
  const IntfSample c = sampleIntf(rd);
  out.after = c;
  if (!engineStill(b, c, 0) || !engineStill(b, c, 1)) {
    for (int i = 0; i < 2; ++i)
      if (mask & (1u << i)) wr(kIntfStride * uint32_t(i) + kIntfTe, a.te[i]);
    out.why = "still-running";
    return out;
  }
  st.stoppedMask = mask; st.stopped = true; out.ok = true;
  out.why = mask ? "stopped" : "already-stopped";
  return out;
}

template <class Rd, class Wr, class DelayUs>
inline Outcome start(Rd rd, Wr wr, DelayUs delayUs, State &st)
{
  Outcome out;
  const uint32_t mask = st.stoppedMask;
  out.wroteMask = mask; st.stoppedMask = 0; st.stopped = false;
  if (!mask) { out.ok = true; out.why = "nothing-to-start"; return out; }
  for (int i = 0; i < 2; ++i)
    if (mask & (1u << i)) wr(kIntfStride * uint32_t(i) + kIntfTe, 1u);
  for (uint32_t ms = 0; ms < kPollMaxMs; ++ms) {
    delayUs(1000u);
    const IntfSample s = sampleIntf(rd);
    if ((!(mask & 1u) || (s.st[0] & 1u)) && (!(mask & 2u) || (s.st[1] & 1u))) break;
  }
  const IntfSample a = sampleIntf(rd);
  delayUs(kConfirmWindowUs);
  const IntfSample b = sampleIntf(rd);
  out.before = a; out.after = b;
  out.ok = (!(mask & 1u) || engineMoving(a, b, 0)) && (!(mask & 2u) || engineMoving(a, b, 1));
  out.why = out.ok ? "running" : "not-running";
  return out;
}

}  // namespace sleep_scanout
}  // namespace pianodpu
