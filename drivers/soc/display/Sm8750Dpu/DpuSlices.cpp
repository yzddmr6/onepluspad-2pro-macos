// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Dpu's writing slices in the kernel: Night Shift (DpuNightShift.h), a command-mode panel (DpuCommandPanel.h) and
// the display through system sleep (dpu/SleepScanout.h, DpuCold.h);
// docs/drivers/dpu.md §4.3-4.5 (design), §6 (arguments), §8 (test images and expected lines). Each slice is inert without its own
// argument, and all of them need sm8750-dpu >= 1: the read-only survey (Sm8750Dpu.cpp) runs first and is waited for, so every boot
// that writes also logs what it found. One thread (this file's worker) does every store, one sequence at a time; the platform
// functions below only record a request and wake it.
//   native-gop-display-night-shift=1      the location-9 matrix in the panel pipes' UCSC, the correction in the DSPPs' PCC
// Platform functions (IOService::callPlatformFunction on the Sm8750Dpu service, registered when a slice is on; no link dependency):
//   "Sm8750DpuPanel"         p1 = on (0 / 1): the internal panel off or on, synchronous, from NativeGopDisplay's copy thread (with
//                           sm8750-dpu-panel=1 there); a video panel's Night Shift follows NativeGopDisplay's sm8750-display-power
//   "Sm8750DpuNightShiftMatrix"     p1 = nine S31.32 matrix words copied synchronously
//   "Sm8750DpuNightShiftCorrection" p1 = the unsigned Q16.16 gain
//   "Sm8750DpuNightShiftModeSet"    replay the colour after a display mode change
// Display stores go through DpuSlices.h's guard.
// Nothing is mapped while interrupts are off.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLocks.h>
#include <libkern/libkern.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <string.h>
#include <sys/sysctl.h>
#include "Sm8750PowerContract.h"
#include "DpuSliceArgs.h"
#include "DpuPcc.h"
#include "DpuNightShift.h"
#include "DpuPanel.h"
#include "DpuFlipKernel.h"
#include "Sm8750DisplayFollow.h"
#include "SleepScanout.h"
#include "DpuCold.h"
#if SM8750_DPU_COMMAND_PANEL
#include "DpuBacklight.h"
#include "DpuCommandPanel.h"
#else
#include <IOKit/IOMessage.h>
#include <IOKit/IONotifier.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <Sm8750BoardServices.h>
#endif
#include <CmdDbCopy.h>
#include <Sm8750Bandwidth.h>
#include <Sm8750MmVotes.h>
#include <Sm8750RpmhVote.h>

using namespace sm8750dpu;
using namespace sm8750dpu::slices;

extern "C" {
// Sm8750Gpu's shared multimedia vote words (Sm8750MmVotes.h).
extern volatile uint32_t sm8750_mm_votes_owner;
extern volatile uint32_t sm8750_mm_votes[32];
extern volatile int32_t sm8750_dpu_stage;          // Sm8750Dpu.cpp's survey: 5 when done (B1b's steps 6..8 follow), negative when failed
volatile int32_t sm8750_dpu_slices_stage = 0;      // this file's breadcrumb: the step reached, negative when it failed there
}

// The interface Sm8750Dpu.cpp calls (declared there).
bool dpuSlicesWanted();
void dpuSlicesStart(IOService *dpu);
bool dpuSlicesPlatformFunction(const OSSymbol *name, void *p1, void *p2, void *p3, IOReturn *result);
void scanoutBandwidth(bool on);   // Sm8750Dpu.cpp

namespace {

SliceArgs gA;
bool gArgsRead;

void readSliceArgs()
{
  if (gArgsRead) return;
  gA = readStartupArgs(PE_parse_boot_argn);
  if (gA.level >= 2) gA.ahbVote = 1;
  gArgsRead = true;
}

void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vlog(fmt, ap);
  va_end(ap);
}

uint64_t nowUs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000;
}
uint64_t nowMs() { return nowUs() / 1000; }

// --------------------------------------------------------------------------------------- MMIO: this file's own page maps
inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}
inline void wr32(uintptr_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]\n dsb sy" ::"r"(v), "r"(a) : "memory"); }

struct Page {
  uint64_t pa;
  IOMemoryMap *map;
  uintptr_t va;
};
constexpr unsigned kMaxPages = 40;
Page gPages[kMaxPages];
unsigned gPageCount, gMapFailures, gRefused, gIrqOffMisses;
uint64_t gLoads, gStores;

uintptr_t pageVa(uint64_t pa)
{
  const uint64_t base = pa & ~0xfffull;
  for (unsigned i = 0; i < gPageCount; ++i)
    if (gPages[i].pa == base) return gPages[i].va;
  if (!ml_get_interrupts_enabled()) {   // never map with interrupts off (premap() made every page the slices touch)
    ++gIrqOffMisses;
    return 0;
  }
  if (gPageCount == kMaxPages) return 0;
  IODeviceMemory *m = IODeviceMemory::withRange(base, 0x1000);
  IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  if (!map) return 0;
  gPages[gPageCount] = {base, map, uintptr_t(map->getVirtualAddress())};
  return gPages[gPageCount++].va;
}

#if SM8750_DPU_COMMAND_PANEL
PanelLink gLink;
#endif

struct KernelIo {
#if SM8750_DPU_COMMAND_PANEL
  void beforeFlush() { gLink.beforeFlush(); }
  void afterFlush() { gLink.afterFlush(); }
#endif
  uint32_t rd(uint64_t pa)
  {
    const uintptr_t va = pa & 3u ? 0 : pageVa(pa);
    if (!va) {
      ++gMapFailures;
      return 0xffffffffu;
    }
    ++gLoads;
    return rd32(va + uintptr_t(pa & 0xfff));
  }
  bool wr(uint64_t pa, uint32_t v)
  {
    if (!storeAllowed(pa, v)) {
      if (++gRefused <= 8) note("REFUSED store %#llx = %08x (not a register of the slices)", (unsigned long long)pa, v);
      return false;
    }
    const uintptr_t va = pageVa(pa);
    if (!va) {
      ++gMapFailures;
      return false;
    }
    ++gStores;
    wr32(va + uintptr_t(pa & 0xfff), v);
    return true;
  }
  void delayUs(uint32_t us) { IODelay(us); }
  void sleepMs(uint32_t ms) { IOSleep(ms); }
  uint64_t nowUs() { return ::nowUs(); }
  uintptr_t irqOff() { return uintptr_t(ml_set_interrupts_enabled(FALSE)); }
  void irqRestore(uintptr_t s) { ml_set_interrupts_enabled(boolean_t(s)); }
};
KernelIo gIo;

// Every page the slices load from or store to, mapped once before anything is written.
bool premap()
{
  const uint64_t at[] = {kGcc + kGccDispAhb, kDispCc + kCcMdssGdsc, kDispCc + kCcAhb, kDispCc + kCcNonGdscAhb, kDispCc + kCcMdp,
                         kDispCc + kCcPclk0, kDispCc + kCcMdpRcg, kMdp, intfReg(1, 0), intfReg(2, 0), pccReg(0, 0), pccReg(1, 0),
                         pccReg(2, 0), pccReg(3, 0), dsiReg(0, 0), dsiReg(1, 0)};
  for (uint64_t pa : at)
    if (!pageVa(pa)) return false;
  for (unsigned c = 0; c < kCtlCount; ++c)
    if (!pageVa(ctlReg(c, 0))) return false;
  for (uint64_t block : ucsc::kBlocks)
    if (!pageVa(block)) return false;
  return true;
}

// --------------------------------------------------------------------------------------------- requests and state
IOService *gService;
IOLock *gLock;
struct Shared {
  bool wake = false;
  pcc::NightShift nightShift;
  bool nightShiftDirty = false, modeSet = false, displayWake = false;
  uint32_t nightMatrixCalls = 0, nightCorrectionCalls = 0;
  uint32_t panelCalls = 0;
  int panelWant = -1;   // -1 nothing new, 0 off, 1 on
  panel::RequestGate panelGate;
  uint64_t panelDeadline = 0;
  bool panelBusy = false, panelDone = false;
  IOReturn panelResult = kIOReturnNotReady;
#if SM8750_DPU_COMMAND_PANEL
  uint32_t level = kBrightnessDefault;      // the brightness wanted, and whether the display is to be lit at all
  bool lit = true;
  uint32_t lightAsked = 0, lightDone = 0;   // requests so far, and the last one the panel follows
  bool lightOk = false;
#endif
} gS;

// Worker and platform actions share panel state under the display power lock.
LivePath gPath;
bool gAsleep;       // command panel asleep, or video panel retained for a gesture
bool gPanelBroken, gPanelUnsafe;
bool gPccBroken;
uint32_t gSleeps, gPccApplies, gPccFailures;
bool gNightShiftOn;   // the last change left the UCSC's matrix on
pcc::PanelPcc gNightShiftBase, gNightShiftLast;

sm8750display::Follow gDisplayFollow;   // NativeGopDisplay's sm8750-display-power
sleep_scanout::State gSleepState;       // .stopped: system sleep stopped the panel's scanout

// The internal display off: a command-mode panel's worker turns it off, a video-mode panel is off when NativeGopDisplay says so.
bool displayOff() { return kPanelCommand ? gAsleep : gDisplayFollow.dark(); }

// Whether the panel's frames are read from the DRAM.
bool panelScans() { return !gSleepState.stopped && (!kPanelCommand || !gAsleep); }

// The DRAM first, then what fetches from it.
void beforeScanout()
{
  scanoutBandwidth(true);
  if (const int status = sm8750_bandwidth_settle()) note("scanout: no DRAM bandwidth vote (rpmh %d)", status);
}

void publish()
{
  scanoutBandwidth(panelScans());
  if (gA.panel) gService->setProperty("sm8750-dpu-panel", !displayPowered() || gPanelUnsafe ? "fault" : gAsleep ? "asleep" : "awake");
}

void nightShiftUpdate(bool replay, const char *why);

// --------------------------------------------------------------------------------------------------------- Night Shift
// Caller holds the flip transaction lock through the PCC latch.
void nightShiftUpdateLocked(bool replay, const char *why)
{
  if (gPccBroken || gAsleep || displayOff()) return;
  IOLockLock(gLock);
  const pcc::NightShift state = gS.nightShift;
  IOLockUnlock(gLock);
  const pcc::PanelPcc wanted = pcc::nightShiftPrograms(gNightShiftBase, state);
  const bool changed = !pcc::same(wanted, gNightShiftLast);
  if (!replay && !changed) return;

  const LivePath path = readPath(gIo, gA.ahbVote == 1);
  const pcc::NightShiftApply update = pcc::updateNightShift(gIo, path, wanted, gNightShiftLast, replay);
  if (!update.attempted) {
    note("night shift: %s deferred (path %s, DSPP mask %x)", why, path.why, path.dspps);
    return;
  }

  const pcc::Apply &a = update.result;
  ++gPccApplies;
  if (a.ok) {
    unsigned enMask = 0;
    for (unsigned d = 0; d < kDsppCount; ++d) enMask |= (a.enable[d] & 1u) << d;
    if (changed) {
      const uint32_t (&w)[kUcscWords] = update.pipes.readback;
      const bool on = w[0] & ucsc::kOn;
      char line[96];
      snprintf(line, sizeof line, "%08x %08x %08x %08x %08x %08x %08x", w[0], w[1], w[2], w[3], w[4], w[5], w[6]);
      gService->setProperty("sm8750-dpu-night-shift-ucsc", line);
      // True Tone fades in hundreds of steps: only the switch between on and off is worth a line.
      if (on != gNightShiftOn)
        note("night shift: UCSC read back apply %u, %s, pipe flush %08x, PCC en %x, %d us; %s", gPccApplies, why, update.pipes.flush,
             enMask, a.latchUs, line);
      gNightShiftOn = on;
    } else if (replay) {
      note("night shift: %s, %s; pipe flush %08x, dspps %x read back (en %x), one CTL flush latched in %d us, apply %u",
           why, state.neutral() ? "base" : "matrix and correction", update.pipes.flush, a.dspps, enMask, a.latchUs, gPccApplies);
    }
  } else {
    ++gPccFailures;
    gPccBroken = !update.restored || gPccFailures >= 3;
    note("night shift: %s failed: %s; previous colour restore %s%s", why, a.why, update.restored ? "verified" : "failed",
         gPccBroken ? "; disabled for this boot" : "");
  }
}

void nightShiftUpdate(bool replay, const char *why)
{
  IOLock *flipLock = flipTransactionLock();
  if (!flipLock) {
    note("night shift: %s deferred, no CTL lock", why);
    return;
  }
  IOLockLock(flipLock);
  nightShiftUpdateLocked(replay, why);
  IOLockUnlock(flipLock);
}

// ------------------------------------------------------------------------------------------------------------- the panel
#if SM8750_DPU_COMMAND_PANEL
constinit panel::CommandPanel<KernelIo, PanelLink> gPanel(gIo, gLink);
int64_t gLevelShown = -1;   // the last level the panel took, -1 when it may show another

bool told(const char *what, const char *why)
{
  note("panel: %s: %s", what, why ? why : "ok");
  return !why;
}

bool panelSleep()
{
  if (gAsleep) return false;
  flipPanelBegin();
  told("off (DCS 28, 10)", gPanel.off());
  gAsleep = gPanel.isOff;
  gSleeps += gAsleep;
  flipPanelEnd(gAsleep);
  publish();
  return gAsleep;
}

bool panelWake()
{
  if (!displayPowered()) return false;
  if (!gAsleep) return true;
  beforeScanout();
  told("on (DCS 11, a frame, 29)", gPanel.on());
  gAsleep = false;
  gLevelShown = -1;
  flipPanelEnd(false);
  publish();
  return true;
}

// The brightness last asked for, once the panel is awake; asleep, the wake's own request brings it.
void lightUpdate()
{
  IOLockLock(gLock);
  const uint32_t asked = gS.lightAsked, level = gS.lit ? gS.level : 0;
  IOLockUnlock(gLock);
  bool ok = true;
  if (!gAsleep && gLevelShown != level) {
    const char *why = gPanel.setBrightness(level);
    ok = !why;
    gLevelShown = ok ? level : -1;
    if (why) told("brightness", why);
    else backlightPublish(level);
  }
  IOLockLock(gLock);
  gS.lightDone = asked;
  gS.lightOk = ok;
  IOLockWakeup(gLock, &gS.lightDone, false);
  IOLockUnlock(gLock);
}

uint32_t framesIn(uint32_t ms)
{
  const uint32_t first = gIo.rd(command::kTearPointer) >> 16;
  IOSleep(ms);
  return uint16_t((gIo.rd(command::kTearPointer) >> 16) - first);
}

void panelStart()
{
  const char *why = gPanel.identify();
  const uint8_t *id = gPanel.identity;
  static_assert(sizeof gPanel.identity == 4, "the line below");
  note("panel: registers %02x %02x %02x %02x read %02x %02x %02x %02x: %s", kPanelIdentity[0].reg, kPanelIdentity[1].reg,
       kPanelIdentity[2].reg, kPanelIdentity[3].reg, id[0], id[1], id[2], id[3],
       why ? why : gPanel.known ? "the board's panel" : "another panel: no refresh rate commands");
  if (gPanel.known) {
    const uint32_t before = framesIn(1000);
    told("refresh", gPanel.setMode(0));
    note("panel: %u Hz: %u frames of its own in 1 s, %u before", kModes[0].hz, framesIn(1000), before);
  }
  lightUpdate();
  backlightStart(gService, kBrightnessDefault);
}
#endif

// ------------------------------------------------------------------------------------------------------------- the worker
#if !SM8750_DPU_COMMAND_PANEL
bool changePanel(bool on, uint64_t deadline);
#endif

void serve()
{
  uint64_t nextAlive = nowMs() + 600000;
  uint32_t publishedMatrices = 0, publishedCorrections = 0;
  for (;;) {
    IOLockLock(gLock);
    uint64_t due = nextAlive;
    if (!gS.wake) {
      const uint64_t now = nowMs();
      if (due > now) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(uint32_t(due - now), kMillisecondScale, &deadline);
        IOLockSleepDeadline(gLock, &gS, deadline, THREAD_UNINT);
      }
    }
    while (gS.panelGate.blocked) IOLockSleep(gLock, &gS, THREAD_UNINT);
    gS.wake = false;
    const int want = gS.panelWant;
#if !SM8750_DPU_COMMAND_PANEL
    const uint64_t panelDeadline = gS.panelDeadline;
    gS.panelGate.inFlight = true;
#endif
    gS.panelWant = -1;
    const bool nightShiftDirty = gS.nightShiftDirty, modeSet = gS.modeSet, displayWake = gS.displayWake;
    const uint32_t nightMatrices = gS.nightMatrixCalls, nightCorrections = gS.nightCorrectionCalls;
    gS.nightShiftDirty = gS.modeSet = gS.displayWake = false;
    IOLockUnlock(gLock);
    displayPowerTake();
    // The panel first, then the colour, so that the display comes back with it, then the answer to the waiting copy thread.
    bool panelOk = true;
#if SM8750_DPU_COMMAND_PANEL
    if (want >= 0) panelOk = want ? panelWake() : gAsleep || panelSleep();
    lightUpdate();
#else
    if (want >= 0) panelOk = changePanel(want, panelDeadline);
#endif
    if (gA.nightShift && displayPowered() && !gPanelUnsafe) {
      const bool replayWake = (want == 1 && panelOk) || displayWake;
      if (replayWake || modeSet || nightShiftDirty)
        nightShiftUpdate(replayWake || modeSet, replayWake ? "display wake" : modeSet ? "display mode set" : "colour update");
      if (nightMatrices != publishedMatrices) {
        gService->setProperty("sm8750-dpu-night-shift-matrix-calls", nightMatrices, 32);
        publishedMatrices = nightMatrices;
      }
      if (nightCorrections != publishedCorrections) {
        gService->setProperty("sm8750-dpu-night-shift-correction-calls", nightCorrections, 32);
        publishedCorrections = nightCorrections;
      }
    }
    if (want >= 0 && gA.panel) {
      IOLockLock(gLock);
      const bool undoLateSleep = gS.panelGate.undoLateSleep(want, gAsleep);
      if (want && !panelOk) gS.panelGate.latchFallback();
      if (!gS.panelGate.fallback) {
        gS.panelGate.ready = !gPanelBroken;
        gS.panelGate.wakePending = gPanelBroken && !want;
      }
      // Only a physical sleep (or an incomplete restore) requires a matching video wake.
      const bool blankOnly = !kPanelCommand && !want && !gAsleep && !gPanelUnsafe;
      gS.panelResult = blankOnly ? kIOReturnNotReady : panelOk ? kIOReturnSuccess : kIOReturnIOError;
      gS.panelDone = true;
      IOLockWakeup(gLock, &gS.panelDone, false);
      IOLockUnlock(gLock);
      if (undoLateSleep) {
        // The copy worker is already on backlight-only power. Restore a late sleep on this worker.
        note("panel: sleep finished after its reply deadline; attempting one wake");
#if SM8750_DPU_COMMAND_PANEL
        panelWake();
#else
        uint64_t deadline;
        clock_interval_to_deadline(panel::kPanelReplyTimeoutMs, kMillisecondScale, &deadline);
        changePanel(true, deadline);
#endif
      }
    }
    const bool asleep = gAsleep;
    displayPowerGive();
#if !SM8750_DPU_COMMAND_PANEL
    IOLockLock(gLock);
    void *ref = gS.panelGate.complete();
    if (gS.panelGate.fallback) IOLockWakeup(gLock, &gS.panelGate, false);
    IOLockUnlock(gLock);
    if (ref) acknowledgeSleepWakeNotification(ref);
#endif
    if (nowMs() >= nextAlive) {
      nextAlive = nowMs() + 600000;
      IOLockLock(gLock);
      const uint32_t mc = gS.nightMatrixCalls, pc = gS.panelCalls;
      IOLockUnlock(gLock);
      note("slices: alive: pcc %u applies (%u failed, %u matrix calls); panel %s (%u sleeps, %u calls); %llu loads %llu stores "
           "%u refused %u map failures", gPccApplies, gPccFailures, mc,
           asleep ? "asleep" : "awake", gSleeps, pc, (unsigned long long)gLoads, (unsigned long long)gStores, gRefused, gMapFailures);
    }
  }
}

void worker(void *, wait_result_t)
{
  thread_set_thread_name(current_thread(), "sm8750-dpu-slices");
  sm8750_dpu_slices_stage = 1;
  // The survey first (<= 120 s): its stages 1..5; B1b (sm8750-dpu=2) goes on with 6..8 (negative when a flip step failed: not ours).
  const int readyStage = gA.panel && gA.level >= 2 ? 8 : 5;
  for (unsigned i = 0; i < 1200 && sm8750_dpu_stage >= 0 && sm8750_dpu_stage < readyStage; ++i) IOSleep(100);
  if ((sm8750_dpu_stage >= 0 && sm8750_dpu_stage < readyStage) || (sm8750_dpu_stage < 0 && sm8750_dpu_stage > -6)) {
    sm8750_dpu_slices_stage = -1;
    note("slices: off: the survey failed at stage %d", -sm8750_dpu_stage);
    return;
  }
  sm8750_dpu_slices_stage = 2;
  if (!premap()) {
    sm8750_dpu_slices_stage = -2;
    note("slices: off: a register page did not map (%u mapped)", gPageCount);
    return;
  }
  const LivePath p = readPath(gIo, gA.ahbVote == 1);
  note("slices: path: %s; ctl%d (top %08x intf %x master %x) lms %02x dspps %x; intf1 en %x status %x frame %u, intf2 en %x status %x "
       "frame %u",
       p.why, p.ctl, p.ctlTop, p.intfActive, p.intfMaster, p.lms, p.dspps, p.link[0].en, p.link[0].status, p.link[0].frame,
       p.link[1].en, p.link[1].status, p.link[1].frame);
  if (!p.ok) {
    sm8750_dpu_slices_stage = -2;
    note("slices: off: %s (nothing written)", p.why);
    return;
  }
  gPath = p;
  if (gA.nightShift) {
    gPccBroken = !pcc::capturePanelPcc(gIo, gPath, gNightShiftBase);
    gNightShiftLast = gNightShiftBase;
    gService->setProperty("sm8750-dpu-night-shift-matrix-calls", uint64_t(0), 32);
    gService->setProperty("sm8750-dpu-night-shift-correction-calls", uint64_t(0), 32);
    note("night shift: %s (dspps %x, lms %02x)", gPccBroken ? "PCC base unavailable" : "captured base PCC", gPath.dspps, gPath.lms);
  }
#if SM8750_DPU_COMMAND_PANEL
  sm8750_dpu_slices_stage = 5;
  panelStart();
#endif
  sm8750_dpu_slices_stage = 6;
  note("slices: serving (Night Shift %s, panel %s)", gA.nightShift && !gPccBroken ? "on" : "off", gA.panel ? "on" : "off");
  publish();
  IOLockLock(gLock);
  gS.panelGate.ready = gA.panel;
  IOLockUnlock(gLock);
  serve();
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------- the interface
void dpuSlicesReadArgs() { readSliceArgs(); }

bool dpuSlicesWanted()
{
  return gA.wanted();
}

#if SM8750_DPU_COMMAND_PANEL
IOReturn panelLight(bool power, uint32_t value, bool wait)
{
  IOLockLock(gLock);
  if (power) gS.lit = value != 0;
  else gS.level = value;
  const uint32_t mine = ++gS.lightAsked;
  gS.wake = true;
  IOLockWakeup(gLock, &gS, false);
  uint64_t deadline;
  clock_interval_to_deadline(panel::kPanelReplyTimeoutMs, kMillisecondScale, &deadline);
  const auto done = [mine] { return int32_t(gS.lightDone - mine) >= 0; };
  while (wait && !done() && IOLockSleepDeadline(gLock, &gS.lightDone, deadline, THREAD_UNINT) != THREAD_TIMED_OUT) {}
  const IOReturn result = !wait ? kIOReturnSuccess : !done() ? kIOReturnTimeout : gS.lightOk ? kIOReturnSuccess : kIOReturnIOError;
  IOLockUnlock(gLock);
  return result;
}
#endif

namespace {
// ------------------------------------------------------------------------------------------------------------- system sleep
IOMemoryMap *gSleepGcc, *gSleepDispcc, *gSleepIntf;
bool gSleepTook;   // the sleep in progress took the display's power
IOLock *gSleepProbeLock;
uint32_t gWakePending, gDispOnPending, gDispOffPending;
uint32_t gWakeSeq, gDispOnSeq, gDispOffSeq;

IOMemoryMap *sleepMap(uint64_t phys, uint32_t size, bool ro)
{
  IODeviceMemory *m = IODeviceMemory::withRange(phys, size);
  IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache | (ro ? kIOMapReadOnly : 0)) : nullptr;
  if (m) m->release();
  return map;
}

bool sleepClockOpen(const char **why)
{
  if (!gSleepGcc || !gSleepDispcc || !gSleepIntf) {
    if (why) *why = "unmapped";
    return false;
  }
  const auto *gcc = reinterpret_cast<const volatile uint32_t *>(gSleepGcc->getVirtualAddress());
  const auto *cc = reinterpret_cast<const volatile uint32_t *>(gSleepDispcc->getVirtualAddress());
  const sleep_scanout::GateRegs gate{gcc[sleep_scanout::kGccDispAhbOff >> 2], cc[sleep_scanout::kDispccGdscOff >> 2],
                                     cc[sleep_scanout::kDispccAhbOff >> 2], cc[sleep_scanout::kDispccMdpOff >> 2]};
  return sleep_scanout::clockGateOpen(gate, why);
}

uint32_t sleepLoadIntf(uint32_t o) { return reinterpret_cast<volatile uint32_t *>(gSleepIntf->getVirtualAddress())[o >> 2]; }
void sleepStoreIntf(uint32_t o, uint32_t v)
{
  reinterpret_cast<volatile uint32_t *>(gSleepIntf->getVirtualAddress())[o >> 2] = v;
  __asm__ volatile("dsb sy" ::: "memory");
}
void sleepDelay(uint32_t us) { IODelay(us); }

void sleepProbeEnqueue(uint32_t *pending)
{
  if (!gSleepProbeLock) return;
  IOLockLock(gSleepProbeLock);
  ++(*pending);
  IOLockWakeup(gSleepProbeLock, &gSleepProbeLock, false);
  IOLockUnlock(gSleepProbeLock);
}

void sleepProbeMeasure(const char *kind, uint32_t seq)
{
  if (!gSleepIntf) return;
  const auto wait = [](uint32_t ms) {
    displayPowerGive();
    IOSleep(ms);
    displayPowerTake();
  };
  displayPowerTake();
  const auto open = [](const char **why) {
    *why = "no-power";
    return displayPowered() && sleepClockOpen(why);
  };
  const auto m = sleep_scanout::measureRateGate(sleepLoadIntf, wait, nowUs, open, 200u);
  displayPowerGive();
  char body[160];
  sleep_scanout::formatRate(body, sizeof body, m);
  note("display-scan (%s #%u): %s, mode %u Hz", kind, seq, body, flipRefresh());
}

void sleepProbeLoop(void *, wait_result_t)
{
  for (;;) {
    bool wake = false, dispOn = false, dispOff = false;
    IOLockLock(gSleepProbeLock);
    while (!gWakePending && !gDispOnPending && !gDispOffPending)
      IOLockSleep(gSleepProbeLock, &gSleepProbeLock, THREAD_UNINT);
    if (gWakePending) { gWakePending = 0; wake = true; }
    if (gDispOnPending) { gDispOnPending = 0; dispOn = true; }
    if (gDispOffPending) { gDispOffPending = 0; dispOff = true; }
    IOLockUnlock(gSleepProbeLock);
    if (wake) sleepProbeMeasure("wake", ++gWakeSeq);
    if (dispOn) sleepProbeMeasure("display-on", ++gDispOnSeq);
    if (dispOff) sleepProbeMeasure("display-off", ++gDispOffSeq);
  }
}

// ------------------------------------------------------------------------------------------- the cold path (DpuCold.h)
// In a system sleep CX collapses and takes the display's power with it, whatever is voted for. So the display powers down before every
// sleep, and a sleep it cannot power down for is cancelled. At wake, MMCX confirmed by a completed ACTIVE vote, it is rebuilt before the
// engines start. All of it on the platform action's thread, spinning (IODelay), on this section's own maps, made at start. A rebuild
// that fails leaves the display dark for the boot. Nothing is loaded from a display block the rebuild did not power (the gate is read
// first).
constexpr uint32_t kExternalDownMs = 1000;   // an external display's link, taken down in an ordinary sleep before this is asked
constexpr uint32_t kVrmEnable = 0x4;           // qcom-rpmh-regulator.c RPMH_REGULATOR_REG_ENABLE
constexpr uint32_t kRpmhActive = 0, kRpmhSleep = 2;
constexpr uint32_t kMmTagDisplay = 0x44495350u;   // "DISP"
// NOM_L1, what the MDP clock's highest rate, 575 MHz, needs (the level the other clients' display floor names).
constexpr uint32_t kMmcxNeed = 0x140;

struct ColdRegion {
  uint64_t pa;
  uint32_t size;
  IOMemoryMap *map;
  uintptr_t va;
};
// GCC's display branches, DISPCC, MDSS top through both DSI PHYs (0xae00000-0xae98000), VBIF, then the panel's pins (coldInit).
constexpr unsigned kColdBlocks = 4;
ColdRegion gColdRegions[kColdBlocks + cold::kPinCount] = {
  {kGcc + 0x27000, 0x1000, nullptr, 0},
  {kDispCc, 0x10000, nullptr, 0},
  {kMdss, 0x98000, nullptr, 0},
  {kVbif, 0x1000, nullptr, 0},
};
const char *gColdWhy = "";             // why this board's display cannot be powered down
bool gColdDown;                        // the wake rebuilds the display, from gColdReached
cold::Stage gColdReached;
bool gColdSleepVote;                   // MMCX's SLEEP vote is 0 for this sleep
cold::Snapshot *gColdSnap;             // null with gColdWhy
Sm8750CmdDbArc gColdMmcx;
uint32_t gColdLdo;                      // the panel's vddio VRM (board.toml [display.panel.power] vddio)
Sm8750MmVotes gColdVotes;
uint32_t gColdMisses, gColdRefused;

struct ColdIo {
  uintptr_t va(uint64_t pa) const
  {
    for (const ColdRegion &r : gColdRegions)
      if (r.va && pa >= r.pa && pa - r.pa < r.size) return r.va + uintptr_t(pa - r.pa);
    return 0;
  }
  uint32_t rd(uint64_t pa)
  {
    const uintptr_t a = pa & 3u ? 0 : va(pa);
    if (!a) {
      ++gColdMisses;
      return 0xffffffffu;
    }
    return rd32(a);
  }
  bool wr(uint64_t pa, uint32_t v)
  {
    if (!cold::storeAllowed(pa)) {
      if (++gColdRefused <= 4) note("cold: REFUSED store %#llx = %08x (not the cold path's)", (unsigned long long)pa, v);
      return false;
    }
    const uintptr_t a = va(pa);
    if (!a) {
      ++gColdMisses;
      return false;
    }
    wr32(a, v);
    return true;
  }
  void delayUs(uint32_t us) { IODelay(us); }
  void sleepMs(uint32_t ms) { IODelay(1000 * ms); }   // the platform actions' thread: spin
  uint64_t nowUs() { return ::nowUs(); }
  uintptr_t irqOff() { return uintptr_t(ml_set_interrupts_enabled(FALSE)); }
  void irqRestore(uintptr_t s) { ml_set_interrupts_enabled(boolean_t(s)); }
  // The panel's vddio: its VRM's enable from apps DRV-2, completed (Linux's regulator_enable / _disable of the RPMh LDO).
  bool vddio(bool on)
  {
    const sm8750_rpmh_cmd c = {gColdLdo + kVrmEnable, on ? 1u : 0u, 1u};
    return gColdLdo && sm8750_rpmh_write_batch(kRpmhActive, &c, 1) == 0;
  }
} gColdIo;

uint32_t coldMmAddress(void *, unsigned r) { return r == SM8750_MM_MMCX ? gColdMmcx.addr : 0; }
int coldMmLevel(void *, unsigned r, uint32_t vlvl, uint32_t *hlvl) { return r == SM8750_MM_MMCX ? sm8750_cmd_db_level(&gColdMmcx, vlvl, hlvl) : -3; }
int coldMmSend(void *, const Sm8750MmCmd *cmds, unsigned n)
{
  sm8750_rpmh_cmd c[SM8750_MM_RESOURCES];
  for (unsigned i = 0; i < n && i < SM8750_MM_RESOURCES; ++i) c[i] = {cmds[i].addr, cmds[i].data, 1u};
  return n && n <= SM8750_MM_RESOURCES && sm8750_rpmh_write_batch(kRpmhActive, c, n) == 0 ? 0 : -5;
}
void coldMmSleep(void *, uint32_t ms) { IODelay(1000 * ms); }
void coldMmReport(void *, uint32_t event, uint32_t a, uint32_t b)
{
  if (event == Sm8750MmLockBusy) note("cold: the shared vote lock stayed held by %#x for %u ms", a, b);
  else if (event == Sm8750MmLockLost) note("cold: the shared vote lock was found held by %#x when given back", a);
}
const Sm8750MmVotesOps gColdMmOps = {nullptr, coldMmAddress, coldMmLevel, coldMmSend, coldMmSleep, coldMmReport};

// Under the shared vote lock (then DRV-2's, inside the write): at entry MMCX's SLEEP vote 0, unless another client needs MMCX; at
// wake the level DRV-2 holds sent ACTIVE and completed, and set as its SLEEP vote again.
int coldMmcx(bool sleepOff, uint32_t *held)
{
  if (int rc = sm8750_mm_lock(&gColdVotes)) return rc;
  int rc = Sm8750MmOk;
  *held = sm8750_mm_load(&sm8750_mm_votes[sm8750_mm_sent_index(SM8750_MM_MMCX)]);
  if (!(sm8750_mm_load(&sm8750_mm_votes[SM8750_MM_SENT_VALID]) & (1u << SM8750_MM_MMCX))) {
    rc = Sm8750MmNoLevel;   // never voted through the cache: a SLEEP vote would not be flushed against a wake one
  } else if (sleepOff) {
    const sm8750_rpmh_cmd c = {gColdMmcx.addr, 0, 0};
    if (sm8750_mm_holders(&gColdVotes, SM8750_MM_MMCX) & ~(1u << SM8750_MM_DISPLAY)) rc = Sm8750MmBusy;
    else if (sm8750_rpmh_write_batch(kRpmhSleep, &c, 1)) rc = Sm8750MmSend;
  } else {
    const sm8750_rpmh_cmd c = {gColdMmcx.addr, *held, 1u};
    if (sm8750_rpmh_write_batch(kRpmhActive, &c, 1) || sm8750_rpmh_write_batch(kRpmhSleep, &c, 1)) rc = Sm8750MmSend;
  }
  sm8750_mm_unlock(&gColdVotes);
  return rc;
}

// What the DISPCC PLLs read (at start, or a refused capture's): which PLL the MDP and AHB sources take, and each PLL's words.
void coldCcNote(const char *tag)
{
  static const char *const kSource[] = {"pll0", "pll1", "xo", "no parent of its map"};
  const cold::Snapshot &s = *gColdSnap;
  note("%s: DISPCC mdp source cfg %08x (%s), ahb source cfg %08x (%s): PLLs in use%s%s%s", tag, s.rcgCfg[cold::kRcgMdp],
       kSource[cold::ccPllOf(true, s.rcgCfg[cold::kRcgMdp])], s.rcgCfg[cold::kRcgAhb],
       kSource[cold::ccPllOf(false, s.rcgCfg[cold::kRcgAhb])], s.ccUse & 1u ? " pll0" : "", s.ccUse & 2u ? " pll1" : "",
       s.ccUse ? "" : " none");
  for (unsigned p = 0; p < 2; ++p) {
    const uint32_t *w = s.pll[p];   // cold::kPllWords' order: L, ALPHA, CONFIG_CTL, _U, _U1, USER_CTL, _U, TEST_CTL, _U
    note("%s: DISPCC pll%u (%s, %s): mode %08x opmode %08x user %08x %08x l %08x alpha %08x config %08x %08x %08x test %08x %08x",
         tag, p, s.ccUse & (1u << p) ? "in use" : "unused", cold::pllRunning(s.ccMode[p], s.ccOpmode[p]) ? "running" : "not running",
         s.ccMode[p], s.ccOpmode[p], w[5], w[6], w[0], w[1], w[2], w[3], w[4], w[7], w[8]);
  }
}

// cmd-db's two resources, and the display's MMCX need.
const char *coldRails()
{
  uint8_t *db = sm8750CmdDbCopy();
  const char *why = db ? nullptr : "cmd-db could not be read";
  if (db) {
    Sm8750CmdDbEntry vddio = {};
    if (cold::kVddio && sm8750_cmd_db_find(db, cold::kVddio, Sm8750CmdDbSlaveVrm, &vddio)) why = "cmd-db has no panel vddio";
    if (sm8750_cmd_db_arc(db, "mmcx.lvl", &gColdMmcx)) why = "cmd-db has no mmcx.lvl";
    gColdLdo = vddio.addr;
    sm8750CmdDbFree(db);
  }
  if (!gColdMmcx.addr) return why;
  gColdVotes.words = sm8750_mm_votes;
  gColdVotes.lock = &sm8750_mm_votes_owner;
  gColdVotes.tag = kMmTagDisplay;
  gColdVotes.client = SM8750_MM_DISPLAY;
  gColdVotes.floor[SM8750_MM_MMCX] = kMmcxNeed;
  gColdVotes.ops = &gColdMmOps;
  const uint32_t need[SM8750_MM_RESOURCES] = {0, kMmcxNeed, 0};
  const int rc = sm8750_mm_votes_update(&gColdVotes, 1u << SM8750_MM_MMCX, need);
  note("cold: the display's MMCX need %#x: %s, hlvl %u, %u command(s) sent", kMmcxNeed, rc ? "FAILED" : "ok",
       gColdVotes.level[SM8750_MM_MMCX], gColdVotes.count);
  return rc ? "the display's MMCX vote failed" : why;
}

// At start, with interrupts on.
void coldInit()
{
  const char *why = coldRails();
  for (unsigned i = 0; i < cold::kPinCount; ++i) {
    gColdRegions[kColdBlocks + i].pa = cold::pinCfg(cold::kPins[i]);
    gColdRegions[kColdBlocks + i].size = 0x1000;
  }
  for (ColdRegion &r : gColdRegions) {
    IODeviceMemory *m = IODeviceMemory::withRange(r.pa, r.size);
    r.map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (m) m->release();
    if (!r.map) why = "a display region could not be mapped";
    else r.va = uintptr_t(r.map->getVirtualAddress());
  }
  gColdSnap = why ? nullptr : static_cast<cold::Snapshot *>(IOMallocZero(sizeof(cold::Snapshot)));
  if (!why && !gColdSnap) why = "no memory for the capture";
  gService->setProperty("sm8750-dpu-power-down", why ? why : "ready");
  if (why) {
    gColdWhy = why;
    note("cold: the display cannot be powered down (%s): every system sleep will be cancelled", why);
    return;
  }
  note("cold: vddio %s at %#x, mmcx.lvl at %#x (%u levels)", cold::kVddio ? cold::kVddio : "kept", gColdLdo, gColdMmcx.addr,
       gColdMmcx.count);
  // The PLLs a power-off stops, as the boot left them (loads only: DISPCC is in MMCX, up while the display runs).
  cold::readCcPlls(gColdIo, *gColdSnap);
  coldCcNote("cold");
}

// Sleep entry, both engines stopped (the gate was open for that). False with *why when the display did not power down; what it took down
// until then the wake brings back.
bool coldSleep(unsigned seq, const char **why)
{
  gColdSleepVote = gColdDown = false;
  if (!gColdSnap) return *why = gColdWhy, false;
  const cold::Snapshot &s = *gColdSnap;
  // Retention already captured the running hosts, before disabling video and sending sleep-in.
  const bool retained = !kPanelCommand && gAsleep;
  if (!retained && !cold::capture(gColdIo, *gColdSnap, why)) {
    char tag[16];
    snprintf(tag, sizeof tag, "cold #%u", seq);
    if (s.ccRead) coldCcNote(tag);
    return false;
  }
  gColdSnap->setUcsc(gNightShiftLast.ucsc);
  const cold::Report off = cold::powerOff(gColdIo, s, retained);
  gColdDown = true;
  gColdReached = off.reached;
  if (!off.ok) {
    note("cold #%u: off FAILED at %s (%s; DCS %02x: %s, %u stores)", seq, off.step, off.failed, off.lastDcs, off.dcsWhy, off.stores);
    return *why = off.failed, false;
  }
  uint32_t held = 0;
  const int rc = coldMmcx(true, &held);
  gColdSleepVote = rc == Sm8750MmOk;
  note("cold #%u: off in %llu ms (%u stores, DCS %u, DISPCC PLLs%s%s%s); MMCX sleep vote %s%u)", seq, (unsigned long long)(off.us / 1000),
       off.stores, off.dcsSent, s.ccUse & 1u ? " pll0" : "", s.ccUse & 2u ? " pll1" : "", s.ccUse ? "" : " none",
       rc == Sm8750MmOk ? "0 (held level " : rc == Sm8750MmBusy ? "kept: another client needs it (" : "kept: FAILED (", held);
  return true;
}

// A rebuilt link's hosts: TEST_PATTERN_GEN_CTRL as their power-on left it; the boot chain's words outside Linux's that the power-on
// had changed (power-on value -> the value written back); the configuration words that still read otherwise than at sleep entry.
void coldDsiNote(unsigned seq, const cold::Report &on)
{
  const auto list = [](char *out, size_t size, const cold::Report::Diff *d, unsigned n) {
    size_t at = 0;
    out[0] = 0;
    for (unsigned k = 0; k < n && at < size; ++k)
      at += size_t(snprintf(out + at, size - at, "%s dsi%u+%03x %08x->%08x", k ? "," : ":", d[k].link, d[k].off, d[k].was, d[k].now));
  };
  char reset[12 * 30 + 1], differ[4 * 30 + 1];
  list(reset, sizeof reset, on.reset, on.resets);
  list(differ, sizeof differ, on.diff, on.diffs);
  note("cold #%u: DSI hosts rebuilt: test-pattern control at power-on %08x/%08x; %u/%u boot chain words the power-on had "
       "changed, written back%s; %u/%u configuration words read otherwise than at sleep entry%s", seq, on.tpgFound[0],
       on.tpgFound[1], on.resetDiffer[0], on.resetDiffer[1], reset, on.dsiDiffer[0], on.dsiDiffer[1], differ);
}

// Wake, before the engines start: true when the display is powered and they may.
bool coldWake(unsigned seq, bool *rebuilt)
{
  *rebuilt = false;
  if (gColdMmcx.addr) {
    uint32_t held = 0;
    const int rc = coldMmcx(false, &held);
    if (rc && (rc != Sm8750MmNoLevel || gColdSleepVote)) {
      note("cold #%u: MMCX's ACTIVE vote (hlvl %u) did not complete (%d): the display is not touched", seq, held, rc);
      return false;
    }
    gColdSleepVote = false;
  }
  if (gColdDown) {
    const cold::Report on = cold::powerOn(gColdIo, *gColdSnap, gColdReached);
    if (on.dsiChecked) coldDsiNote(seq, on);
    if (!on.ok) {
      note("cold #%u: on FAILED at %s (%s; DCS %02x: %s, %u sent) after %llu ms: the display stays dark", seq, on.step, on.failed,
           on.lastDcs, on.dcsWhy, on.dcsSent, (unsigned long long)(on.us / 1000));
      return false;
    }
    note("cold #%u: on in %llu ms (%u stores, DCS %u)", seq, (unsigned long long)(on.us / 1000), on.stores, on.dcsSent);
    *rebuilt = gColdReached == cold::kMdssOff;
    gColdDown = false;
  }
  const char *why = "";
  if (sleepClockOpen(&why)) return true;
  note("cold #%u: the display clocks are not open (%s): the engines stay stopped, the display dark", seq, why);
  return false;
}

#if !SM8750_DPU_COMMAND_PANEL
// Same capture, maps, timing gates and board commands on either path. Only
// the worker can sleep for the panel delays. Platform actions must spin.
struct PanelIo : ColdIo {
  void sleepMs(uint32_t ms) { IOSleep(ms); }
} gPanelIo;

bool retainPanel()
{
  if (externalHeld()) return false;
  const char *why = "";
  if (!sleepClockOpen(&why)) return false;
  const LivePath live = readPath(gIo, gA.ahbVote == 1);
  if (!live.ok || live.ctl != gPath.ctl) return false;
  const auto stop = sleep_scanout::stop(sleepLoadIntf, sleepStoreIntf, sleepDelay, true, why, gSleepState);
  if (!stop.ok) return false;
  if (cold::capture(gPanelIo, *gColdSnap, &why)) {
    const auto off = cold::retain(gPanelIo, *gColdSnap);
    if (off.ok) {
      gAsleep = true;
      ++gSleeps;
      return true;
    }
    // Only hosts changed. Undo any DCS that got through without pulsing the shared reset.
    const auto undo = cold::powerOn(gPanelIo, *gColdSnap, off.reached);
    gPanelBroken = true;
    if (!undo.ok) {
      gPanelUnsafe = true;
      note("panel: retained entry failed (%s), restore failed (%s)", off.failed, undo.failed);
      return false;
    }
    why = off.failed;
  }
  const auto back = sleep_scanout::start(sleepLoadIntf, sleepStoreIntf, sleepDelay, gSleepState);
  if (!back.ok) gPanelBroken = gPanelUnsafe = true;
  note("panel: could not retain (%s), scanout %s", why, back.why);
  return false;
}

bool wakePanel()
{
  const char *why = "";
  if (!sleepClockOpen(&why)) return false;
  beforeScanout();
  const auto on = cold::wakeRetained(gPanelIo, *gColdSnap);
  if (!on.ok) {
    note("panel: wake failed at %s (%s)", on.step, on.failed);
    return false;
  }
  gAsleep = false;
  if (!sleep_scanout::start(sleepLoadIntf, sleepStoreIntf, sleepDelay, gSleepState).ok) return false;
  const LivePath live = readPath(gIo, gA.ahbVote == 1);
  if (!live.ok) return false;
  gPath = live;
  return true;
}

IONotifier *gPanelSleepNotifier;
// The worker must obtain the last SPI acknowledgement from the same instance that sent 0x13.
IOService *gPanelTouch;

bool changePanel(bool on, uint64_t deadline)
{
  if (gPanelUnsafe || !displayPowered()) {
    OSSafeReleaseNULL(gPanelTouch);
    return false;
  }
  if (!on && gAsleep) return true;
  // No request lock or flip transaction across a call to the SPI worker.
  auto ask = [&](const char *name) {
    return gPanelTouch && gPanelTouch->callPlatformFunction(name, false, reinterpret_cast<void *>(uintptr_t(deadline)),
                                                           nullptr, nullptr, nullptr) == kIOReturnSuccess;
  };
  if (on) {
    // Platform resume may already have restored the panel after the priority clients parked.
    if (gAsleep) {
      if (!ask("ErhaiTouchEndGesture") || !wakePanel()) gPanelUnsafe = true;
      flipPanelEnd(gPanelUnsafe);
    }
    OSSafeReleaseNULL(gPanelTouch);
    publish();
    return !gPanelUnsafe;
  }
  if (!gPanelSleepNotifier || !gSleepIntf || !gColdSnap || gSleepState.stopped ||
      !gDisplayFollow.dark() || mach_absolute_time() >= deadline) return true;
  OSSafeReleaseNULL(gPanelTouch);
  OSDictionary *match = IOService::nameMatching(SM8750_TOUCH_SERVICE);
  gPanelTouch = match ? IOService::copyMatchingService(match) : nullptr;
  OSSafeReleaseNULL(match);
  if (ask("ErhaiTouchPrepareGesture")) {
    flipPanelBegin();
    const bool asleep = mach_absolute_time() < deadline && gDisplayFollow.dark() && retainPanel();
    flipPanelEnd(asleep || gPanelUnsafe);
    if (asleep) ask("ErhaiTouchPanelAsleep");
    else ask("ErhaiTouchEndGesture");
  }
  if (!gAsleep) OSSafeReleaseNULL(gPanelTouch);
  publish();
  return !gPanelUnsafe && !gPanelBroken;
}

// Freeze this worker before IOPlatformSleepAction takes over the stopped engines.
// Neither the frozen hook nor this notification waits for another service.
IOReturn panelSleepInterest(void *, void *, UInt32 type, IOService *, void *arg, vm_size_t)
{
  auto *note = static_cast<IOPowerStateChangeNotification *>(arg);
  IOLockLock(gLock);
  auto &gate = gS.panelGate;
  if (type == kIOMessageSystemWillSleep) {
    const bool cancelOff = gS.panelWant == 0;
    if (gate.block(gS.panelWant, note ? note->powerRef : nullptr) && note)
      note->returnValue = cold::kVideoPanelHandoffUs;
    if (cancelOff) {
      gS.panelResult = kIOReturnNotReady;
      gS.panelDone = true;
      IOLockWakeup(gLock, &gS.panelDone, false);
    }
  } else if (type == kIOMessageSystemWillNotSleep || type == kIOMessageSystemWillPowerOn ||
             type == kIOMessageSystemHasPoweredOn) {
    gate.blocked = false;
    IOLockWakeup(gLock, &gS, false);
    if (gate.fallback) IOLockWakeup(gLock, &gate, false);
  }
  IOLockUnlock(gLock);
  return kIOReturnSuccess;
}
#endif

void onDisplayPower(void *, int st)
{
  if (st == sm8750display::kOn) sleepProbeEnqueue(&gDispOnPending);
  else if (st == sm8750display::kOff) sleepProbeEnqueue(&gDispOffPending);
  if (gA.nightShift && st == sm8750display::kOn) {
    if (IOLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE)) {
      IOLockLock(lock);
      gS.displayWake = gS.wake = true;
      IOLockWakeup(lock, &gS, false);
      IOLockUnlock(lock);
    }
  }
}

void sleepScanoutInit()
{
  if (gA.level < 2) return;
  gSleepGcc = sleepMap(sleep_scanout::kGccDispPage, sleep_scanout::kGccDispPageSize, true);
  gSleepDispcc = sleepMap(sleep_scanout::kDispccPage, sleep_scanout::kDispccPageSize, true);
  gSleepIntf = sleepMap(sleep_scanout::kIntfPage, sleep_scanout::kIntfPageSize, false);
  coldInit();
#if !SM8750_DPU_COMMAND_PANEL
  if (gA.panel && gLock) gPanelSleepNotifier = registerPrioritySleepWakeInterest(panelSleepInterest, gService);
#endif
  if (kPanelCommand) return;   // it has no timing engine to measure, and its worker knows when it is off
  gSleepProbeLock = IOLockAlloc();
  thread_t t = nullptr;
  if (gSleepProbeLock && kernel_thread_start(sleepProbeLoop, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
}

// The display's power taken, its engines stopped and all of it powered down, until the wake on this same thread. macOS turned both displays
// off before; the external one's driver, on a thread of its own, may still be taking its link down.
void sleepScanoutPreSleep()
{
  for (unsigned ms = 0; externalHeld() && ms < kExternalDownMs; ms += 10) IOSleep(10);
  displayPowerTake();
  if (!displayPowered()) return displayPowerGive();   // dark since a wake that failed
  const char *why = !displayOff() ? "the internal display is on" : externalHeld() ? "the external display is on" : nullptr;
  if (gPanelUnsafe) why = "panel state unknown";
  if (!why && (kPanelCommand || !gAsleep)) {
    flipPanelBegin();
    const char *gate = "closed";
    const bool open = sleepClockOpen(&gate);
    const auto out = sleep_scanout::stop(sleepLoadIntf, sleepStoreIntf, sleepDelay, open, gate, gSleepState);
    note("sleep scanout: %s (wrote=%#x st=%#x/%#x f=%u/%u)", out.why, out.wroteMask, out.after.st[0], out.after.st[1], out.after.f[0],
         out.after.f[1]);
    if (!out.ok) {
      flipPanelEnd(gAsleep);
      why = out.why;
    }
  }
  if (why) {
    displayPowerGive();
  } else {
    gSleepTook = true;
    displayPowerSet(false);
    if (coldSleep(gSleepState.seq, &why)) return scanoutBandwidth(false);
  }
  const IOReturn r = sm8750power::cancelSystemSleep("Sm8750Dpu", why);
  note("sleep scanout: the display is not powered down (%s): cancel of the sleep: %#x", why, unsigned(r));
}

void sleepScanoutPostResume()
{
  if (gSleepTook) {
    gSleepTook = false;
    bool rebuilt = false;
    const bool powered = coldWake(gSleepState.seq, &rebuilt);
    if (powered) {
      if (gSleepState.stoppedMask) beforeScanout();
      const auto out = sleep_scanout::start(sleepLoadIntf, sleepStoreIntf, sleepDelay, gSleepState);
      note("sleep scanout: resume %s (wrote=%#x st=%#x/%#x f=%u/%u)", out.why, out.wroteMask, out.after.st[0], out.after.st[1], out.after.f[0], out.after.f[1]);
      if (rebuilt) cold::interruptsOn(gColdIo, *gColdSnap);
      if (!kPanelCommand) {
        gAsleep = false;
        gPanelUnsafe = !out.ok;
      }
      displayPowerSet(true);
      flipPanelEnd(gAsleep || gPanelUnsafe);
    } else {
      note("sleep scanout: resume skipped: the display is not powered");
    }
    publish();
    displayPowerGive();
  }
  sleepProbeEnqueue(&gWakePending);
}
}  // namespace

void dpuSlicesStart(IOService *dpu)
{
  if (!gA.level || gService) return;
  gService = dpu;
  if (dpuSlicesWanted()) {
    if (IOLock *lock = IOLockAlloc()) __atomic_store_n(&gLock, lock, __ATOMIC_RELEASE);
  }
  sleepScanoutInit();
  if (!kPanelCommand && !gDisplayFollow.start(onDisplayPower, nullptr))
    note("sleep scanout: display-power follow unavailable: every system sleep will be cancelled, a wake does not replay the colour");
  if (!dpuSlicesWanted()) return;
  note("slices: night shift=%u panel=%u (these write; the survey above stays read only)", gA.nightShift, unsigned(gA.panel));
  thread_t t = nullptr;
  if (!__atomic_load_n(&gLock, __ATOMIC_ACQUIRE) || kernel_thread_start(worker, nullptr, &t) != KERN_SUCCESS) {
    sm8750_dpu_slices_stage = -1;
    note("slices: FAILED: no lock or no thread; nothing written");
    return;
  }
  thread_deallocate(t);
  if (gA.level < 2) dpu->registerService();   // level 2 publishes the shared service in Sm8750Dpu::start
}

bool dpuSlicesPlatformFunction(const OSSymbol *name, void *p1, void *p2, void *p3, IOReturn *result)
{
  if (name && name->isEqualTo("IOPlatformSleepAction")) { sleepScanoutPreSleep(); *result = kIOReturnSuccess; return true; }
  if (name && name->isEqualTo("IOPlatformWakeAction")) { sleepScanoutPostResume(); *result = kIOReturnSuccess; return true; }
  if (!name) return false;
  if (!gLock) {
    if (!gA.panel || !name->isEqualTo("Sm8750DpuPanel")) return false;
    note("panel: %s refused: panel worker unavailable", p1 ? "wake" : "sleep");
    *result = kIOReturnNotReady;
    return true;
  }
  if (gA.nightShift && name->isEqualTo("Sm8750DpuNightShiftMatrix")) {
    uint64_t raw[9];
    if (!p1) {
      *result = kIOReturnBadArgument;
      return true;
    }
    memcpy(raw, p1, sizeof raw);
    IOLockLock(gLock);
    ++gS.nightMatrixCalls;
    const auto input = gS.nightShift.setMatrix(raw);
    if (input == pcc::NightShift::Input::accepted) gS.nightShiftDirty = true;
    gS.wake = true;
    IOLockWakeup(gLock, &gS, false);
    IOLockUnlock(gLock);
    *result = input == pcc::NightShift::Input::invalid ? kIOReturnBadArgument : kIOReturnSuccess;
    return true;
  }
  if (gA.nightShift && name->isEqualTo("Sm8750DpuNightShiftCorrection")) {
    IOLockLock(gLock);
    ++gS.nightCorrectionCalls;
    gS.nightShift.setCorrection(uint32_t(uintptr_t(p1)));
    gS.nightShiftDirty = gS.wake = true;
    IOLockWakeup(gLock, &gS, false);
    IOLockUnlock(gLock);
    *result = kIOReturnSuccess;
    return true;
  }
  if (gA.nightShift && name->isEqualTo("Sm8750DpuNightShiftModeSet")) {
    IOLockLock(gLock);
    gS.modeSet = gS.wake = true;
    IOLockWakeup(gLock, &gS, false);
    IOLockUnlock(gLock);
    *result = kIOReturnSuccess;
    return true;
  }
  if (gA.panel && name->isEqualTo("Sm8750DpuPanel")) {
    IOLockLock(gLock);
    uint64_t deadline;
    clock_interval_to_deadline(panel::kPanelReplyTimeoutMs, kMillisecondScale, &deadline);
    const uint64_t touchDeadline = deadline;
#if !SM8750_DPU_COMMAND_PANEL
    if (p1) clock_interval_to_deadline(cold::kVideoPanelHandoffUs, kMicrosecondScale, &deadline);
#endif
    if (!kPanelCommand && p1 && gS.panelGate.fallback) {
      // A timed-out sleep can still be inside DCS or its undo. Observe the worker's
      // final state before allowing the backlight on, without dispatching more I/O.
      while (!gS.panelGate.idle() &&
             IOLockSleepDeadline(gLock, &gS.panelGate, deadline, THREAD_UNINT) != THREAD_TIMED_OUT) {}
      *result = gS.panelGate.idle() && displayPowered() && !gPanelUnsafe && !gAsleep && !gSleepState.stopped
                  ? kIOReturnSuccess : kIOReturnNotReady;
    } else if (!gS.panelGate.admit(p1 != nullptr, [](const char *line) { note("%s", line); })) {
      *result = kIOReturnNotReady;
    } else if (gS.panelBusy) {
      *result = kIOReturnBusy;
    } else {
      ++gS.panelCalls;
      gS.panelBusy = true;
      gS.panelDone = false;
      gS.panelWant = p1 ? 1 : 0;
      gS.wake = true;
      IOLockWakeup(gLock, &gS, false);
      gS.panelDeadline = touchDeadline;
      while (!gS.panelDone && IOLockSleepDeadline(gLock, &gS.panelDone, deadline, THREAD_UNINT) != THREAD_TIMED_OUT) {}
      if (gS.panelDone) {
        *result = gS.panelResult;
      } else {
        // Cancel a queued sleep. A wake may already be needed to undo a completed sleep.
        if (p1) gS.panelGate.latchFallback();
        else gS.panelGate.sleepTimedOut(gS.panelWant);
        *result = kIOReturnTimeout;
      }
      gS.panelBusy = false;
    }
    IOLockUnlock(gLock);
    return true;
  }
  return false;
}
