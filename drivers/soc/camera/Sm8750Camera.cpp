// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// Native dual SmartSens camera service and UserClient for SM8750.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <LogLine.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <libkern/libkern.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <PianoPowerContract.h>
#include "CameraPower.h"
#include "CameraStream.h"
#include "CameraRpmh.h"
#include "CameraSurvey.h"
#include "CameraPlan.h"
#include "Sm8750CameraABI.h"
#include "SpmiObserver.h"
#include "CameraReset.h"
#include "CameraLease.h"
#include <Sm8750SmmuLock.h>
extern "C" boolean_t pmap_valid_address(uint64_t);

using namespace sm8750camera;
using pianopower::Window;

extern "C" {
// Post-mortem breadcrumb (also in the console log): the last stage or step reached, negative when it failed there.
volatile int32_t sm8750_camera_stage = 0;
// PianoA830's lock words (Sm8750Rpmh.h, Sm8750GpuPower.c): PianoA830 is listed before this kext and named as a library in
// Sm8750Camera.json, so the KC link resolves both to its one copy (as for PianoWifi, PianoTouch, PianoBluetooth).
extern volatile uint32_t sm8750_gcc_vote_owner;
extern volatile uint32_t sm8750_rpmh_drv2_owner;
// The shared multimedia votes (package/include/PianoMmVotes.h: MXC, MMCX, MM1 with PianoVideo), PianoA830's words too.
extern volatile uint32_t piano_mm_votes_owner;
extern volatile uint32_t piano_mm_votes[32];
// XNU's (osfmk/arm64): the bytes left on the current thread's kernel stack (or the interrupt stack it is on).
vm_offset_t ml_stack_remaining(void);
}
#include <PianoMmVotes.h>

namespace {

constexpr uint32_t kTag = 0x43414d31u;   // camera lock owner tag

struct Args {
  uint32_t level, sensor, rearBus, mclk24, cciKhz, halfUs, pull, blind, hold, stop, cycles, delay;
  uint32_t cc, mclkcc, blocks, qup, spmi, smmu;
  uint32_t votes, mmcxFloor;
  uint32_t frames, pattern, timeoutMs, gain, full;
  uint32_t ae, aeTarget, aeSteps, liveDiagnostics;
};
Args gArgs;
bool gBootDiagnostic;
char gPlanText[160];   // sm8750-camera-plan as given
Plan gPlan;

// Level 5 (the user client, first version: one capture per call; Sm8750CameraABI.h): the request words under gServeLock, the last
// capture's description, and memory type 0 (the last capture's RAW10 frame, kRawCap bytes: the rear's 16 MiB frame buffer's worth).
constexpr uint64_t kRawCap = 16ull << 20;
static_assert(kLiveArenaCap == kRawCap, "two live targets must fit the early DMA reserve");
IOLock *gServeLock;
bool gRequestPending, gRequestDone, gRequestAbandoned, gServing;
IOReturn gRequestResult;
Sm8750CameraCaptureArgs gRequest;
Sm8750CameraFrameInfo gInfo;
IOBufferMemoryDescriptor *gRawMem;
uint8_t *gRawBytes;
bool gKeepFrame;      // the next level-3 frameReady copies the frame into gRawMem
uint64_t gKept;       // the bytes it copied
uint32_t gCaptures;

// gServeLock protects leases, the worker's reference, and PM/start arbitration.
// The DMA target is never mapped to userspace. Each connection gets different
// memory, so a mapping retained after close cannot see a later session.

LiveSlotState gSlotState[kSm8750CameraSlots];
Sm8750CameraLiveFrame gSlots[kSm8750CameraSlots];
Sm8750CameraLiveStatus gLiveStatus;
// Under gServeLock, cleared with gLiveStatus; only the stop line reports them (the ABI's status is unchanged): the frames the
// hardware did not write (liveFrame/livePaced `missing`) and the frames dropped with all three slots taken.
uint64_t gLiveMissed, gLiveSlotFull;
IOBufferMemoryDescriptor *gLiveMemory;
uint64_t gLiveToken;
bool gLiveActive, gLiveStop, gSuspended, gHardwareUnsafe;
uint32_t gVoteWithdrawals;   // gServeLock; only the single camera worker services them
void recordWithdrawals(const StreamResult &r)
{
  if (r.retryMm1) gVoteWithdrawals |= 1u << PIANO_MM_MM1;
  if (r.sensor.retryRails) gVoteWithdrawals |= (1u << PIANO_MM_MXC) | (1u << PIANO_MM_MMCX);
  if (!r.cleanOff && !r.onlyVotesPending) gHardwareUnsafe = true;
}
bool gFrontProbePassed;   // camera worker, under gSequenceLock
uint32_t gLiveSensor;

void cancelLiveLocked()
{
  gLiveStop = true;
  IOLockWakeup(gServeLock, &gLiveStatus, false);
}

bool suspended()
{
  IOLockLock(gServeLock);
  const bool off = gSuspended;
  IOLockUnlock(gServeLock);
  return off;
}

uint32_t bootArg(const char *name, uint32_t fallback)
{
  uint32_t v = fallback;
  if (!PE_parse_boot_argn(name, &v, sizeof v)) v = fallback;
  return v;
}
uint32_t clampArg(uint32_t v, uint32_t lo, uint32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

void readArgs()
{
  gArgs.level = bootArg("sm8750-camera", 0);
  gArgs.sensor = clampArg(bootArg("sm8750-camera-sensor", 3), 1, 3);
  gArgs.rearBus = bootArg("sm8750-camera-rear-bus", 0) ? 1 : 0;
  gArgs.mclk24 = 1; // Both sensor register tables require 24 MHz.
  gArgs.cciKhz = bootArg("sm8750-camera-cci-khz", 400) == 100 ? 100 : 400;
  gArgs.halfUs = clampArg(bootArg("sm8750-camera-i2c-half-us", 5), 2, 50);
  gArgs.pull = bootArg("sm8750-camera-pull", 1) ? 1 : 0;
  gArgs.blind = bootArg("sm8750-camera-blind", 0) ? 1 : 0;
  gArgs.hold = clampArg(bootArg("sm8750-camera-hold", 0), 0, 10000);
  gArgs.stop = bootArg("sm8750-camera-stop", 0);
  gArgs.cycles = clampArg(bootArg("sm8750-camera-cycles", 1), 1, 20);
  gArgs.delay = clampArg(bootArg("sm8750-camera-delay", 0), 0, 600);
  gArgs.cc = bootArg("sm8750-camera-cc", 1);
  gArgs.mclkcc = bootArg("sm8750-camera-mclkcc", 1);
  gArgs.blocks = bootArg("sm8750-camera-blocks", 1);
  gArgs.qup = bootArg("sm8750-camera-qup", 1);
  gArgs.spmi = bootArg("sm8750-camera-spmi", 1);
  gArgs.smmu = bootArg("sm8750-camera-smmu", 1);
  gArgs.votes = bootArg("sm8750-camera-votes", 1) ? 1 : 0;
  gArgs.mmcxFloor = clampArg(bootArg("sm8750-camera-mmcx-floor", kCamMmcxFloor), 0, 0x1000);
  gArgs.frames = clampArg(bootArg("sm8750-camera-frames", 2), 1, 8);
  gArgs.pattern = bootArg("sm8750-camera-pattern", 0) ? 1 : 0;
  gArgs.timeoutMs = clampArg(bootArg("sm8750-camera-timeout-ms", 3000), 500, 10000);
  gArgs.gain = clampArg(bootArg("sm8750-camera-gain", 1024), 1024, 16384);
  gArgs.full = bootArg("sm8750-camera-full", 0) != 0;
  gArgs.ae = bootArg("sm8750-camera-ae", 1) ? 1 : 0;   // level 3: the exposure loop for the scene (CameraStream.h)
  gArgs.aeTarget = clampArg(bootArg("sm8750-camera-ae-target", 160), 16, 800);
  gArgs.aeSteps = clampArg(bootArg("sm8750-camera-ae-steps", 8), 1, 8);
  gArgs.liveDiagnostics = bootArg("sm8750-camera-live-diagnostics", 0) != 0;
  // sm8750-camera-plan (CameraPlan.h): its level for probe and the power tree; a plan that does not parse leaves level 1 (the survey
  // and the plan's error line, nothing written).
  gPlanText[0] = 0;
  if (PE_parse_boot_arg_str("sm8750-camera-plan", gPlanText, sizeof gPlanText) && gPlanText[0]) {
    gPlan = parsePlan(gPlanText);
    gArgs.level = gPlan.error ? 1 : gPlan.level > gArgs.level ? gPlan.level : gArgs.level;
  }
}
// One plan item's arguments in place of the image's (CameraPlan.h kPlanItems).
void applyPlanItem(const PlanItem &p)
{
  gArgs.level = p.level;
  gArgs.sensor = p.sensor;
  gArgs.rearBus = p.rearBus;
  gArgs.mclk24 = p.mclk24;
  gArgs.pattern = p.pattern;
  gArgs.frames = p.frames;
  gArgs.stop = p.stop;
}

// ------------------------------------------------------------------------------------------------ the camera thread's stack
// XNU's kernel threads have 16 KiB of stack (KERNEL_STACK_SIZE; the exception vector's check is SP within kstackptr - 0x4000).
// c3rp of 2026-11-13 overflowed it (`Invalid kernel stack pointer (probable overflow)`, then `MACH Reboot`) entering DRV-2's
// 64 KiB mapping at step 201: the sequence's objects were on it. They live in static slots now (gWork below); the least free stack
// seen at a log line or before an IOKit mapping is logged at the end of every run, and a mapping with less than kStackWarn left
// says so first (the line a further overflow would leave in the mailbox).
constexpr vm_offset_t kStackBytes = 16384, kStackWarn = 6144;
thread_t gThread;                    // the camera thread (the only one measured)
vm_offset_t gStackStart, gStackLeast = kStackBytes;
int32_t gStackLeastAt;               // sm8750_camera_stage when the least was seen
bool gStackWarned;
vm_offset_t stackMark()
{
  if (!gThread || current_thread() != gThread) return kStackBytes;
  const vm_offset_t left = ml_stack_remaining();
  if (left < gStackLeast) {
    gStackLeast = left;
    gStackLeastAt = sm8750_camera_stage;
  }
  return left;
}

void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// Before an IOKit mapping or allocation (several KiB of XNU's VM path below the caller): the margin, and a line when it is short.
void stackCheck(const char *what)
{
  const vm_offset_t left = stackMark();
  if (left >= kStackWarn || gStackWarned) return;
  gStackWarned = true;
  note("stack: only %lu bytes of the thread's stack left before %s at step %d (an overflow would follow as a panic)",
       (unsigned long)left, what, sm8750_camera_stage);
}
void reportStack()
{
  note("stack: %lu of %lu bytes free at the thread's start, the least %lu at step %d (logging and IOKit mappings measured)",
       (unsigned long)gStackStart, (unsigned long)kStackBytes, (unsigned long)gStackLeast, gStackLeastAt);
}

void note(const char *fmt, ...)
{
  stackMark();
  va_list ap;
  va_start(ap, fmt);
  erhai_log::vlogf("Sm8750Camera: ", fmt, ap);
  va_end(ap);
}

void stage(int32_t value, const char *what)
{
  sm8750_camera_stage = value;
  note("%s %d: %s", value < 0 ? "FAILED at stage" : "stage", value < 0 ? -value : value, what);
}

inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}
inline void wr32(uintptr_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]" ::"r"(v), "r"(a) : "memory"); }
inline void dsb() { __asm__ volatile("dsb sy" ::: "memory"); }

// ------------------------------------------------------------------------------------------------ MMIO pages, mapped on demand
struct Page {
  uint64_t pa;
  IOMemoryMap *map;
  uintptr_t va;
};
constexpr unsigned kMaxPages = 64;
Page gPages[kMaxPages];
unsigned gPageCount, gMapFailures;
uint64_t gLoads, gStores, gQuietStores;

uintptr_t pageVa(uint64_t pa)
{
  const uint64_t base = pa & ~0xfffull;
  for (unsigned i = 0; i < gPageCount; ++i)
    if (gPages[i].pa == base) return gPages[i].va;
  if (gPageCount == kMaxPages) return 0;
  stackCheck("a register page's mapping");
  IODeviceMemory *m = IODeviceMemory::withRange(base, 0x1000);
  IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  if (!map) return 0;
  gPages[gPageCount] = {base, map, uintptr_t(map->getVirtualAddress())};
  return gPages[gPageCount++].va;
}
uint32_t load(uint64_t pa)
{
  const uintptr_t va = pageVa(pa);
  if (!va) {
    ++gMapFailures;
    return 0xffffffffu;
  }
  ++gLoads;
  return rd32(va + uintptr_t(pa & 0xfff));
}
void store(uint64_t pa, uint32_t v)
{
  const uintptr_t va = pageVa(pa);
  if (!va) {
    ++gMapFailures;
    return;
  }
  wr32(va + uintptr_t(pa & 0xfff), v);
  dsb();
}
void unmapAll()
{
  for (unsigned i = 0; i < gPageCount; ++i) gPages[i].map->release();
  gPageCount = 0;
}
uint32_t loaderRd(void *, uint64_t pa) { return load(pa); }
const Loader gLoader = {nullptr, loaderRd};

// ------------------------------------------------------------------------------------------------------------------- SPMI
struct Region {
  IOMemoryMap *map;
  uintptr_t va;
};
Region gCore, gCnfg, gObsv;
unsigned gSpmiReads;

bool mapRegion(Region &r, uint64_t pa, uint64_t bytes)
{
  if (r.va) return true;
  const uint64_t base = pa & ~0xfffull, length = ((pa + bytes + 0xfff) & ~0xfffull) - base;
  stackCheck("an SPMI window's mapping");
  IODeviceMemory *m = IODeviceMemory::withRange(base, length);
  r.map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  r.va = r.map ? uintptr_t(r.map->getVirtualAddress()) + uintptr_t(pa - base) : 0;
  return r.va != 0;
}
void unmapRegion(Region &r)
{
  if (r.map) r.map->release();
  r = {};
}
uintptr_t windowBase(Window w) { return w == Window::core ? gCore.va : w == Window::cnfg ? gCnfg.va : gObsv.va; }
uint32_t ioRd(void *, Window w, uint32_t offset) { return rd32(windowBase(w) + offset); }
// The observer channel's command word: the read request itself (SpmiObserver.h). No PMIC register is written this way.
void ioWr(void *, Window w, uint32_t offset, uint32_t value)
{
  ++gSpmiReads;
  wr32(windowBase(w) + offset, value);
}
void ioDelay(void *, unsigned us) { IODelay(us); }
const pianopower::Io gIo = {nullptr, ioRd, ioWr, ioDelay};
pianopower::Arbiter gArbiter;
bool gSpmiTried, gSpmiOk;

bool mapSpmi()
{
  using namespace pianopower;
  if (gSpmiTried) return gSpmiOk;
  gSpmiTried = true;
  if (!mapRegion(gCore, kSpmiCore, kSpmiCoreBytes) || !mapRegion(gCnfg, kSpmiCnfg, kSpmiCnfgBytes) ||
      !mapRegion(gObsv, kSpmiObsv, kSpmiObsvBytes)) {
    note("spmi: the arbiter windows do not map: no PMIC is read");
    return false;
  }
  gArbiter = spmiArbiter(gIo);
  note("spmi: arbiter %#x, %u APIDs%s", gArbiter.version, gArbiter.count, gArbiter.v7 ? "" : ": NOT the v7 layout, no PMIC is read");
  gSpmiOk = gArbiter.v7;
  return gSpmiOk;
}
int pmicApid(void *, uint16_t ppid, int *apid, uint32_t *owner)
{
  if (!mapSpmi()) return -19;
  const pianopower::Apid a = pianopower::spmiFindApid(gIo, gArbiter, ppid);
  *apid = a.apid;
  *owner = a.owner;
  return a.apid < 0 ? -19 : 0;
}
int pmicRead(void *, int apid, uint8_t reg, uint8_t *value, unsigned n)
{
  if (!mapSpmi()) return -19;
  return pianopower::spmiRead(gIo, apid, reg, value, n) == pianopower::ReadResult::ok ? 0 : -5;
}

// ---------------------------------------------------------------------------------------------------------------- cmd-db
uint8_t *gCmdDb;   // a copy, read once (IOMallocData), freed at the end of the run
int cmdDbLookup(void *, const char *name, uint32_t *address)
{
  if (!gCmdDb) {
    stackCheck("cmd-db's mapping");
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kCmdDbBytes));
    IODeviceMemory *m = copy ? IODeviceMemory::withRange(kCmdDb, kCmdDbBytes) : nullptr;
    IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (m) m->release();
    if (!map) {
      if (copy) IOFreeData(copy, kCmdDbBytes);
      return -12;
    }
    const uintptr_t va = uintptr_t(map->getVirtualAddress());
    for (uint32_t i = 0; i < kCmdDbBytes; i += 4) {
      const uint32_t w = rd32(va + i);
      memcpy(copy + i, &w, 4);
    }
    map->release();
    gCmdDb = copy;
  }
  return pianokeyboard::cmdDbFind(gCmdDb, kCmdDbBytes, name, address);
}
void cmdDbFree()
{
  if (gCmdDb) IOFreeData(gCmdDb, kCmdDbBytes);
  gCmdDb = nullptr;
}
const Pmic gPmic = {nullptr, pmicApid, pmicRead, cmdDbLookup};

// ---------------------------------------------------------------------------------------------------------- the lock words
bool lockAcquire(volatile uint32_t *word, uint32_t *waits, unsigned steps)
{
  for (uint32_t n = 0;; ++n) {
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(word, &expected, kTag, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      *waits = n;
      return true;
    }
    if (n >= steps) {
      *waits = n;
      return false;
    }
    IODelay(10);
  }
}
void lockRelease(volatile uint32_t *word)
{
  uint32_t expected = kTag;
  __atomic_compare_exchange_n(word, &expected, 0u, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

// --------------------------------------------------------------------------------------------------------------- RPMh DRV-2
IOMemoryMap *gRscMap;
uintptr_t gRscVa;
Rsc gRsc;
uint32_t rscRd(void *, uint32_t off) { return rd32(gRscVa + kRscTcsBlock + off); }
void rscWr(void *, uint32_t off, uint32_t v)
{
  wr32(gRscVa + kRscTcsBlock + off, v);
  dsb();
}
void rscSleep(void *, unsigned ms) { IOSleep(ms); }
const RscIo gRscIo = {nullptr, rscRd, rscWr, rscSleep};
bool mapRsc()
{
  if (gRscVa) return true;
  stackCheck("DRV-2's mapping");
  IODeviceMemory *m = IODeviceMemory::withRange(kRscDrv2, kRscDrv2Bytes);
  gRscMap = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  if (!gRscMap) {
    note("rsc: cannot map apps DRV-2 (%#llx)", (unsigned long long)kRscDrv2);
    return false;
  }
  gRscVa = uintptr_t(gRscMap->getVirtualAddress());
  const uint32_t id = rd32(gRscVa);
  gRsc.layout = pianokeyboard::rscLayout(id);
  note("rsc: apps DRV-2 id %#x (version %u.%u), TCS block +%#x", id, (id >> 16) & 0xff, (id >> 8) & 0xff, kRscTcsBlock);
  return true;
}

// ------------------------------------------------------------------ the shared multimedia votes (PianoMmVotes.h): MXC, MMCX, MM1
// This kext is the helper's camera client: CAMCC's domains (levels 2 and 3), MM1 for the camera NoC (level 3). The resources from
// the cmd-db copy (the helper's reader), each transaction one TCS on apps DRV-2 under the DRV-2 lock (rpmhSend).
PianoMmArc gArc[2];   // mxc.lvl, mmcx.lvl
uint32_t gMm1Addr;
int gMmLookup = 1;    // 1 not looked up, 0 found, negative missing
const char *gMmMissing = "";
int mmLookup()
{
  if (gMmLookup <= 0) return gMmLookup;
  uint32_t any = 0;
  (void)cmdDbLookup(nullptr, "mxc.lvl", &any);   // the copy, made once
  if (!gCmdDb) {
    gMmMissing = "cmd-db";
    return gMmLookup = -12;
  }
  int rc = piano_mm_cmd_db_arc(gCmdDb, kCmdDbBytes, "mxc.lvl", &gArc[0]);
  if (rc) gMmMissing = "mxc.lvl";
  if (!rc && (rc = piano_mm_cmd_db_arc(gCmdDb, kCmdDbBytes, "mmcx.lvl", &gArc[1]))) gMmMissing = "mmcx.lvl";
  if (!rc && (rc = piano_mm_cmd_db(gCmdDb, kCmdDbBytes, "MM1", PIANO_MM_SLAVE_BCM, &gMm1Addr, nullptr, nullptr))) gMmMissing = "MM1";
  if (!rc && (gArc[0].addr == gArc[1].addr || gMm1Addr == gArc[0].addr || gMm1Addr == gArc[1].addr)) {
    rc = -3;
    gMmMissing = "distinct addresses";
  }
  gMmLookup = rc ? rc : 0;
  if (!rc)
    note("votes: mxc.lvl %#x (%u levels, top vlvl %#x), mmcx.lvl %#x (%u levels), MM1 %#x", gArc[0].addr, gArc[0].count,
         gArc[0].vlvl[gArc[0].count - 1], gArc[1].addr, gArc[1].count, gMm1Addr);
  return gMmLookup;
}
uint32_t mmAddress(void *, unsigned r) { return r == PIANO_MM_MXC ? gArc[0].addr : r == PIANO_MM_MMCX ? gArc[1].addr : r == PIANO_MM_MM1 ? gMm1Addr : 0; }
int mmLevel(void *, unsigned r, uint32_t vlvl, uint32_t *hlvl) { return r < 2 ? piano_mm_arc_level(&gArc[r], vlvl, hlvl) : -3; }
int mmSend(void *, const PianoMmCmd *cmds, unsigned n)
{
  if (!mapRsc()) return -19;
  RpmhCmd c[3];
  for (unsigned i = 0; i < n && i < 3; ++i) c[i] = {cmds[i].addr, cmds[i].data};
  VrmResult res;
  const int rc = rpmhSend(gRsc, gRscIo, c, n, res);
  note("rsc: shared votes: %u command(s) (%#x=%#x%s) via piano_rpmh_write_batch %s (rc %d)", n, c[0].addr, c[0].data,
       n > 1 ? ", ..." : "", rc == 0 ? "completed" : rc == -16 ? "NOT sent (busy)" : "NOT completed", rc);
  return rc;
}
void mmSleep(void *, uint32_t ms) { IOSleep(ms); }
void mmReport(void *, uint32_t event, uint32_t a, uint32_t b)
{
  if (event == PianoMmLockWaiting) note("votes: the shared vote lock is held by %#x; waiting", a);
  else if (event == PianoMmLockGot) note("votes: the shared vote lock taken after %u ms (from %#x)", b, a);
  else if (event == PianoMmLockBusy) note("votes: the shared vote lock stayed held by %#x for %u ms: nothing voted", a, b);
  else if (event == PianoMmLockLost) note("votes: the shared vote lock was found held by %#x when given back", a);
}
const PianoMmVotesOps gMmOps = {nullptr, mmAddress, mmLevel, mmSend, mmSleep, mmReport};
PianoMmVotes gMm;
int mmUpdate(uint32_t mask, const uint32_t need[PIANO_MM_RESOURCES], const char *what)
{
  if (mmLookup()) {
    note("votes: %s: cmd-db lacks %s: nothing voted", what, gMmMissing);
    return -19;
  }
  gMm.words = piano_mm_votes;
  gMm.lock = &piano_mm_votes_owner;
  gMm.tag = PianoMmTagCamera;
  gMm.client = PIANO_MM_CAMERA;
  gMm.floor[PIANO_MM_MMCX] = gArgs.mmcxFloor;
  gMm.ops = &gMmOps;
  const int rc = piano_mm_votes_update(&gMm, mask, need);
  if (mask & (1u << PIANO_MM_MXC))
    note("votes: %s: %s; mxc hlvl %u (vlvl %#x, others %#x), mmcx hlvl %u (vlvl %#x, floor %#x, others %#x); %u command(s) sent", what,
         rc ? "FAILED" : "ok", gMm.level[PIANO_MM_MXC], gMm.vote[PIANO_MM_MXC], gMm.others[PIANO_MM_MXC], gMm.level[PIANO_MM_MMCX],
         gMm.vote[PIANO_MM_MMCX], gArgs.mmcxFloor, gMm.others[PIANO_MM_MMCX], gMm.count);
  else
    note("votes: %s: %s; MM1 %08x (other clients %s it); %u command(s) sent", what, rc ? "FAILED" : "ok", gMm.level[PIANO_MM_MM1],
         gMm.others[PIANO_MM_MM1] ? "need" : "do not need", gMm.count);
  if (rc) {
    const uint32_t pending = piano_mm_load(&gMm.words[PIANO_MM_UNCONFIRMED]);
    for (unsigned r = 0; r < PIANO_MM_RESOURCES; ++r)
      if ((mask & (1u << r)) && !need[r] && ((pending & (1u << r)) || piano_mm_need(&gMm, r, PIANO_MM_CAMERA)))
        return PianoMmUnconfirmed;
  }
  return rc;
}

// Camera worker only. Once a user stop has returned (or a diagnostic is winding down),
// retry only its withdrawn votes. No camera registers, locks or interrupts are held while parked.
bool finishCameraWithdrawals()
{
  IOLockLock(gServeLock);
  uint32_t pending = gVoteWithdrawals;
  IOLockUnlock(gServeLock);
  if (!pending) return false;
  do {
    pending = piano_mm_votes_retry_withdrawals(&gMm, pending);
    if (pending) IOSleep(PianoMmDefaultBoundMs);
  } while (pending);
  IOLockLock(gServeLock);
  gVoteWithdrawals = 0;
  const bool safe = !gHardwareUnsafe;
  if (safe) gLiveStatus.cleanOff = true;
  IOLockUnlock(gServeLock);
  return safe;
}

// run() exposes a const view of the worker-owned result in gWork. Update its teardown verdict after the synchronous retry.
template <class Result>
void confirmCameraWithdrawals(const Result &r)
{
  if (r.onlyVotesPending) const_cast<Result &>(r).cleanOff = true;
}

// --------------------------------------------------------------------------------------------------------------- the report
const char *onOff(bool on) { return on ? "on" : "off"; }
const char *branchWord(uint32_t v)
{
  if (branchRunning(v)) return branchEnabled(v) ? "on" : "on (not ours: voted/hw)";
  if (branchEnabled(v)) return branchHwGated(v) ? "on (hardware-gated, idle)" : "ENABLED but halted";
  return branchHwGated(v) ? "off (hardware-gated)" : "off";
}

// Items joined into lines of at most ~200 characters, each line under its title (a continuation says "(cont.)").
class Lines {
 public:
  explicit Lines(const char *title) : title_(title) {}
  void add(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
  {
    char item[120];
    va_list ap;
    va_start(ap, fmt);
    const int written = vsnprintf(item, sizeof item, fmt, ap);
    va_end(ap);
    if (written < 0) return;
    const size_t len = strlen(item);
    if (n_ && n_ + 2 + len > kWidth) flush();
    if (n_) {
      line_[n_++] = ',';
      line_[n_++] = ' ';
    }
    memcpy(line_ + n_, item, len + 1);
    n_ += len;
  }
  void flush()
  {
    if (!n_) return;
    note("%s%s: %s", title_, parts_ ? " (cont.)" : "", line_);
    ++parts_;
    n_ = 0;
    line_[0] = 0;
  }
  // The same buffer under the next title (one Lines at a time on the camera thread's stack).
  void restart(const char *title)
  {
    flush();
    title_ = title;
    parts_ = 0;
  }

 private:
  static constexpr size_t kWidth = 190;
  const char *title_;
  char line_[kWidth + 130] = {};
  size_t n_ = 0;
  unsigned parts_ = 0;
};

// GCC's camera branches, the two clock controllers, the CAMSS blocks and CCI0 (level 1's survey; again after level 2's step 201).
void reportControllers(const Survey &s)
{
  const GccState &g = s.gcc;
  note("gcc: camera ahb %08x (%s) xo %08x (%s) mclk-cc ahb %08x (%s) hf-axi %08x (%s) sf-axi %08x (%s); qmip %08x %08x %08x",
       g.cameraAhb, branchWord(g.cameraAhb), g.cameraXo, branchWord(g.cameraXo), g.mclkAhb, branchWord(g.mclkAhb), g.hfAxi,
       branchWord(g.hfAxi), g.sfAxi, branchWord(g.sfAxi), g.qmip[0], g.qmip[1], g.qmip[2]);
  note("gcc: QUP2 vote %08x (s1 %u); m-ahb %08x s-ahb %08x core %08x core2x %08x s1 %08x; s1 rcg cmd %08x cfg %08x (source %u): SE1 %s",
       g.qupVote, (g.qupVote & kVoteS1) != 0, g.qup[0], g.qup[1], g.qup[2], g.qup[3], g.qup[4], g.s1RcgCmd, g.s1RcgCfg,
       rcgSource(g.s1RcgCfg), g.qupSe1Clocked ? "clocked" : "not clocked");
  const CcState &c = s.cc;
  if (!c.read) {
    note("camcc: not read (%s)", c.why);
  } else {
    // Lines of at most ~200 characters: the console cuts a line at 255 with its prefix and loses its newline (c3r, 2026-11-12: the
    // branches, RCGs and PLLs ran into one cut line).
    // One Lines for the four (each is 0.3 KiB of the camera thread's stack).
    Lines l("camcc gdsc");
    for (unsigned i = 0; i < kCcGdscCount; ++i)
      l.add("%s %08x/%08x (%s)", kCcGdscs[i].name, c.gdsc[i].gdscr, c.gdsc[i].cfg, gdscOn(c.gdsc[i].gdscr) ? "ON" : "off");
    l.restart("camcc branches");
    for (unsigned i = 0; i < kCcBranchCount; ++i) l.add("%s %08x", kCcBranches[i].name, c.branch[i]);
    l.restart("camcc rcgs");
    for (unsigned i = 0; i < kCcRcgCount; ++i)
      l.add("%s %08x/%08x src %u%s", kCcRcgs[i].name, c.rcg[i].cmd, c.rcg[i].cfg, rcgSource(c.rcg[i].cfg), c.rcg[i].rootOff ? " root-off" : "");
    l.restart("camcc plls");
    for (unsigned p = 0; p < kCcPllCount; ++p)
      l.add("pll%u mode %08x op %x L %#x (%s)", p, c.pllMode[p], c.pllOpmode[p], c.pllL[p],
            pllRunning(c.pllMode[p], c.pllOpmode[p]) ? "RUNNING" : pllLocked(c.pllMode[p]) ? "locked" : "off");
    l.flush();
  }
  const MclkState &m = s.mclk;
  if (!m.read) {
    note("mclk-cc: not read (%s)", m.why);
  } else {
    note("mclk-cc: pll0 mode %08x op %x L %#x user %08x (%s); sleep branch %08x", m.pllMode, m.pllOpmode, m.pllL, m.pllUser,
         pllRunning(m.pllMode, m.pllOpmode) ? "RUNNING" : pllLocked(m.pllMode) ? "locked" : "off", m.sleep);
    for (unsigned i = 0; i < kMclkCount; ++i)
      note("mclk%u: rcg %08x/%08x m %02x n %02x d %02x (source %u%s, %llu Hz from the XO) branch %08x (%s)%s", i, m.rcg[i].cmd,
           m.rcg[i].cfg, m.rcg[i].m & 0xff, m.rcg[i].n & 0xff, m.rcg[i].d & 0xff, rcgSource(m.rcg[i].cfg),
           m.rcg[i].rootOff ? ", root off" : "", (unsigned long long)m.rcg[i].hz, m.branch[i], branchWord(m.branch[i]),
           i == 1 ? " <- rear (24 MHz in Linux)" : i == 4 ? " <- front (19.2 MHz)" : "");
  }
  for (unsigned i = 0; i < kBlockCount; ++i) {
    const BlockState &b = s.blocks[i];
    if (b.read)
      note("camss %s: HW_VERSION %08x (%u.%u.%u)", kBlocks[i].name, b.version, b.version >> 28, (b.version >> 16) & 0xfff, b.version & 0xffff);
    else
      note("camss %s: not read (%s)", kBlocks[i].name, b.why);
  }
  if (s.cci.read)
    note("cci0: HW_VERSION %08x; irq mask %08x status %08x; m1 scl %08x sda0 %08x misc %08x; queues %u/%u words; read level %u",
         s.cci.version, s.cci.irqMask, s.cci.irqStatus, s.cci.sclCtl, s.cci.sdaCtl0, s.cci.miscCtl, s.cci.curCount[0],
         s.cci.curCount[1], s.cci.readLevel);
  else
    note("cci0: not read (%s)", s.cci.why);
}

void reportSurvey(const Survey &s)
{
  reportControllers(s);
  if (s.se1.read)
    note("qup2 se1: GENI fw revision %08x (protocol %u%s), status %08x", s.se1.fwRevision, s.se1.protocol(),
         s.se1.protocol() == 3 ? ": I2C" : "", s.se1.status);
  else
    note("qup2 se1: not read (%s)", s.se1.why);
  for (unsigned i = 0; i < kPinCount; ++i) {
    const PinState &p = s.pins[i];
    note("pin %s gpio%u: cfg %08x (function %u, pull %s, %u mA, %s%s) io %08x (in %u out %u)%s", kPins[i].name, kPins[i].gpio, p.cfg,
         pinFunction(p.cfg), pullName(p.cfg), drvMa(p.cfg), (p.cfg & kTlmmOe) ? "output" : "input",
         (p.cfg & kTlmmEgpioPresent) ? ((p.cfg & kTlmmEgpioEnable) ? ", egpio: ours" : ", egpio: NOT ours") : "", p.io, p.io & 1u,
         (p.io >> 1) & 1u, pinDrivenHigh(p.cfg, p.io) ? " DRIVEN HIGH" : "");
  }
  for (unsigned i = 0; i < kRailCount; ++i) {
    const RailState &r = s.rails[i];
    const Rail &t = kRails[i];
    if (!r.found)
      note("rail %s %s (%s, SID %u LDO %u): no LDO found at page %#x or %#x%s; cmd-db %s %#x", t.supply, t.regulator, t.cmdDb, t.sid,
           t.ldo, ldoPage(t.ldo), ldoPageAlt(t.ldo), gArgs.spmi ? "" : " (sm8750-camera-spmi=0)", r.cmdDbRc ? "MISSING" : "at", r.address);
    else
      note("rail %s %s (%s): PPID %#x%s APID %d owner EE %u: type %02x subtype %02x status %02x (%s) %u mV mode %02x en %02x (%s)%s; "
           "cmd-db %s %#x%s",
           t.supply, t.regulator, t.cmdDb, r.ppid, r.alt ? " (SM8550 page rule)" : "", r.apid, r.owner, r.type, r.subtype, r.status,
           r.ready() ? "ready" : "not ready", r.mv, r.mode, r.en, r.enabled() ? "ENABLED" : "disabled", r.read ? "" : " (NOT READ)",
           r.cmdDbRc ? "MISSING" : "at", r.address, t.voted ? "" : "; read only, never voted");
  }
  const SmmuState &mm = s.smmu;
  if (!mm.read) {
    note("smmu: not read (%s)", mm.why);
  } else {
    note("smmu: scr0 %08x idr0 %08x idr1 %08x: %u groups (%u free), %u banks; %u group(s) cover streams %#x-%#x", mm.scr0, mm.idr0,
         mm.idr1, mm.groups, mm.freeGroups, mm.banks, mm.count, kCamStream, kCamStreamScanLast);
    for (unsigned i = 0; i < mm.count; ++i) {
      const SmmuGroup &g = mm.found[i];
      const unsigned type = (g.s2cr >> 16) & 3u;
      note("smmu group %u: smr %08x (id %#x mask %#x) s2cr %08x (%s%s) cbar %08x sctlr %08x", g.index, g.smr, g.smr & 0x7fffu,
           (g.smr >> 16) & 0x7fffu, g.s2cr, type == 0 ? "translate via bank " : type == 1 ? "bypass" : "fault",
           type == 0 ? (g.bankRead ? "" : "?") : "", g.cbar, g.sctlr);
    }
  }
}

void summary(const Survey &s, char *out, unsigned size)
{
  unsigned on = 0, read = 0;
  for (unsigned i = 0; i < kRailCount; ++i) {
    read += s.rails[i].read;
    on += s.rails[i].enabled();
  }
  snprintf(out, size, "gcc cam-ahb %s mclk-ahb %s; camcc %s titan %s; mclk-cc %s mclk1 %s mclk4 %s; cci0 %s; rails %u/%u read, %u on; smmu %u group(s)",
           onOff(gccClockOn(s.gcc.cameraAhb)), onOff(gccClockOn(s.gcc.mclkAhb)), s.cc.read ? "read" : "not read",
           s.cc.read ? onOff(s.cc.titanOn()) : "?", s.mclk.read ? "read" : "not read",
           s.mclk.read ? onOff(branchRunning(s.mclk.branch[1])) : "?", s.mclk.read ? onOff(branchRunning(s.mclk.branch[4])) : "?",
           s.cci.read ? "read" : "gated", read, kRailCount, on, s.smmu.count);
}

// --------------------------------------------------------------------------------------------------------------- level 2 ops
class Ops {
 public:
  struct SmmuGuard {
    Sm8750AppsSmmuGuard guard;
    bool held;
    explicit SmmuGuard(Ops &) : guard(kTag), held(guard.held) {}
  };
  bool rearReset(bool high) {
    if (!mapSpmi()) return false;
    auto a = pianopower::spmiFindApid(gIo, gArbiter, ERHAI_CAMERA_REAR_RESET_PPID);
    if (a.apid < 0 || a.owner != 0) return false;
    Region channel = {};
    if (!mapRegion(channel, 0x0c500000ull + uint64_t(a.apid)*0x1000, 0x20)) return false;
    const bool ok = erhaicamera::pmicReset(high,
      [&](uint8_t reg, uint8_t &value) { return pmicRead(nullptr,a.apid,reg,&value,1)==0; },
      [&](uint8_t reg, uint8_t value) {
        return pianospmi::write([&](uint32_t off) { return rd32(channel.va+off); },
          [&](uint32_t off,uint32_t v) { wr32(channel.va+off,v); },
          [&](unsigned us) { IODelay(us); },reg,&value,1)==pianospmi::Result::ok;
      });
    unmapRegion(channel);
    return ok;
  }
  static bool managed(uint64_t pa, uint64_t bytes) {
    for (uint64_t offset=0; offset<bytes; offset+=4096)
      if (!pmap_valid_address(pa+offset)) return false;
    return true;
  }
  uint32_t rd(uint64_t pa) { return load(pa); }
  void wr(uint64_t pa, uint32_t v, const char *what)
  {
    ++gStores;
    note("write %#llx = %08x (%s)", (unsigned long long)pa, v, what);
    store(pa, v);
  }
  void wrQuiet(uint64_t pa, uint32_t v)
  {
    ++gQuietStores;
    store(pa, v);
  }
  void udelay(unsigned us)
  {
    if (us >= 2000) IOSleep((us + 999) / 1000);
    else IODelay(us);
  }
  void msleep(unsigned ms) { IOSleep(ms); }
  int vrm(unsigned rail, const VrmCmd *cmds, unsigned n)
  {
    if (sharedRail(rail)) for (unsigned i=0;i<n;++i)
      if (cmds[i].reg==kVrmEnable && !cmds[i].value) return -1;
    const uint32_t base = survey ? survey->rails[rail].address : 0;
    if (!base || !mapRsc()) {
      note("rsc: %s: no RPMh address (or no DRV-2 mapping), nothing sent", kRails[rail].cmdDb);
      return -19;
    }
    VrmResult res;
    const int rc = vrmSend(gRsc, gRscIo, base, cmds, n, res);
    char line[120] = {};
    size_t at = 0;
    for (unsigned i = 0; i < n && at < sizeof line - 24; ++i) {
      const int written = snprintf(line + at, sizeof line - at, "%s%s %u", i ? ", " : "",
                                   cmds[i].reg == kVrmVoltage ? "mV" : cmds[i].reg == kVrmEnable ? "enable" : "mode", cmds[i].value);
      if (written < 0) {
        line[at] = 0;
        break;
      }
      at += size_t(written);
    }
    note("rsc: %s (%#x): %s through TCS %d %s after %u ms", kRails[rail].cmdDb, base, line, res.tcs,
         res.done ? "completed" : rc == -16 ? "NOT sent (no idle TCS)" : "NOT completed (left in flight, not used again)", res.waited);
    return rc;
  }
  int pmic(unsigned rail, RailState &r)
  {
    r = RailState();
    if (!survey || !survey->rails[rail].found) return -19;
    r = survey->rails[rail];
    r.read = false;
    uint8_t vset[2] = {}, me[2] = {};
    if (pmicRead(nullptr, r.apid, kPmicStatus1, &r.status, 1) || pmicRead(nullptr, r.apid, kPmicVset, vset, 2) ||
        pmicRead(nullptr, r.apid, kPmicMode, me, 2))
      return -5;
    r.mv = uint16_t(vset[0] | vset[1] << 8);
    r.mode = me[0];
    r.en = me[1];
    r.read = true;
    note("rail %s (%s): status %02x %u mV mode %02x en %02x", kRails[rail].supply, kRails[rail].cmdDb, r.status, r.mv, r.mode, r.en);
    return 0;
  }
  bool gccLock(bool take)
  {
    if (!take) {
      if (gccHeld) lockRelease(&sm8750_gcc_vote_owner);
      gccHeld = false;
      return true;
    }
    uint32_t waits = 0;
    gccHeld = lockAcquire(&sm8750_gcc_vote_owner, &waits, 5000);
    if (!gccHeld)
      note("GCC vote lock held by %#x for 50 ms: the camera branch is written anyway (no other driver writes it)",
           __atomic_load_n(&sm8750_gcc_vote_owner, __ATOMIC_ACQUIRE));
    return gccHeld;
  }
  void surveyed(const Survey &s)
  {
    note("step 202: the controllers with GCC's branches enabled (the survey again):");
    reportControllers(s);
  }
  int mmRails(bool on)
  {
    const uint32_t need[PIANO_MM_RESOURCES] = {on ? kCamMxcNeed : 0u, on ? kCamMmcxNeed : 0u, 0u};
    return mmUpdate(1u << PIANO_MM_MXC | 1u << PIANO_MM_MMCX, need, on ? "CAMCC's domains up" : "CAMCC's domains withdrawn");
  }
  int mmBus(bool on)
  {
    const uint32_t need[PIANO_MM_RESOURCES] = {0u, 0u, on ? PIANO_MM_BCM_ON : 0u};
    return mmUpdate(1u << PIANO_MM_MM1, need, on ? "the camera NoC (MM1) on" : "the camera NoC (MM1) withdrawn");
  }
  void step(int n, const char *what)
  {
    sm8750_camera_stage = n;
    note("step %d: %s", n, what);
  }
  void note(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
  {
    stackMark();
    va_list ap;
    va_start(ap, fmt);
    erhai_log::vlogf("Sm8750Camera: ", fmt, ap);
    va_end(ap);
  }
  // Level 5 must reserve before the desktop fragments wired memory. This costs
  // 16 MiB + 16 KiB for the service's lifetime, not one allocation per app start.
  // No MMIO, power or SMMU route is changed here. Failed hardware teardown keeps
  // the lease; the existing unsafe-state gate then refuses another start.
  bool reserveDma()
  {
    Dma d;
    if (!dmaAlloc(kRawCap, true, d)) return false;
    dmaReserve.install(d);
    ::note("dma reserve ready bytes=%llu pa=%#llx tables=%#llx alignment=2097152 policy=early-dma-v1",
           (unsigned long long)d.bytes, (unsigned long long)d.pa, (unsigned long long)d.tablePa);
    return true;
  }
  // Level 3: the frame buffer (one physically contiguous range, 2 MiB aligned, below 1 TiB: the write master's reach), a cacheable
  // kernel view; the window's two 4 KiB table pages in a 16 KiB contiguous allocation.
  bool dmaAlloc(uint64_t bytes, bool tables, Dma &d)
  {
    renew(d);
    if (dmaReserve.ready()) {
      const bool ok = dmaReserve.take(bytes, tables, d);
      ::note("dma reserve lease bytes=%llu tables=%u busy=%u result=%u pa=%#llx", (unsigned long long)bytes,
             tables, dmaReserve.busy(), ok, (unsigned long long)d.pa);
      return ok;
    }
    stackCheck("the frame buffer's allocation");
    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), bytes, 0x000000ffffe00000ull);
    if (!buf) {
      ::note("dma: failed step=frame-alloc bytes=%llu alignment=2097152 result=%#x", (unsigned long long)bytes, kIOReturnNoMemory);
      return false;
    }
    const IOReturn prepared = buf->prepare();
    if (prepared != kIOReturnSuccess) {
      ::note("dma: failed step=frame-prepare bytes=%llu result=%#x", (unsigned long long)bytes, prepared);
      buf->release();
      return false;
    }
    IOByteCount length = 0;
    d.pa = buf->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    d.bytes = bytes;
    d.cpu = static_cast<uint8_t *>(buf->getBytesNoCopy());
    d.cookie = buf;
    if (!d.pa || length < bytes || !d.cpu || (d.pa & (kIovaBlockBytes - 1)) || d.pa >= kWmAddressLimit ||
        bytes > kWmAddressLimit - d.pa || !managed(d.pa, bytes)) {
      ::note("dma: failed step=frame-layout pa=%#llx segment=%llu bytes=%llu cpu=%u result=%#x", (unsigned long long)d.pa,
             (unsigned long long)length, (unsigned long long)bytes, d.cpu != nullptr, kIOReturnBadArgument);
      dmaFree(d);
      return false;
    }
    if (tables) {
      tableMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
          kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), 0x4000, 0x000000fffffff000ull);
      if (!tableMem) {
        ::note("dma: failed step=table-alloc bytes=16384 result=%#x", kIOReturnNoMemory);
        dmaFree(d);
        return false;
      }
      const IOReturn tablePrepared = tableMem->prepare();
      if (tablePrepared != kIOReturnSuccess) {
        ::note("dma: failed step=table-prepare result=%#x", tablePrepared);
        tableMem->release();
        tableMem = nullptr;
        dmaFree(d);
        return false;
      }
      IOByteCount tableLength = 0;
      d.tablePa = tableMem->getPhysicalSegment(0, &tableLength, kIOMemoryMapperNone);
      d.tables = static_cast<uint64_t *>(tableMem->getBytesNoCopy());
      if (!d.tablePa || (d.tablePa & 0xfff) || tableLength < 0x4000 || !d.tables || !managed(d.tablePa, 0x4000)) {
        ::note("dma: failed step=table-layout pa=%#llx segment=%llu cpu=%u result=%#x", (unsigned long long)d.tablePa,
               (unsigned long long)tableLength, d.tables != nullptr, kIOReturnBadArgument);
        dmaFree(d);
        return false;
      }
    }
    ::note("dma: frame buffer %llu bytes at %#llx (cpu %p)%s", (unsigned long long)bytes, (unsigned long long)d.pa, (void *)d.cpu,
           tables ? "; the window's tables follow" : "");
    if (tables) ::note("dma: the window's tables at %#llx", (unsigned long long)d.tablePa);
    return true;
  }
  void dmaFree(Dma &d)
  {
    if (dmaReserve.ready()) {
      const uint64_t pa = d.pa;
      const bool ok = dmaReserve.giveBack(d);
      ::note("dma reserve return pa=%#llx result=%u busy=%u", (unsigned long long)pa, ok, dmaReserve.busy());
      return;   // keep both prepared descriptors; never free a live DMA target
    }
    if (IOBufferMemoryDescriptor *buf = static_cast<IOBufferMemoryDescriptor *>(d.cookie)) {
      buf->complete();
      buf->release();
    }
    if (tableMem) {
      tableMem->complete();
      tableMem->release();
      tableMem = nullptr;
    }
    d = Dma();
  }
  static void cacheLines(const void *p, uint64_t n)
  {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = uintptr_t(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = uintptr_t(p) & ~(line - 1); a < uintptr_t(p) + n; a += line) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    dsb();
  }
  void cacheClean(const void *p, uint64_t n) { cacheLines(p, n); }        // clean + invalidate to the PoC before the device writes
  void cacheInvalidate(const void *p, uint64_t n) { cacheLines(p, n); }   // and after: the CPU wrote nothing in between
  uint64_t nowUs()
  {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
  }
  // Level 5: the stream's last frame (the write master stopped, the buffer invalidated by the statistics) into memory type 0.
  void frameReady(const uint8_t *buf, const StreamResult &r)
  {
    const uint64_t n = uint64_t(r.stats.stride) * r.height;
    gKept = 0;
    if (!gKeepFrame || !gRawBytes || !n || n > r.frameBytes || n > kRawCap) return;
    memcpy(gRawBytes, buf, n);
    gKept = n;
  }
  uint64_t hostTicks() { return mach_absolute_time(); }
  bool liveCancelled()
  {
    IOLockLock(gServeLock);
    const bool cancelled = gLiveStop;
    IOLockUnlock(gServeLock);
    return cancelled;
  }
  void livePaced(uint64_t missing)
  {
    IOLockLock(gServeLock);
    ++gLiveStatus.paced;
    gLiveStatus.dropped += missing;
    gLiveMissed += missing;
    IOLockUnlock(gServeLock);
  }
  void liveFrame(const uint8_t *buf, const StreamResult &r, uint64_t sequence, uint64_t sof, uint64_t missing)
  {
    const uint32_t bytes = r.frameBytes;
    IOLockLock(gServeLock);
    gLiveStatus.dropped += missing;
    gLiveMissed += missing;
    if (gLiveStop) {
      IOLockUnlock(gServeLock);
      return;
    }
    unsigned slot = 0;
    while (slot < kSm8750CameraSlots && gSlotState[slot] != slotFree) ++slot;
    if (slot == kSm8750CameraSlots || bytes > kSm8750CameraSlotBytes || !bytes) {
      ++gLiveStatus.dropped;
      ++gLiveSlotFull;
      IOLockUnlock(gServeLock);
      return;
    }
    auto *base = static_cast<uint8_t *>(gLiveMemory->getBytesNoCopy());
    gSlotState[slot] = slotWriting;
    IOLockUnlock(gServeLock);
    memcpy(base + uint64_t(slot) * kSm8750CameraSlotBytes, buf, bytes);
    IOLockLock(gServeLock);
    if (gLiveStop) {
      gSlotState[slot] = slotFree;
    } else {
      gSlots[slot] = describeLiveFrame(gLiveSensor, slot, r.width, r.height, bytes,
          r.exposure, r.gain, sequence, sof, gLiveStatus.dropped);
      // Unlock publishes both the metadata and completed payload. Wait acquires
      // the same lock before granting a lease.
      gSlotState[slot] = slotReady;
      gLiveStatus.state = kSm8750CameraStreaming;
      if (++gLiveStatus.produced == 1)
        ::note("abi2 first RAW sensor=%u seq=%llu sof=%llu bytes=%u", gLiveSensor, (unsigned long long)sequence,
               (unsigned long long)sof, bytes);
      IOLockWakeup(gServeLock, &gLiveStatus, false);
    }
    IOLockUnlock(gServeLock);
  }
  IOBufferMemoryDescriptor *tableMem = nullptr;
  DmaReserve dmaReserve;
  const Survey *survey = nullptr;
  bool gccHeld = false;
};

IOLock *gSequenceLock;   // held while a level 2 sequence runs: a power transition waits for its power-down
char gResult[2][200];

void reportResult(const SensorResult &r)
{
  const SensorFacts &f = kSensors[r.which == Sensor::rear ? 0 : 1];
  if (r.failure == Failure::refused) {
    note("%s %s: REFUSED: %s; nothing written for it", f.name, f.part, r.why ? r.why : "?");
  } else if (r.idOk) {
    note("%s %s: chip ID %#06x (expected %#06x): OK over %s after %u tr%s; MCLK %u Hz", f.name, f.part, r.id, f.idValue, r.bus,
         r.tries, r.tries == 1 ? "y" : "ies", r.mclkHz);
  } else {
    note("%s %s: FAILED at step %d: %s%s%s (chip ID read %#06x, %u tr%s, bus %s, cci %s, i2c %s, last value %08x)", f.name, f.part,
         -r.failedStep, failureName(r.failure), r.why ? ": " : "", r.why ? r.why : "", r.id, r.tries, r.tries == 1 ? "y" : "ies", r.bus,
         cciName(r.cci), i2cName(r.i2c), r.lastValue);
  }
  if (r.cciVersion) note("%s: CCI0 HW_VERSION %08x", f.name, r.cciVersion);
  const unsigned first = r.which == Sensor::rear ? kRailRearVddd : kRailFrontVddio, count = 3;
  for (unsigned i = 0; i < count; ++i) {
    const RailRecord &x = r.rails[first + i];
    note("%s rail %s (%s): found %u mV en %02x; on %u mV en %02x status %02x; off en %02x%s", f.name, kRails[first + i].supply,
         kRails[first + i].cmdDb, x.found.mv, x.found.en, x.on.mv, x.on.en, x.on.status, x.off.en,
         x.voted ? (x.ours ? "" : " (vote failed)") : x.found.found ? " (not voted: found on)" : " (not reached)");
  }
  note("%s: %u writes logged, %u software I2C line changes, %u refused, %u off-side warnings; power down %s", f.name, r.writes,
       r.quietWrites, r.refusedStores, r.offWarnings, r.cleanOff ? "complete (everything as found)" : "INCOMPLETE");
  char *out = gResult[r.which == Sensor::rear ? 0 : 1];
  if (r.failure == Failure::refused) snprintf(out, sizeof gResult[0], "refused: %s", r.why ? r.why : "?");
  else if (r.idOk) snprintf(out, sizeof gResult[0], "chip id %#06x ok over %s, mclk %u Hz", r.id, r.bus, r.mclkHz);
  else snprintf(out, sizeof gResult[0], "failed at step %d: %s", -r.failedStep, failureName(r.failure));
}

// ---------------------------------------------------------------------------------------------------------------- level 3
char gL3[240];
// After the power-down: the verdict and the power-down's line (everything the stream found was logged before the power-down by
// Stream::run, CameraStream.h reportStream).
void reportStream(const StreamResult &r)
{
  const SensorFacts &f = kSensors[r.which == Sensor::rear ? 0 : 1];
  const FrameStats &s = r.stats;
  if (r.failedStep)
    note("level 3: %s %s %ux%u RAW10: FAILED at step %d: %s%s%s", f.name, f.part, r.width, r.height, -r.failedStep,
         streamFailureName(r.failure), r.why ? ": " : "", r.why ? r.why : "");
  else
    note("level 3: %s %s %ux%u RAW10: %s (%u frames, %u stale BUF_DONE; guard %s; window fault %s)", f.name, f.part, r.width, r.height,
         r.ok ? "OK" : "streamed, but see the checks", r.bufDone, r.staleBufDone, s.done ? (s.guardIntact ? "intact" : "DAMAGED") : "not read",
         (r.fault.fsr & iova::kFsrFaults) ? "YES" : "none");
  note("level 3: %u writes logged, %u quiet (the lane table, the stream's status clears), %u refused, %u off-side warnings; power down %s; "
       "buffer %s",
       r.writes, r.quietWrites, r.refusedStores, r.offWarnings, r.cleanOff ? "complete (everything as found)" : "INCOMPLETE",
       r.bufferFreed ? "freed" : r.pa ? "KEPT (not confirmed idle)" : "never allocated");
  if (r.failedStep)
    snprintf(gL3, sizeof gL3, "%s: failed at step %d: %s", f.name, -r.failedStep, streamFailureName(r.failure));
  else
    snprintf(gL3, sizeof gL3, "%s: %u frames, %s, guard %s, means %u/%u/%u/%u, ae %s (exposure %u gain %u), power down %s", f.name,
             r.bufDone, routeName(r.route), s.guardIntact ? "intact" : "damaged", s.ch[0].mean(), s.ch[1].mean(), s.ch[2].mean(),
             s.ch[3].mean(), aeVerdictShort(r.aeVerdict), r.exposure, r.gain, r.cleanOff ? "complete" : "incomplete");
}

// Level 5: the last capture's description from its stream's result.
void fillInfo(const StreamResult &r)
{
  Sm8750CameraFrameInfo &i = gInfo;
  const bool rear = r.which == Sensor::rear;
  const ExposureFacts &f = rear ? kRearExposure : kFrontExposure;
  memset(&i, 0, sizeof i);
  i.version = kSm8750CameraABIVersion;
  i.status = r.ok && gKept ? 0u : r.failedStep ? uint32_t(-r.failedStep) : 2u;
  i.sensor = rear ? kSm8750CameraRear : kSm8750CameraFront;
  i.width = r.width;
  i.height = r.height;
  i.stride = r.stats.stride;
  i.bayer = kSensorBayer;
  i.black = kRawBlack;
  i.bytes = i.status ? 0 : gKept;
  i.exposure = r.exposure;
  i.gain = r.gain;
  i.gainUnit = f.gUnit;
  i.aeVerdict = uint32_t(r.aeVerdict);
  i.aeSamples = r.aeCount;
  for (unsigned p = 0; p < 4; ++p) i.means[p] = r.stats.ch[p].mean();
  i.sequence = ++gCaptures;
  i.level = 5;
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  i.timeNs = ns;
  snprintf(i.verdict, sizeof i.verdict, "%s", gL3);
}

// ------------------------------------------------------------------------------------------- the sequence's objects, off the stack
// One object in static storage, built in place for each use and destroyed after it (level 2's Session per cycle, level 3's Session
// and Stream): a Session is 2.6 KiB with its survey copy, a Stream 1.9 KiB with its result, on a 16 KiB stack (see stackMark).
template <class T>
class Slot {
 public:
  template <class... A>
  T &make(A &&...a)
  {
    drop();
    p_ = ::new (static_cast<void *>(buf_)) T(static_cast<A &&>(a)...);
    return *p_;
  }
  void drop()
  {
    if (p_) p_->~T();
    p_ = nullptr;
  }

 private:
  alignas(T) unsigned char buf_[sizeof(T)];
  T *p_ = nullptr;
};
// The one camera thread's (start() makes one per boot): level 1's survey, the options, the ops, the sequence's objects.
struct Work {
  Survey survey;
  SurveyOptions so;
  PowerOptions po;
  StreamOptions o;
  Ops ops;
  Slot<Session<Ops>> session;
  Slot<Stream<Ops>> stream;
};
Work gWork;

}  // namespace

// ------------------------------------------------------------------------------------------------------------ the service
class Sm8750Camera : public IOService {
  OSDeclareDefaultStructors(Sm8750Camera)
  void run();
  bool sequence(char *verdict, size_t size);
  void serveLive(uint32_t sensor);
  void serve();
  static void thread(void *self, wait_result_t);

 public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  bool start(IOService *provider) override;
  IOReturn setPowerState(unsigned long state, IOService *device) override;
};

OSDefineMetaClassAndStructors(Sm8750Camera, IOService)

IOService *Sm8750Camera::probe(IOService *provider, SInt32 *score)
{
  readArgs();
  gBootDiagnostic = gArgs.level != 0;
  if (!gArgs.level) gArgs.level = 5;
  if ( !OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
  return IOService::probe(provider, score);
}

bool Sm8750Camera::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  note("start: sm8750-camera=%u sensor=%u rear-bus=%s mclk24=%u cci=%u kHz i2c-half=%u us pull=%u blind=%u hold=%u ms stop=%u cycles=%u "
       "delay=%u s; survey cc=%u mclkcc=%u blocks=%u qup=%u spmi=%u smmu=%u; votes=%u mmcx-floor=%#x ae=%u target=%u",
       gArgs.level, gArgs.sensor, gArgs.rearBus ? "gpio" : "cci", gArgs.mclk24, gArgs.cciKhz, gArgs.halfUs, gArgs.pull, gArgs.blind,
       gArgs.hold, gArgs.stop, gArgs.cycles, gArgs.delay, gArgs.cc, gArgs.mclkcc, gArgs.blocks, gArgs.qup, gArgs.spmi, gArgs.smmu,
       gArgs.votes, gArgs.mmcxFloor, gArgs.ae, gArgs.aeTarget);
  if (gArgs.level > 3) {   // 4 (the software ISP) lives in user space: both are level 5's kernel side
    if (gArgs.level != 5) note("sm8750-camera=%u: level 4 is the user-space ISP; running 5", gArgs.level);
    gArgs.level = 5;
    note("level 5: Sm8750CameraUserClient diagnostic ABI 1 and entitled live ABI 2");
    setProperty("IOUserClientClass", "Sm8750CameraUserClient");
  }
  if (gPlanText[0] && gPlan.error)
    note("plan: '%s' not run (%s): the survey only", gPlanText,
         gPlan.error == -1 ? "an unknown name (one of c1b c2f c2r c2rg c2r24 c3rp c3r c3rs c3f)"
         : gPlan.error == -2 ? "more than 8 names" : "empty");
  else if (gPlan.count)
    note("plan: %s (%u sequences after the survey, each with its image's arguments, the next only after a complete power-down)",
         gPlanText, gPlan.count);
  else if (gArgs.level == 3)
    note("level 3: %s sensor, frames=%u pattern=%u timeout=%u ms gain=%u mclk24=%u", gArgs.sensor == 2 ? "the front" : "the rear", gArgs.frames,
         gArgs.pattern, gArgs.timeoutMs, gArgs.gain, gArgs.mclk24);
  if (gArgs.level == 1) note("level 1: loads only, nothing written (the SPMI observer's read command is the only store)");
  setProperty("sm8750-camera", gArgs.level, 32);
  // Share the actual boot policy with the CMIO publisher; synthetic cameras are
  // diagnostic devices too, and must not survive sm8750-camera-pattern=0.
  setProperty("sm8750-camera-pattern", gArgs.pattern, 32);
  note("cmio-apps3-device-policy-v1: pattern=%u", gArgs.pattern);
  gSequenceLock = IOLockAlloc();
  gServeLock = IOLockAlloc();
  thread_t t = nullptr;
  if (!gSequenceLock || !gServeLock || kernel_thread_start(&Sm8750Camera::thread, this, &t) != KERN_SUCCESS) {
    if (gSequenceLock) IOLockFree(gSequenceLock);
    if (gServeLock) IOLockFree(gServeLock);
    gSequenceLock = gServeLock = nullptr;
    stage(-1, "no lock or no thread; nothing done");
    return true;
  }
  thread_deallocate(t);
  if (gArgs.level >= 2) pianopower::join(this);   // setPowerState(kOff) waits for a running sequence's power-down
  registerService();
  return true;
}

void Sm8750Camera::thread(void *self, wait_result_t)
{
  thread_set_thread_name(current_thread(), "sm8750-camera");
  gThread = current_thread();
  gStackStart = ml_stack_remaining();
  gStackLeast = gStackStart;
  static_cast<Sm8750Camera *>(self)->run();
  reportStack();
}

// Everything of size in gWork (the camera thread's stack is 16 KiB; c3rp of 2026-11-13 overflowed it).
void Sm8750Camera::run()
{
  // Reserve managed memory before the desktop fragments it; this performs no MMIO.
  // Allocation on demand remains available if the early reserve cannot be made.
  if (gArgs.level >= 5 && !gWork.ops.reserveDma()) note("early DMA reserve unavailable; allocate on capture");
  if (gArgs.delay) {
    note("waiting %u s", gArgs.delay);
    IOSleep(gArgs.delay * 1000);
  }
  Work &k = gWork;
  SurveyOptions &so = k.so;
  so.cc = gArgs.cc != 0;
  so.mclkcc = gArgs.mclkcc != 0;
  so.blocks = gArgs.blocks != 0;
  so.qup = gArgs.qup != 0;
  so.spmi = gArgs.spmi != 0;
  so.smmu = gArgs.smmu != 0;
  if (!gBootDiagnostic) { serve(); return; }
  stage(1, "the survey (loads only; the SPMI observer for the PMIC)");
  Survey &s = k.survey;
  survey(gLoader, gPmic, so, s);
  reportSurvey(s);
  char line[220];
  summary(s, line, sizeof line);
  setProperty("sm8750-camera-survey", line);
  note("summary: %s", line);
  BusChoice bus;
  bus.rearCci = !gArgs.rearBus;
  bus.blind = gArgs.blind != 0;
  const Sensor both[2] = {Sensor::rear, Sensor::front};
  for (Sensor w : both) {
    const char *why = sensorRefusal(s, w, bus);
    if (why && !s.mclk.read && gArgs.mclkcc && !gccClockOn(s.gcc.mclkAhb))
      note("level 2 verdict, %s: pending: the clock controllers were not readable (GCC's AHB off); level 2's step 201 turns them on "
           "(for the rear on CCI0 after voting CAMCC's domains) and checks again at step 203",
           kSensors[w == Sensor::rear ? 0 : 1].name);
    else
      note("level 2 verdict, %s: %s%s", kSensors[w == Sensor::rear ? 0 : 1].name, why ? "would refuse: " : "ready",
           why ? why : " (its rails, pins and MCLK are as level 2 expects)");
  }
  note("survey: %llu MMIO loads, %u observer reads (%u failed), %u map failures", (unsigned long long)gLoads, s.pmicReads, s.pmicFailures,
       gMapFailures);
  {   // the SPMI lock every kext shares (PianoSpmi.h): this kext's transactions and waits, and every kext's
    char lockLine[360];
    pianospmi::format(lockLine, sizeof lockLine);
    note("%s", lockLine);
  }
  if (gArgs.level < 2) {
    stage(2, "done (level 1)");
    note("done: %llu MMIO loads, 0 stores", (unsigned long long)gLoads);
    cmdDbFree();
    unmapAll();
    unmapRegion(gCore);
    unmapRegion(gCnfg);
    unmapRegion(gObsv);
    return;
  }
  char verdict[240];
  if (!gPlan.count) {
    if (gArgs.level >= 5) {
      serve();   // never returns
      return;
    }
    sequence(verdict, sizeof verdict);
    cmdDbFree();
    return;
  }
  // The plan (CameraPlan.h): each item with its image's arguments, the next only after a complete power-down; at level 5 the
  // plan first (its items' own arguments), then the user client with the image's.
  const Args image = gArgs;
  static char results[kPlanMax][240];
  unsigned ran = 0;
  bool stopped = false;
  for (unsigned i = 0; i < gPlan.count; ++i) {
    const PlanItem &p = *gPlan.item[i];
    applyPlanItem(p);
    note("plan %u/%u: %s (level %u, the %s; rear-bus %s mclk24 %u pattern %u frames %u stop %u)", i + 1, gPlan.count, p.name, p.level,
         p.sensor == 2 ? "front" : "rear", p.rearBus ? "gpio" : "cci", p.mclk24, p.pattern, p.frames, p.stop);
    const bool goesOn = sequence(verdict, sizeof verdict);
    snprintf(results[i], sizeof results[i], "%s", verdict);
    ++ran;
    if (!goesOn) {
      stopped = true;
      note("plan: stopped after %s (its power-down was not complete, or its buffer was kept): %u of %u not run", p.name,
           gPlan.count - i - 1, gPlan.count);
      break;
    }
  }
  for (unsigned i = 0; i < ran; ++i) note("plan result %u/%u %s: %s", i + 1, gPlan.count, gPlan.item[i]->name, results[i]);
  note("plan: %u of %u run%s", ran, gPlan.count, stopped ? " (stopped)" : "");
  setProperty("sm8750-camera-plan", gPlanText);
  gArgs = image;
  if (gArgs.level >= 5) {
    if (stopped) {
      stage(-7, "level 5 not started: the plan stopped (a power-down was not complete)");
      return;
    }
    reportStack();
    serve();   // never returns
    return;
  }
  cmdDbFree();
}

// One image's sequence after the survey, from gArgs (level 2: each sensor of sm8750-camera-sensor, cycles; level 3: one sensor). The
// verdict line is the image's property; true when the plan may go on (CameraPlan.h planGoesOn).
bool Sm8750Camera::sequence(char *verdict, size_t size)
{
  Work &k = gWork;
  const SurveyOptions &so = k.so;
  Survey &s = k.survey;
  const Sensor both[2] = {Sensor::rear, Sensor::front};
  if (gArgs.level == 2) stage(3, "level 2: power each sensor, read its chip ID, power it down");
  PowerOptions &po = k.po;
  renew(po);
  po.rearCci = !gArgs.rearBus;
  po.mclk24 = gArgs.mclk24 != 0;
  po.cciKhz = gArgs.cciKhz;
  po.bitHalfUs = gArgs.halfUs;
  po.busPullUp = gArgs.pull != 0;
  po.blind = gArgs.blind != 0;
  po.holdMs = gArgs.hold;
  po.stopAt = int(gArgs.stop);
  po.votes = gArgs.votes != 0;
  po.camss = true;   // TITAN_TOP and CAMCC's domains for either sensor (c2fx, 2026-11-13: the front's MCLK4 needs them)
  Ops &ops = k.ops;
  ops.survey = &s;
  if (gArgs.level == 3) {
    // One sensor (sm8750-camera-sensor=2: the front; else the rear), TITAN_TOP and CAMCC's domains for either bus, the rear's MCLK at
    // Linux's 24 MHz (sm8750-camera-mclk24 defaults to 1 here); sm8750-camera-stop below 300 stops level 2's part.
    const Sensor w = gArgs.sensor == 2 ? Sensor::front : Sensor::rear;
    po.camss = true;
    po.votes = true;
    po.stopAt = gArgs.stop < 300 ? int(gArgs.stop) : 0;
    StreamOptions &o = k.o;
    renew(o);
    o.frames = gArgs.frames;
    o.full = gArgs.full != 0;
    o.pattern = gArgs.pattern != 0;
    o.timeoutMs = gArgs.timeoutMs;
    o.gain = gArgs.gain;
    o.ae = gArgs.ae != 0;
    o.aeTarget = gArgs.aeTarget;
    o.aeSteps = gArgs.aeSteps;
    o.stopAt = gArgs.stop >= 300 ? int(gArgs.stop) : 0;
    stage(5, "level 3: RAW10 frames through CSIPHY, CSID-lite0 and TFE-lite0's RDI0 into memory");
    IOLockLock(gSequenceLock);
    // PM may have acquired the sequence lock after the request was posted but before its worker got here.
    if (suspended()) {
      if (gKeepFrame) {
        IOLockLock(gServeLock);
        gRequestResult = kIOReturnOffline;
        IOLockUnlock(gServeLock);
      }
      IOLockUnlock(gSequenceLock);
      snprintf(verdict, size, "camera suspended");
      return false;
    }
    Session<Ops> &session = k.session.make(ops, po);
    Stream<Ops> &stream = k.stream.make(ops, session, o);
    const StreamResult &r = stream.run(w, gLoader, gPmic, so, s);
    IOLockUnlock(gSequenceLock);
    IOLockLock(gServeLock);
    recordWithdrawals(r);
    IOLockUnlock(gServeLock);
    if (!gKeepFrame && finishCameraWithdrawals()) {
      confirmCameraWithdrawals(r.sensor);
      confirmCameraWithdrawals(r);
    }
    reportResult(r.sensor);
    reportStream(r);
    if (gKeepFrame) {
      IOLockLock(gServeLock);
      fillInfo(r);
      IOLockUnlock(gServeLock);
    }
    setProperty("sm8750-camera-level3", gL3);
    stage(r.failedStep ? -6 : 6, r.ok ? "done (level 3)" : "done (level 3, see the lines above)");
    note("done: level 3 %s; %llu MMIO loads, %llu stores logged, %llu quiet stores, %u map failures", r.ok ? "ok" : "not ok",
         (unsigned long long)gLoads, (unsigned long long)gStores, (unsigned long long)gQuietStores, gMapFailures);
    snprintf(verdict, size, "%s", gL3);
    const bool goesOn = planGoesOn(r.cleanOff, r.pa && !r.bufferFreed);
    k.stream.drop();
    k.session.drop();
    return goesOn;
  }
  unsigned passed[2] = {0, 0}, attempted[2] = {0, 0};
  bool refused[2] = {false, false};   // a sensor the checks refused is not tried again in later cycles
  bool clean = true;
  for (unsigned cycle = 0; cycle < gArgs.cycles; ++cycle) {
    for (Sensor w : both) {
      const unsigned i = w == Sensor::rear ? 0 : 1;
      if (!(gArgs.sensor & (1u << i)) || refused[i]) continue;
      note("cycle %u: %s %s", cycle + 1, kSensors[i].name, kSensors[i].part);
      IOLockLock(gSequenceLock);
      if (suspended()) {
        IOLockUnlock(gSequenceLock);
        snprintf(verdict, size, "camera suspended");
        return false;
      }
      Session<Ops> &session = k.session.make(ops, po);   // a fresh session for each cycle, as before
      const SensorResult &r = session.run(w, gLoader, gPmic, so, s);
      IOLockUnlock(gSequenceLock);
      if (r.retryRails) {
        IOLockLock(gServeLock);
        gVoteWithdrawals |= (1u << PIANO_MM_MXC) | (1u << PIANO_MM_MMCX);
        if (!r.onlyVotesPending) gHardwareUnsafe = true;
        IOLockUnlock(gServeLock);
        if (finishCameraWithdrawals()) confirmCameraWithdrawals(r);
      }
      reportResult(r);
      ++attempted[i];
      passed[i] += r.idOk && r.cleanOff;
      refused[i] = r.failure == Failure::refused;
      clean = clean && r.cleanOff;
      k.session.drop();
    }
  }
  if (gArgs.sensor & 1) setProperty("sm8750-camera-rear", gResult[0]);
  if (gArgs.sensor & 2) setProperty("sm8750-camera-front", gResult[1]);
  stage(4, "done (level 2)");
  note("done: rear %u/%u, front %u/%u (chip ID and a clean power-down); %llu MMIO loads, %llu stores logged, %llu software I2C line "
       "changes, %u map failures",
       passed[0], attempted[0], passed[1], attempted[1], (unsigned long long)gLoads, (unsigned long long)gStores,
       (unsigned long long)gQuietStores, gMapFailures);
  if (gArgs.sensor == 3) snprintf(verdict, size, "rear %s; front %s", gResult[0], gResult[1]);
  else snprintf(verdict, size, "%s %s", kSensors[gArgs.sensor == 2 ? 1 : 0].name, gResult[gArgs.sensor == 2 ? 1 : 0]);
  return planGoesOn(clean, false);
}

// Run the same hardware sequence as ABI 1 with its live consumer and cancellation.
void Sm8750Camera::serveLive(uint32_t sensor)
{
  IOLockLock(gSequenceLock);
  Work &k = gWork;
  IOLockLock(gServeLock);
  const bool cancelled = gLiveStop || gSuspended;
  IOLockUnlock(gServeLock);
  const StreamResult *result = nullptr;
  if (!cancelled) {
    note("abi2 worker start sensor=%u", sensor);
    renew(k.po);
    k.po.rearCci = !gArgs.rearBus;
    k.po.mclk24 = true;
    k.po.cciKhz = gArgs.cciKhz;
    k.po.bitHalfUs = gArgs.halfUs;
    k.po.busPullUp = gArgs.pull != 0;
    k.po.blind = gArgs.blind != 0;
    k.po.camss = k.po.votes = true;
    renew(k.o);
    k.o.live = true;
    k.o.full = gArgs.full != 0;
    k.o.pattern = false;
    k.o.ae = gArgs.ae != 0;
    k.o.aeTarget = gArgs.aeTarget;
    k.o.liveDiagnostics = gArgs.liveDiagnostics != 0;
    k.ops.survey = &k.survey;
    const Sensor which = sensor == kSm8750CameraRear ? Sensor::rear : Sensor::front;
    auto run = [&](unsigned probeFrames) {
      k.o.liveProbeFrames = probeFrames;
      Session<Ops> &session = k.session.make(k.ops, k.po);
      Stream<Ops> &stream = k.stream.make(k.ops, session, k.o);
      return &stream.run(which, gLoader, gPmic, k.so, k.survey);
    };
    if (k.o.liveDiagnostics && which == Sensor::front && !gFrontProbePassed) {
      constexpr unsigned frames = 30;
      note("abi2 front probe begin limit=%u timeout-ms=%u", frames, k.o.timeoutMs);
      result = run(frames);
      gFrontProbePassed = result->ok && result->bufferFreed && result->bufDone == frames;
      note("abi2 front probe end frames=%u clean=%u passed=%u failedStep=%d", result->bufDone, result->cleanOff, gFrontProbePassed,
           int(result->failedStep));
      if (gFrontProbePassed && !k.ops.liveCancelled()) {
        k.stream.drop();
        k.session.drop();
        result = nullptr;
      }
    }
    if (!result && !k.ops.liveCancelled()) {
      if (k.o.liveDiagnostics) note("abi2 app stream begin sensor=%u", sensor);
      result = run(0);
    }
  } else {
    note("abi2 worker cancelled before hardware sensor=%u", sensor);
  }
  IOLockLock(gServeLock);
  gLiveStatus.cleanOff = !result || result->cleanOff;
  gLiveStatus.failedStep = result ? uint32_t(result->failedStep) : 0;
  gLiveStatus.guardFault = result && result->failure == StreamFailure::guard;
  gLiveStatus.smmuFault = result ? result->fault.fsr & iova::kFsrFaults : 0;
  gLiveStatus.aeSamples = result ? result->aeCount : 0;
  gLiveStatus.state = !result || result->ok ? kSm8750CameraStopped : kSm8750CameraFailed;
  if (result) recordWithdrawals(*result);
  if (gLiveStatus.guardFault || gLiveStatus.smmuFault) gHardwareUnsafe = true;
  note("abi2 live stopped sensor=%u state=%u clean=%u guard=%u smmu=%#x frames=%llu drops=%llu paced=%llu ae=%u failedStep=%d "
       "sof=%u bufdone=%u missed=%llu slotfull=%llu drained=%u targets=%u",
       sensor, gLiveStatus.state, gLiveStatus.cleanOff, gLiveStatus.guardFault, gLiveStatus.smmuFault,
       (unsigned long long)gLiveStatus.produced, (unsigned long long)gLiveStatus.dropped,
       (unsigned long long)gLiveStatus.paced, gLiveStatus.aeSamples, int(gLiveStatus.failedStep),
       result ? result->sof : 0u, result ? result->bufDone : 0u, (unsigned long long)gLiveMissed,
       (unsigned long long)gLiveSlotFull, result ? result->liveDrained : 0u, result ? result->liveTargets : 0u);
  IOBufferMemoryDescriptor *mem = gLiveMemory;
  gLiveMemory = nullptr;
  gLiveActive = false;
  IOLockWakeup(gServeLock, &gLiveStatus, false);
  IOLockUnlock(gServeLock);
  if (result) {
    k.stream.drop();
    k.session.drop();
  }
  IOLockUnlock(gSequenceLock);
  mem->release();
}

// Level 5: the camera thread waits for a user client's capture (gRequest), runs it as a level-3 sequence with the request's sensor,
// pattern and exposure loop (one frame after the loop), keeps the frame in memory type 0 and its description in gInfo, and is idle
// (everything powered down) between captures.
void Sm8750Camera::serve()
{
  gRawMem = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryKernelUserShared),
                                                     kRawCap, 1);
  gRawBytes = gRawMem ? static_cast<uint8_t *>(gRawMem->getBytesNoCopy()) : nullptr;
  memset(&gInfo, 0, sizeof gInfo);
  gInfo.version = kSm8750CameraABIVersion;
  gInfo.status = 1;
  gInfo.level = 5;
  if (!gRawBytes) {
    note("level 5: failed step=%s bytes=%llu result=%#x", gRawMem ? "raw-cpu-view" : "raw-alloc",
         (unsigned long long)kRawCap, kIOReturnNoMemory);
    if (gRawMem) gRawMem->release();
    gRawMem = nullptr;
    stage(-7, "level 5: no memory for the frame (16 MiB); no user client");
    return;
  }
  IOLockLock(gServeLock);
  gServing = true;
  IOLockUnlock(gServeLock);
  stage(7, "level 5: ready for captures (Sm8750CameraUserClient)");
  for (;;) {
    IOLockLock(gServeLock);
    while ((!gRequestPending || gRequestDone) && !gLiveActive && !gVoteWithdrawals)
      IOLockSleep(gServeLock, &gRequestPending, THREAD_UNINT);
    if (gVoteWithdrawals) {
      IOLockUnlock(gServeLock);
      finishCameraWithdrawals();   // also during PM kOff: only DRV-2 needs to finish before collapse
      continue;
    }
    if (gLiveActive) {
      const uint32_t sensor = gLiveSensor;
      IOLockUnlock(gServeLock);
      serveLive(sensor);
      continue;
    }
    const Sm8750CameraCaptureArgs q = gRequest;
    IOLockUnlock(gServeLock);
    note("level 5: capture %u: the %s, %s, exposure loop %s (target %u)", gCaptures + 1, q.sensor == kSm8750CameraFront ? "front" : "rear",
         q.pattern ? "colour bars" : "the scene", q.ae ? "on" : "off", q.aeTarget ? q.aeTarget : gArgs.aeTarget);
    const Args saved = gArgs;
    gArgs.level = 3;
    gArgs.sensor = q.sensor == kSm8750CameraFront ? 2 : 1;
    gArgs.pattern = q.pattern ? 1 : 0;
    gArgs.ae = q.ae ? 1 : 0;
    if (q.aeTarget) gArgs.aeTarget = clampArg(q.aeTarget, 16, 800);
    gArgs.frames = 1;
    gArgs.stop = 0;
    gArgs.mclk24 = 1;
    gKeepFrame = true;
    gKept = 0;
    char verdict[240];
    sequence(verdict, sizeof verdict);
    gKeepFrame = false;
    gArgs = saved;
    reportStack();
    note("level 5: capture %u: %s; %llu bytes kept (status %u)", gInfo.sequence, gInfo.verdict, (unsigned long long)gInfo.bytes,
         gInfo.status);
    IOLockLock(gServeLock);
    gRequestDone = true;
    if (gRequestAbandoned) gRequestPending = false;
    IOLockWakeup(gServeLock, &gRequestDone, false);
    IOLockUnlock(gServeLock);
  }
}

// ------------------------------------------------------------------------------------------------------- the user client
class Sm8750CameraUserClient : public IOUserClient {
  OSDeclareDefaultStructors(Sm8750CameraUserClient)

 public:
  bool initWithTask(task_t owningTask, void *securityToken, UInt32 type, OSDictionary *properties) override;
  IOReturn clientClose() override;
  void free() override;

 private:
  IOReturn liveMethod(uint32_t selector, IOExternalMethodArguments *a);
  IOReturn startLive(const Sm8750CameraLiveStartArgs &args);
  IOBufferMemoryDescriptor *ring_ = nullptr;
  uint64_t token_ = 0;
  bool admin_ = false, closed_ = false;

 public:
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *dispatch, OSObject *target,
                          void *reference) override;
  IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
};

OSDefineMetaClassAndStructors(Sm8750CameraUserClient, IOUserClient)

// The signed provider can use ABI 2. ABI 1 remains an administrator diagnostic.
bool Sm8750CameraUserClient::initWithTask(task_t owningTask, void *securityToken, UInt32 type, OSDictionary *properties)
{
  admin_ = clientHasPrivilege(securityToken, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
  if (type != 0) {
    note("camera open failed step=client-type type=%u", type);
    return false;
  }
  if (!admin_) {
    OSObject *e = IOUserClient::copyClientEntitlement(owningTask, "org.erhai.camera.client");
    const bool allowed = e == kOSBooleanTrue;
    if (e) e->release();
    if (!allowed) {
      note("camera open failed step=client-entitlement");
      return false;
    }
  }
  if (!admin_) note("abi2 entitled role user client");

  const bool initialized = IOUserClient::initWithTask(owningTask, securityToken, type, properties);
  if (!initialized) note("camera open failed step=client-init");
  return initialized;
}

IOReturn Sm8750CameraUserClient::clientClose()
{
  if (!gServeLock) return kIOReturnNotReady;
  IOLockLock(gServeLock);
  closed_ = true;
  IOReturn result = kIOReturnSuccess;
  if (token_ && token_ == gLiveToken && gLiveActive) {
    cancelLiveLocked();
    uint64_t deadline;
    clock_interval_to_deadline(4000, kMillisecondScale, &deadline);
    while (gLiveActive && token_ == gLiveToken)
      if (IOLockSleepDeadline(gServeLock, &gLiveStatus, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
        result = kIOReturnTimeout; break;
      }
  }
  IOLockUnlock(gServeLock);
  if (!isInactive()) terminate();
  return result;
}

void Sm8750CameraUserClient::free()
{
  if (ring_) ring_->release();
  IOUserClient::free();
}

IOReturn Sm8750CameraUserClient::startLive(const Sm8750CameraLiveStartArgs &args)
{
  if (args.version != kSm8750CameraLiveVersion || (args.sensor != kSm8750CameraRear && args.sensor != kSm8750CameraFront)) {
    note("abi2 start failed sensor=%u step=arguments version=%u result=%#x", args.sensor, args.version, kIOReturnBadArgument);
    return kIOReturnBadArgument;
  }
  IOLockLock(gServeLock);
  if (closed_ || token_ || gRequestPending || gLiveActive || !gServing || gSuspended || gHardwareUnsafe || gVoteWithdrawals) {
    note("abi2 start failed sensor=%u step=arbitration closed=%u token=%llu pending=%u active=%u serving=%u suspended=%u unsafe=%u result=%#x",
         args.sensor, closed_, (unsigned long long)token_, gRequestPending, gLiveActive, gServing, gSuspended, gHardwareUnsafe,
         kIOReturnBusy);
    IOLockUnlock(gServeLock);
    return kIOReturnBusy;
  }
  IOLockUnlock(gServeLock);

  const IOOptionBits options = IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryKernelUserShared);
  const uint64_t ringBytes = kSm8750CameraSlots * uint64_t(kSm8750CameraSlotBytes);
  // The ring is CPU copy transport, never a DMA target. Sharing supplies runtime
  // page alignment; an explicit alignment above page_size makes IOBMD physically
  // contiguous (16 KiB alignment did so on our 4 KiB-page kernel).
  auto *ring = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, options,
                                                          ringBytes, 1);
  if (!ring || !ring->getBytesNoCopy()) {
    note("abi2 start failed sensor=%u step=%s bytes=%llu result=%#x", args.sensor, ring ? "ring-cpu-view" : "ring-alloc",
         (unsigned long long)ringBytes, kIOReturnNoMemory);
    if (ring) ring->release();
    return kIOReturnNoMemory;
  }
  // A new mapping can be read even before the first lease.
  memset(ring->getBytesNoCopy(), 0, ringBytes);
  IOLockLock(gServeLock);
  if (closed_ || token_ || gRequestPending || gLiveActive || gSuspended || gHardwareUnsafe || gVoteWithdrawals) {
    note("abi2 start failed sensor=%u step=publish-arbitration closed=%u token=%llu pending=%u active=%u suspended=%u unsafe=%u result=%#x",
         args.sensor, closed_, (unsigned long long)token_, gRequestPending, gLiveActive, gSuspended, gHardwareUnsafe, kIOReturnBusy);
    IOLockUnlock(gServeLock);
    ring->release();
    return kIOReturnBusy;
  }
  ring_ = ring;
  ring->retain();
  gLiveMemory = ring;
  token_ = ++gLiveToken;
  gLiveSensor = args.sensor;
  gLiveStatus = {};
  gLiveMissed = gLiveSlotFull = 0;
  gLiveStatus.version = kSm8750CameraLiveVersion;
  gLiveStatus.sensor = args.sensor;
  gLiveStatus.state = kSm8750CameraStarting;
  for (auto &state : gSlotState) state = slotFree;
  gLiveStop = false;
  gLiveActive = true;
  note("abi2 ring ready sensor=%u bytes=%llu alignment=runtime-page token=%llu", args.sensor, (unsigned long long)ringBytes,
       (unsigned long long)token_);
  IOLockWakeup(gServeLock, &gRequestPending, false);
  IOLockUnlock(gServeLock);
  return kIOReturnSuccess;
}

IOReturn Sm8750CameraUserClient::liveMethod(uint32_t selector, IOExternalMethodArguments *a)
{
  if (selector == kSm8750CameraLiveStart) {
    if (!a->structureInput || a->structureInputSize != sizeof(Sm8750CameraLiveStartArgs) || a->structureOutputSize) {
      note("abi2 start failed step=method-layout input=%u output=%u result=%#x", a->structureInputSize, a->structureOutputSize,
           kIOReturnBadArgument);
      return kIOReturnBadArgument;
    }
    Sm8750CameraLiveStartArgs args;
    memcpy(&args, a->structureInput, sizeof args);
    return startLive(args);
  }
  Sm8750CameraLiveReleaseArgs release = {};
  if (selector == kSm8750CameraLiveRelease) {
    if (!a->structureInput || a->structureInputSize != sizeof release || a->structureOutputSize)
      return kIOReturnBadArgument;
    memcpy(&release, a->structureInput, sizeof release);
    if (release.version != kSm8750CameraLiveVersion || release.slot >= kSm8750CameraSlots) return kIOReturnBadArgument;
  } else {
    const size_t size = selector == kSm8750CameraLiveWait ? sizeof(Sm8750CameraLiveFrame) : sizeof(Sm8750CameraLiveStatus);
    if (a->structureInputSize || !a->structureOutput || a->structureOutputSize != size) return kIOReturnBadArgument;
  }

  IOLockLock(gServeLock);
  IOReturn rc = kIOReturnNotOpen;
  if (closed_ || !token_ || token_ != gLiveToken) {
    IOLockUnlock(gServeLock);
    return rc;
  }
  switch (selector) {
  case kSm8750CameraLiveStop: {
    cancelLiveLocked();
    uint64_t deadline;
    clock_interval_to_deadline(4000, kMillisecondScale, &deadline);
    while (gLiveActive && token_ == gLiveToken) {
      if (IOLockSleepDeadline(gServeLock, &gLiveStatus, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) break;
    }
    rc = token_ != gLiveToken ? kIOReturnNotOpen : gLiveActive ? kIOReturnTimeout : kIOReturnSuccess;
    if (!rc) memcpy(a->structureOutput, &gLiveStatus, sizeof gLiveStatus);
    break;
  }
  case kSm8750CameraLiveInfo:
    memcpy(a->structureOutput, &gLiveStatus, sizeof gLiveStatus);
    rc = kIOReturnSuccess;
    break;
  case kSm8750CameraLiveWait: {
    uint64_t deadline;
    clock_interval_to_deadline(250, kMillisecondScale, &deadline);
    while (!closed_ && gLiveActive && !gLiveStop && token_ == gLiveToken) {
      const unsigned best = leaseOldest(gSlotState, gSlots);
      if (best < kSm8750CameraSlots) {
        memcpy(a->structureOutput, &gSlots[best], sizeof(Sm8750CameraLiveFrame));
        rc = kIOReturnSuccess;
        break;
      }
      const auto wake = IOLockSleepDeadline(gServeLock, &gLiveStatus, deadline, THREAD_ABORTSAFE);
      if (wake != THREAD_AWAKENED) {
        rc = wake == THREAD_TIMED_OUT ? kIOReturnTimeout : kIOReturnAborted;
        break;
      }
    }
    break;
  }
  case kSm8750CameraLiveRelease:
    rc = kIOReturnBadArgument;
    if (releaseLease(gSlotState, gSlots, release)) rc = kIOReturnSuccess;
    break;
  default: rc = kIOReturnUnsupported; break;
  }
  IOLockUnlock(gServeLock);
  return rc;
}


// One capture: posted to the camera thread, waited for (at most the request's timeout); one at a time.
static IOReturn capture(const Sm8750CameraCaptureArgs &args, Sm8750CameraFrameInfo &out)
{
  IOLockLock(gServeLock);
  if (!gServing) {
    IOLockUnlock(gServeLock);
    return kIOReturnNotReady;
  }
  if (gRequestPending || gLiveActive || gSuspended || gHardwareUnsafe || gVoteWithdrawals) {
    IOLockUnlock(gServeLock);
    return kIOReturnBusy;
  }
  gRequest = args;
  gRequestDone = false;
  gRequestAbandoned = false;
  gRequestResult = kIOReturnSuccess;
  gRequestPending = true;
  IOLockWakeup(gServeLock, &gRequestPending, false);
  uint64_t deadline = 0;
  clock_interval_to_deadline(args.timeoutMs ? args.timeoutMs : 20000, kMillisecondScale, &deadline);
  while (!gRequestDone) {
    if (IOLockSleepDeadline(gServeLock, &gRequestDone, deadline, THREAD_UNINT) == THREAD_TIMED_OUT && !gRequestDone) {
      gRequestAbandoned = true;
      IOLockUnlock(gServeLock);
      return kIOReturnTimeout;   // the capture goes on; a later info call reads its result
    }
  }
  const IOReturn result = gRequestResult;
  if (!result) out = gInfo;
  gRequestPending = false;
  IOLockUnlock(gServeLock);
  return result;
}

IOReturn Sm8750CameraUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *,
                                                void *)
{
  if (!a || a->scalarInputCount || a->scalarOutputCount || !gServeLock) {
    note("camera method failed selector=%u step=method-arguments result=%#x", selector, kIOReturnBadArgument);
    return kIOReturnBadArgument;
  }
  if (selector >= kSm8750CameraLiveStart && selector <= kSm8750CameraLiveRelease) return liveMethod(selector, a);
  if (!admin_ && selector != kSm8750CameraInfo) return kIOReturnNotPrivileged;
  if (!a->structureOutput || a->structureOutputSize < sizeof(Sm8750CameraFrameInfo)) return kIOReturnBadArgument;
  Sm8750CameraFrameInfo info;
  IOReturn rc = kIOReturnSuccess;
  switch (selector) {
  case kSm8750CameraInfo:
    IOLockLock(gServeLock);
    info = gInfo;
    IOLockUnlock(gServeLock);
    break;
  case kSm8750CameraCapture: {
    Sm8750CameraCaptureArgs args;
    if (!a->structureInput || a->structureInputSize != sizeof args) return kIOReturnBadArgument;
    memcpy(&args, a->structureInput, sizeof args);
    if (args.version != kSm8750CameraABIVersion || (args.sensor != kSm8750CameraRear && args.sensor != kSm8750CameraFront))
      return kIOReturnBadArgument;
    rc = capture(args, info);
    if (rc) return rc;
    break;
  }
  default:
    return kIOReturnUnsupported;
  }
  memcpy(a->structureOutput, &info, sizeof info);
  a->structureOutputSize = sizeof info;
  return rc;
}

IOReturn Sm8750CameraUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
  if (!gServeLock) return kIOReturnNotReady;
  IOLockLock(gServeLock);
  IOBufferMemoryDescriptor *buffer = nullptr;
  if (!closed_) {
    if (type == kSm8750CameraMemoryRing) buffer = ring_;
    if (type == kSm8750CameraMemoryRaw && admin_ && gServing) buffer = gRawMem;
  }
  if (buffer) buffer->retain();
  IOLockUnlock(gServeLock);
  if (!buffer) {
    note("camera map failed type=%u step=memory-descriptor result=%#x", type, kIOReturnBadArgument);
    return kIOReturnBadArgument;
  }
  *memory = buffer;
  *options = kIOMapReadOnly;
  return kIOReturnSuccess;
}

// Block new capture requests and signal live cancellation before waiting for the hardware sequence.
IOReturn Sm8750Camera::setPowerState(unsigned long state, IOService *)
{
  const bool off = state == pianopower::kOff;
  if (gServeLock) {
    IOLockLock(gServeLock);
    gSuspended = off;
    if (off && gLiveActive) cancelLiveLocked();
    IOLockUnlock(gServeLock);
  }
  if (off && gSequenceLock) {
    IOLockLock(gSequenceLock);
    IOLockUnlock(gSequenceLock);
  }
  return pianopower::kAckNow;
}
