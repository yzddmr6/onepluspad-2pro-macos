// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Gpu's IOKit side:
//  - Sm8750Gpu, matched on the platform expert like Sm8750Dwc3/Sm8750Power: probe() declines without sm8750-gpu=2, and then nothing is
//    mapped, read or published. The staged bring-up S0..S10 (Adreno830Start.cpp) runs on a kernel thread of its own once the stock
//    firmware was handed over, never in matching.
//  - AGXAccelerator: the macOS accelerator, an ordinary IOAccelerator subclass of IOGraphicsFamily. Its personality matches the
//    NativeAdrenoGpuPublished service the driver's S9 registers (only after S0..S8 passed) and carries MetalPluginName
//    TurnipMetal / MetalPluginClassName TurnipMetalDevice, the VM's plugin contract; opens go to
//    core/GpuUserClient.cpp. Without a starter class or virtio-gpu paths (provenance:
//    ../UPSTREAM).
//  - The BootProgress hooks the driver calls (strong definitions; tools/build-support/coalesce-weak.py drops the driver's weak defaults):
//    status rows and stage results, through a line ring that a logger thread prints (see the ring below).
//  The GPU's events (recoveries and their snapshot, page faults) are printed as "Sm8750Gpu: gpu ..." through the same ring.
//  2026-11-11 (docs/drivers/gpu.md "System suspend", "The LLCC island", "Ceiling slots"):
//  - "sm8750-llcc-island-ready": whether the ADSP's slice of the system cache is reserved;
//  - sm8750-gpu-suspend=1 (A830Suspend.h): in the power tree once the GPU runs; kOff powers it down (the full slumber), the platform
//    sleep action lowers its host votes, the wake action puts them back, kOn wakes it;
//  - "sm8750-gpu-ceiling" with one slot per caller (Sm8750GpuCeiling.h), the lowest wins; sm8750-gpu-ceiling-clients.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <LogLine.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/graphics/IOAccelerator.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <mach/vm_param.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
SYSCTL_DECL(_machdep);
extern "C" uint32_t erhai_gpu_max_mhz(void);
extern "C" uint32_t erhai_gpu_irq_control(int);
extern "C" uint32_t erhai_gpu_irq_active(void);
extern "C" uint64_t erhai_gpu_irq_diagnostic(unsigned);
#include "BootArg.h"
#include "Sm8750Gpu.h"
#include "VendorFirmware.h"
#include "Sm8750GpuRows.h"
#include "A830Idle.h"
#include "A830Dcvs.h"
#include "Adreno830Status.h"
#include "Adreno830Device.h"
#include "A830Recovery.h"
#include "Adreno830Scale.h"
#include "GpuFrame.h"
#include "GpuUserClient.h"
#include "Sm8750BandwidthVotes.h"
#include <IOKit/IODeviceTreeSupport.h>
#include "FrameTrace.h"               // erhai: machdep.erhai_trace_gpu_on, the frame timeline ring (off by default)
extern "C" ErhaiTraceRing erhai_trace_gpu;
ErhaiTraceRing erhai_trace_gpu={0,32768,0,nullptr};
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#define SM8750_SCM_LOCK_KERNEL 1
#include <Sm8750ScmLock.h>
#include <Sm8750PowerContract.h>
#include "A830Suspend.h"
#include "A830RsccSnap.h"
#include "A830PowerState.h"
#include "Sm8750GpuCeiling.h"
#include "Sm8750GpuIdle.h"
#include "Sm8750GpuSysctl.h"

extern "C" uint64_t gPhysBase,gPhysSize,gDramBase;
#include <Sm8750DisplayFollow.h>

SYSCTL_DECL(_machdep);

extern "C" const Adreno830Board *sm8750_a830_board(void);

extern "C" int vsnprintf(char *, size_t, const char *, va_list) __attribute__((format(printf, 3, 0)));

namespace {
char gRows[Adreno830StatusRows][Adreno830StatusRowBytes];

const char *stageName(unsigned stage)
{
  static const char *const names[] = {"S0 inputs", "S1 power", "S2 secure CX", "S3 SMMU", "S4 firmware memory", "S5 GMU/HFI",
                                      "S6 CP", "S7 ZAP", "S8 fence", "S9 Metal", "S10 DCVS"};
  return stage < sizeof names / sizeof names[0] ? names[stage] : stage == A830SRunning ? "running" : "?";
}
}  // namespace

extern "C" void sm8750_a830_note(const char *format, ...)
{
  char line[erhai_log::kFormatBufSize];
  va_list ap;
  va_start(ap, format);
  const int n = vsnprintf(line, sizeof line, format, ap);
  va_end(ap);
  if (n < 0) line[0] = '\0';
  erhai_log::logLine("Sm8750Gpu: ", line);
}

// ---- the line ring ----------------------------------------------------------------------------------------------------------------
// The driver calls its BootProgress hooks in contexts where nothing may be printed: the status rows come under the status block's spin
// lock, and os_log_with_args must not run with interrupts off. The hooks only copy their line into this ring, and the logger thread
// prints it. A push wakes the logger; it also looks once a second (the canary, the held rows). A full ring drops lines and counts them.
namespace {
enum : unsigned { RingLines = 2048, RingBytes = 160 };
struct LineRing {
  char (*text)[RingBytes];
  uint32_t head, tail, drops, lock;
};
LineRing gRing;
volatile uint32_t gLoggerWaiting;  // the logger is (about to be) blocked on it: a push wakes it

uintptr_t ringLock()
{
  const uintptr_t irq = uintptr_t(ml_set_interrupts_enabled(FALSE));
  while (__atomic_exchange_n(&gRing.lock, 1u, __ATOMIC_ACQUIRE)) {
  }
  return irq;
}
void ringUnlock(uintptr_t irq)
{
  __atomic_store_n(&gRing.lock, 0u, __ATOMIC_RELEASE);
  ml_set_interrupts_enabled(boolean_t(irq));
}

// Any context but a primary interrupt handler; never blocks, never prints.
void ringPush(const char *prefix, const char *text, size_t length)
{
  if (!gRing.text) return;
  const uintptr_t irq = ringLock();
  if (gRing.head - gRing.tail >= RingLines) {
    gRing.drops++;
  } else {
    char *line = gRing.text[gRing.head % RingLines];
    size_t n = 0;
    while (prefix[n] && n < RingBytes - 1) {
      line[n] = prefix[n];
      n++;
    }
    for (size_t i = 0; i < length && text[i] && n < RingBytes - 1; ++i) line[n++] = text[i];
    line[n] = 0;
    gRing.head++;
  }
  ringUnlock(irq);
  // The line is in (head stored) before the logger's state is read; the logger stores its state before it reads head: one of the
  // two sees the other (seq_cst on both sides), so no line waits for the logger's next look.
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (__atomic_load_n(&gLoggerWaiting, __ATOMIC_RELAXED)) thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gLoggerWaiting)));
}

bool ringPending()
{
  const uintptr_t irq = ringLock();
  const bool any = gRing.tail != gRing.head;
  ringUnlock(irq);
  return any;
}

bool ringPop(char *out, uint32_t *drops)
{
  const uintptr_t irq = ringLock();
  const bool any = gRing.tail != gRing.head;
  if (any) {
    memcpy(out, gRing.text[gRing.tail % RingLines], RingBytes);
    gRing.tail++;
  }
  *drops = gRing.drops;
  gRing.drops = 0;
  ringUnlock(irq);
  return any;
}

// The console mailbox canary: the kernel mirrors the console into pstore-console=<addr> (cvp@9cb00000, outside XNU's
// DRAM). Across a reset its DRAM decays (1 -> 0, worse when hot), which a dump shows as a damaged signature; during the run nothing
// decays, so a signature word that changes while XNU runs is a real overwrite (by a device, a GPU stream reaching memory untranslated
// above all: sm8750_a830_smmu_routes). The logger reads the word once a second through its own read-only uncached mapping.
struct Canary {
  IOMemoryMap *map;
  volatile const uint32_t *word;
  uint64_t phys;
  uint32_t expected, changes;
};
Canary gCanary;

void canaryStart()
{
  uint64_t base = 0;
  if (!PE_parse_boot_argn("pstore-console", &base, sizeof base) || !base || (base & 0xfff)) return;
  IODeviceMemory *memory = IODeviceMemory::withRange(base, 0x1000);
  gCanary.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly) : nullptr;
  if (memory) memory->release();
  if (!gCanary.map) return;
  gCanary.word = reinterpret_cast<volatile const uint32_t *>(gCanary.map->getVirtualAddress());
  gCanary.phys = base;
  gCanary.expected = *gCanary.word;
  IOLog("Sm8750Gpu: console mailbox canary at %#llx: signature %#x (watched once a second; a change while XNU runs is an overwrite)\n",
        base, gCanary.expected);
}

void canaryCheck()
{
  if (!gCanary.word) return;
  const uint32_t now = *gCanary.word;
  if (now == gCanary.expected) return;
  gCanary.changes++;
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  IOLog("Sm8750Gpu: CONSOLE MAILBOX OVERWRITTEN at %#llx while running (t=%llu s, change %u): signature %#x -> %#x; GPU %s\n", gCanary.phys,
        ns / 1000000000ull, gCanary.changes, gCanary.expected, now, adreno830_running() ? "running" : "not running");
  gCanary.expected = now;
}

void flushHeldRows();   // the status rows held back (below)

// The logger's wait between passes: woken by a push (ringPush) or at the next once-a-second look (deadline).
void loggerWait(uint64_t deadline)
{
  const wait_result_t w = assert_wait_deadline(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gLoggerWaiting)), THREAD_UNINT, deadline);
  __atomic_store_n(&gLoggerWaiting, 1u, __ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (ringPending()) {
    if (w == THREAD_WAITING) clear_wait(current_thread(), THREAD_AWAKENED);
  } else if (w == THREAD_WAITING) {
    thread_block(THREAD_CONTINUE_NULL);
  }
  __atomic_store_n(&gLoggerWaiting, 0u, __ATOMIC_RELAXED);
}

void logger(void *, wait_result_t)
{
  char line[RingBytes];
  canaryStart();
  uint64_t idlePeriod = 0, lastLook = mach_absolute_time();
  nanoseconds_to_absolutetime(10000000000ull, &idlePeriod);
  for (;;) {
    uint32_t drops = 0;
    while (ringPop(line, &drops)) {
      if (drops) IOLog("Sm8750Gpu: (%u lines dropped: the ring was full)\n", drops);
      erhai_log::logLine("Sm8750Gpu: ", line);
    }
    if (drops) IOLog("Sm8750Gpu: (%u lines dropped: the ring was full)\n", drops);
    // Every 10 s when idle (matching gRowEvery): canary check and held rows.
    const uint64_t now = mach_absolute_time();
    if (now - lastLook >= idlePeriod) {
      lastLook = now;
      canaryCheck();
      flushHeldRows();
    }
    loggerWait(lastLook + idlePeriod);
  }
}
}  // namespace

// ---- BootProgress hooks (Adreno830Status.h): into the ring only ------------------------------------------------------------------
// The overlay rows: each row whose text changed (row 0 the summary, rows 1-3 the diagnostic page of sm8750-gpu-status=2). Once the GPU
// runs ("GPU RUN ..."), the rows change every second (submissions, clock, temperature, the queue figures): the login run printed two
// of them a second for the whole session. From then on a row is printed when it changed and 10 s have passed since it was last, or at
// once when row 0's state (its second word: RUN, LOST, ...) or its fault or hang count changed; a row held back is printed by the
// logger thread when its 10 s are up, so the last state of an idle GPU still shows. Before the GPU runs (the bring-up) every change
// is printed at once, as before. Under the ring's lock (the hook runs under the status block's spin lock, the logger beside it).
namespace {
enum : unsigned { RowSlots = Adreno830StatusRows < 4 ? Adreno830StatusRows : 4 };
const char *const kRowPrefixes[] = {"row0 ", "row1 ", "row2 ", "row3 "};
char gRowHeld[RowSlots][Adreno830StatusRowBytes];
bool gRowPending[RowSlots];
uint64_t gRowShownAt[RowSlots];
uint64_t gRowEvery;   // 10 s in mach_absolute_time units (set by start())

}  // namespace

extern "C" void boot_progress_gpu_rows(const char (*rows)[Adreno830StatusRowBytes], unsigned count)
{
  char out[RowSlots][Adreno830StatusRowBytes];
  bool show[RowSlots] = {};
  const bool running = count && !strncmp(rows[0], "GPU RUN ", 8);
  const uint64_t now = mach_absolute_time();
  const uintptr_t irq = ringLock();
  for (unsigned i = 0; i < count && i < RowSlots; ++i) {
    if (!memcmp(gRows[i], rows[i], Adreno830StatusRowBytes)) {
      gRowPending[i] = false;   // back to what the console shows
      continue;
    }
    bool due = !running || !gRowEvery || now - gRowShownAt[i] >= gRowEvery;
    if (!due && i == 0) due = Sm8750GpuRowZeroStateChanged(gRows[0], rows[0], Adreno830StatusRowBytes);
    if (due) {
      memcpy(gRows[i], rows[i], Adreno830StatusRowBytes);
      gRows[i][Adreno830StatusRowBytes - 1] = 0;
      memcpy(out[i], gRows[i], Adreno830StatusRowBytes);
      gRowShownAt[i] = now;
      gRowPending[i] = false;
      show[i] = true;
    } else {
      memcpy(gRowHeld[i], rows[i], Adreno830StatusRowBytes);
      gRowHeld[i][Adreno830StatusRowBytes - 1] = 0;
      gRowPending[i] = true;
    }
  }
  ringUnlock(irq);
  for (unsigned i = 0; i < RowSlots; ++i)
    if (show[i]) ringPush(kRowPrefixes[i], out[i], Adreno830StatusRowBytes);
}

namespace {
// The logger's once-a-second look: a row held back for 10 s is printed now.
void flushHeldRows()
{
  char out[RowSlots][Adreno830StatusRowBytes];
  bool show[RowSlots] = {};
  const uint64_t now = mach_absolute_time();
  const uintptr_t irq = ringLock();
  for (unsigned i = 0; i < RowSlots; ++i) {
    if (!gRowPending[i] || (gRowEvery && now - gRowShownAt[i] < gRowEvery)) continue;
    memcpy(gRows[i], gRowHeld[i], Adreno830StatusRowBytes);
    memcpy(out[i], gRowHeld[i], Adreno830StatusRowBytes);
    gRowShownAt[i] = now;
    gRowPending[i] = false;
    show[i] = true;
  }
  ringUnlock(irq);
  for (unsigned i = 0; i < RowSlots; ++i)
    if (show[i]) ringPush(kRowPrefixes[i], out[i], Adreno830StatusRowBytes);
}
}  // namespace

// The GPU's event lines (Adreno830Status.h), whatever sm8750-gpu-status says.
extern "C" void boot_progress_gpu_event(const char *text)
{
  if (text) ringPush("gpu ", text, RingBytes);
}
// The hang verdict's snapshot (A830Recovery): what a hang after login has to be read from.
extern "C" void adreno830_board_hang_snapshot(const A830HangSnapshot *s)
{
  static const char *const causes[] = {"none", "hang detect", "CP HW error", "watchdog: no progress", "GMU fault", "GMU watchdog",
                                       "WPTR fence", "self-test", "slumber", "wake", "HFI"};
  using u64 = unsigned long long;
  char line[176];
  snprintf(line, sizeof line, "hang snapshot 1/3: %s (detail %#llx), fence %u of %u submitted, RBBM %08x/%08x INT0 %08x, CX %s GX %s",
           s->cause < sizeof causes / sizeof causes[0] ? causes[s->cause] : "?", u64(s->detail), s->fence, s->lastSubmitted,
           s->rbbmStatus, s->rbbmStatus1, s->int0Status, s->cxOn ? "on" : "off", s->gxOn ? "on" : "off");
  boot_progress_gpu_event(line);
  snprintf(line, sizeof line, "hang snapshot 2/3: RPTR %u WPTR %u, BR IB1 %#llx+%u IB2 %#llx+%u, RL error %08x %08x", s->cpRptr, s->cpWptr,
           u64(s->ib1Base), s->ib1Rem, u64(s->ib2Base), s->ib2Rem, s->cpRlError[0], s->cpRlError[1]);
  boot_progress_gpu_event(line);
  snprintf(line, sizeof line, "hang snapshot 3/3: BR hw %08x int %08x pipe %08x prot %08x, BV hw %08x int %08x, GPU bank FSR %08x FAR %#llx"
           " UCHE client %u", s->pipeHwFault[0], s->pipeIntStatus[0], s->pipeStatus[0], s->pipeProtect[0], s->pipeHwFault[1],
           s->pipeIntStatus[1], s->smmuFsr[0], u64(s->smmuFar[0]), s->ucheClientPf);
  boot_progress_gpu_event(line);
}

// The kernel-wide secure-call lock (package/include/Sm8750ScmLock.h, docs/scm-lock.md). Sm8750Gpu owns the word, as it owns the DRV-2
// word: it links before every other user, which import this single copy (their descriptors name org.erhai.driver.Sm8750Gpu as a
// library). Its own calls take it through adreno830_board_scm_hold: around every yielding request of the driver's Sm8750Scm (its
// ops->lock/unlock, after/before its SCM mutex) and once around the ZAP's PAS 13 sequence (init_image .. auth_and_reset).
extern "C" volatile uint32_t sm8750_scm_owner;
volatile uint32_t sm8750_scm_owner = 0;
namespace {
SM8750_SCM_KERNEL_LOCK(gScmLock, Sm8750ScmTagA830, "Sm8750Gpu");
}  // namespace
extern "C" void adreno830_board_scm_hold(int take)
{
  if (take) sm8750_scm_kernel_take(&gScmLock);
  else sm8750_scm_kernel_give(&gScmLock);
}

// The WCN7860 PMU's shared rails (package/include/Sm8750WcnRails.h, docs/drivers/bluetooth.md §7.1): the state and lock words of the
// two radios' drivers (Sm8750Wifi, Sm8750Bluetooth), kept here for the same reason as the words above: Sm8750Gpu links before both,
// which import this single copy. Sm8750Gpu itself never touches them.
extern "C" volatile uint32_t sm8750_wcn_rails_state;
volatile uint32_t sm8750_wcn_rails_state = 0;
extern "C" volatile uint32_t sm8750_wcn_pmu_owner;
volatile uint32_t sm8750_wcn_pmu_owner = 0;

// The shared multimedia votes (package/include/Sm8750MmVotes.h, docs/drivers/camera.md §4.3.1): MXC, MMCX and BCM MM1 on apps DRV-2,
// reference-counted between Sm8750Video and Sm8750Camera (the display's floor in its own word): the lock and the state words, kept
// here for the same reason as the words above. Sm8750Gpu itself never touches them (it votes none of the three).
extern "C" volatile uint32_t sm8750_mm_votes_owner;
volatile uint32_t sm8750_mm_votes_owner = 0;
extern "C" volatile uint32_t sm8750_mm_votes[32];
volatile uint32_t sm8750_mm_votes[32] = {};

namespace {
__attribute__((format(printf, 1, 2))) void gpuLine(const char *format, ...)
{
  char line[RingBytes];
  va_list ap;
  va_start(ap, format);
  vsnprintf(line, sizeof line, format, ap);
  va_end(ap);
  boot_progress_gpu_event(line);
}
}  // namespace

extern "C" void adreno830_board_idle_event(const A830IdleEvent *e)
{
  if (!e) return;
  switch (e->kind) {
  case A830IdleEventSlumber:
    gpuLine("idle -> slumber after %llu ms quiet (#%u, entry %u us); votes CX %#x MX %#x DDR %u MB/s, %u in each channel",
            (unsigned long long)e->ms, e->count, e->us, e->cxVlvl, e->mxVlvl, e->ddrAverage / 1000, e->ddrPeak / 1000);
    break;
  case A830IdleEventWake:
    gpuLine("wake after %llu ms asleep (#%u): the wake took %u.%03u ms (what the first submission waited)", (unsigned long long)e->ms,
            e->count, e->us / 1000, e->us % 1000);
    break;
  case A830IdleEventFloor:
    gpuLine("idle: the boot's votes %s (rpmh %d): DDR %u MB/s, %u in each channel, CX %#x MX %#x; the GMU votes the GPU's own",
            e->result ? "could not drop" : "went to what is needed", e->result, e->ddrAverage / 1000, e->ddrPeak / 1000, e->cxVlvl, e->mxVlvl);
    break;
  case A830IdleEventSummary:
    gpuLine("idle last %llu s: slumbers %u, wakes %u, longest wake %u.%03u ms", (unsigned long long)(e->ms / 1000), e->slumbers, e->wakes,
            e->maxWakeUs / 1000, e->maxWakeUs % 1000);
    break;
  default:
    break;
  }
}
extern "C" void boot_progress_display_status(const char *detail, uint64_t value)
{
  char text[96];
  snprintf(text, sizeof text, "%s %#llx", detail ? detail : "-", value);
  ringPush("status ", text, sizeof text);
}
extern "C" void sm8750_a830_report(IOReturn result)
{
  const Adreno830Status &s = adreno830_status;
  sm8750_a830_note("adreno830_start: %#x; stage %u (%s) state %u step %#x reason %u ioreturn %#x reg %#llx value %#llx expect %#llx",
                  result, s.stage, stageName(s.stage), s.state, s.step, s.reason, s.ioreturn, s.reg, s.value, s.expect);
  const Adreno830Failure *f = adreno830_last_failure();
  if (f && (f->stage || f->step || f->reason || f->ior))
    sm8750_a830_note("last failure: S%u step %#x reason %u ior %#x reg %#llx value %#llx expect %#llx", f->stage, f->step, f->reason,
                    f->ior, f->reg, f->value, f->expect);
  sm8750_a830_note("S0 facts: soc %u feature %#x speed-bin %#x boot %u ms; aux0 %#llx aux1 %#llx", s.soc_id,
                  s.feature_code, s.speed_bin, s.boot_ms, s.aux[0], s.aux[1]);
  for (unsigned i = 0; i < A830StageCount; ++i)
    if (s.stage_us[i]) sm8750_a830_note("stage %s: %u us", stageName(i), s.stage_us[i]);
  for (unsigned i = 0; i < Adreno830StatusRows; ++i)
    if (s.rows[i][0]) sm8750_a830_note("row%u %.*s", i, int(Adreno830StatusRowBytes), s.rows[i]);
}

// ---- the LLCC island slice --------------------------------------------------------------------------------------------------------
// ISLAND1 (SCID 12), the ADSP's island cache: the kernel reserves its ways before the ADSP starts (sm8750_pm.c), and a write after that
// is an SError. Read only here, for "sm8750-llcc-island-ready" (Sm8750PowerContract.h sm8750power::llccIslandReady).
namespace {
constexpr uint64_t kIslandAttr0 = 0x26800000 + 0x41000 + 64 * 12;   // llcc-qcom.c LLCC_V6_TRP_ATTR0_CFGn; ATTR1 at +8
volatile const uint32_t *gIsland;

bool islandReady()
{
  const volatile uint32_t *attr = __atomic_load_n(&gIsland, __ATOMIC_ACQUIRE);
  return attr && attr[0] == 0x7fffffff && attr[2] == 0;   // every way reserved, none a bonus way
}

void islandStart()
{
  IODeviceMemory *memory = IODeviceMemory::withRange(kIslandAttr0 & ~0xfffull, 0x1000);
  IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly) : nullptr;
  OSSafeReleaseNULL(memory);
  if (!map) return;
  __atomic_store_n(&gIsland, reinterpret_cast<volatile const uint32_t *>(map->getVirtualAddress() + (kIslandAttr0 & 0xfff)), __ATOMIC_RELEASE);
  sm8750_a830_note("llcc: island %s", islandReady() ? "reserved" : "NOT reserved: the audio driver keeps the ADSP's clock votes");
}
}  // namespace

// machdep.sm8750_gpu_memory: what the GPU holds and for whom (GpuDevice::describe).
namespace {
int sysctlGpuMemory(struct sysctl_oid *,void *,int,struct sysctl_req *req)
{
  if(req->newptr)return EPERM;
  GpuDevice *device=GpuStarted();
  if(!device)return SYSCTL_OUT(req,"none\n",6);
  constexpr size_t kBytes=8192;
  if(!req->oldptr)return SYSCTL_OUT(req,nullptr,kBytes);
  char *text=static_cast<char *>(IOMallocData(kBytes));
  if(!text)return ENOMEM;
  const int error=SYSCTL_OUT(req,text,device->describe(text,kBytes)+1);
  IOFreeData(text,kBytes);
  return error;
}
// machdep.sm8750_bandwidth: who needs how much of the DRAM and what is voted for it (Sm8750Bandwidth.h), and the rails' votes.
int sysctlBandwidth(struct sysctl_oid *,void *,int,struct sysctl_req *req)
{
  if(req->newptr)return EPERM;
  static const char *const names[SM8750_BANDWIDTH_USERS]={"display","external display","storage","cpu0","cpu1"};
  Sm8750BandwidthVotes &votes=Sm8750Bandwidth();
  const Sm8750BandwidthVotes::Report r=votes.report();
  uint32_t cx=0,mx=0;
  adreno830_host_votes(&cx,&mx);
  char text[400];
  int used=snprintf(text,sizeof text,"voted %u MB/s, %u in each channel%s; raised %u, lowered %u, failed %u; CX %#x MX %#x\n",r.sent.average/1000,
                    r.sent.peak/1000,r.parked?" (asleep)":"",r.raised,r.lowered,r.failed,cx,mx);
  for(unsigned user=0;user<SM8750_BANDWIDTH_USERS;++user) {
    const Sm8750BandwidthRate need=votes.needOf(user);
    used+=snprintf(text+used,sizeof text-size_t(used),"%s %u MB/s, %u in each channel\n",names[user],need.average/1000,need.peak/1000);
  }
  return SYSCTL_OUT(req,text,size_t(used)+1);
}
void registerBandwidth()
{
  static struct sysctl_oid oid;
  oid.oid_parent=&sysctl__machdep_children;oid.oid_number=OID_AUTO;
  oid.oid_kind=int(CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_OID2);
  oid.oid_name="sm8750_bandwidth";oid.oid_handler=sysctlBandwidth;oid.oid_fmt="A";
  oid.oid_descr="who needs how much of the DRAM, and the votes for it";
  oid.oid_version=SYSCTL_OID_VERSION;sysctl_register_oid(&oid);
}
// machdep.sm8750_gpu_busy (read-only, gpu-boost342c): the frame-weighted counters an A/B diffs between its marks (A830DcvsStats).
int sysctlGpuBusy(struct sysctl_oid *,void *,int,struct sysctl_req *req)
{
  if(req->newptr)return EPERM;
  A830DcvsBusy v;
  if(!adreno830_dcvs_busy(&v))return SYSCTL_OUT(req,"none\n",6);
  char line[640];
  size_t used=0;
  const auto add=[&](const char *format,auto... values) {
    const int n=snprintf(line+used,sizeof line-used,format,values...);
    if(n>0)used+=size_t(n)<sizeof line-used?size_t(n):sizeof line-used-1;
  };
  add("busy_us %llu low_busy_us %llu submits %u bursts %u low_submits %u ms_at_mhz",(unsigned long long)(v.busyNs/1000),
      (unsigned long long)(v.lowBusyNs/1000),v.submits,v.bursts,v.lowSubmits);
  for(unsigned i=0;i<v.levels;++i)add(" %u:%llu",v.level[i].mhz,(unsigned long long)(v.level[i].ns/1000000));
  add("%s","\n");
  return SYSCTL_OUT(req,line,used+1);
}
void registerGpuBusy()
{
  static struct sysctl_oid oid;
  oid.oid_parent=&sysctl__machdep_children;oid.oid_number=OID_AUTO;
  oid.oid_kind=int(CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_OID2);
  oid.oid_name="sm8750_gpu_busy";oid.oid_handler=sysctlGpuBusy;oid.oid_fmt="A";
  oid.oid_descr="GPU busy time (all, at the lowest level), submissions, bursts, burst submissions at the lowest level, time at each clock (0: asleep)";
  oid.oid_version=SYSCTL_OID_VERSION;sysctl_register_oid(&oid);
}
void registerGpuMemory()
{
  static struct sysctl_oid oid;
  oid.oid_parent=&sysctl__machdep_children;oid.oid_number=OID_AUTO;
  oid.oid_kind=int(CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_OID2);
  oid.oid_name="sm8750_gpu_memory";oid.oid_handler=sysctlGpuMemory;oid.oid_fmt="A";
  oid.oid_descr="GPU memory held, surfaces, page faults and every client's bytes and unfinished jobs";
  oid.oid_version=SYSCTL_OID_VERSION;sysctl_register_oid(&oid);
}
// ---- the recovery's counters: machdep.sm8750_gpu_recovery (read only) ------------------------------------------------------------------
int sysctlGpuRecovery(struct sysctl_oid *,void *,int,struct sysctl_req *req)
{
  if(req->newptr)return EPERM;
  A830RecoveryStats s{};
  if(!adreno830_recovery_stats(&s))return SYSCTL_OUT(req,"none\n",6);
  char line[sm8750gpu::kRecoverySnapshotBytes];
  const size_t bytes=sm8750gpu::recoverySnapshot(line,s);
  return bytes?SYSCTL_OUT(req,line,bytes):EIO;
}
void registerGpuRecovery()
{
  static struct sysctl_oid stats;
  stats.oid_parent=&sysctl__machdep_children;stats.oid_number=OID_AUTO;
  stats.oid_kind=int(CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_OID2);
  stats.oid_name="sm8750_gpu_recovery";stats.oid_handler=sysctlGpuRecovery;stats.oid_fmt="A";
  stats.oid_descr="GPU recovery counters: lost, recoveries, replays, jobs replayed and failed, step failures, last and longest gate-to-open time (us), "
                  "the lost cause";
  stats.oid_version=SYSCTL_OID_VERSION;sysctl_register_oid(&stats);
}
} // namespace

// ---- the GPU's ceiling slots (Sm8750GpuCeiling.h) ---------------------------------------------------------------------------------
namespace {
IOLock *gCeilingLock;
sm8750gpu::CeilingSlots gCeiling;
uint32_t gCeilingChanges;

IOReturn ceilingSet(uintptr_t client, uintptr_t khz)
{
  if (gCeilingLock) IOLockLock(gCeilingLock);
  bool changed = false;
  if (!gCeiling.set(client, khz, &changed)) {
    if (gCeilingLock) IOLockUnlock(gCeilingLock);
    return kIOReturnBadArgument;
  }
  const sm8750gpu::CeilingSlots now = gCeiling;
  if (changed) adreno830_dcvs_set_ceiling(now.effective);
  const uint32_t n = changed ? ++gCeilingChanges : 0;
  if (gCeilingLock) IOLockUnlock(gCeilingLock);
  if (changed && A830IdleLogged(n)) {
    if (now.effective)
      gpuLine("ceiling %u MHz (%s's; slots thermal %u, power profile %u, %u, %u MHz; the lowest wins; #%u)", now.effective / 1000,
              sm8750gpu::ceilingClientName(now.holder()), now.khz[0] / 1000, now.khz[1] / 1000, now.khz[2] / 1000, now.khz[3] / 1000, n);
    else
      gpuLine("ceiling cleared (no slot holds one; #%u)", n);
  }
  return kIOReturnSuccess;
}
}  // namespace

namespace {
struct sysctl_oid gGpuControls[12];
int gpuControl(struct sysctl_oid *oid,void *,int which,struct sysctl_req *req)
{
  if(which>=4) {
    uint64_t value=erhai_gpu_irq_diagnostic(unsigned(which-4));
    return sysctl_handle_quad(oid,&value,0,req);
  }
  int value=0;
  if(which==0) {
    IOLockLock(gCeilingLock);
    value=int(gCeiling.khz[2]/1000);
    IOLockUnlock(gCeilingLock);
  } else if(which==1)value=int(erhai_gpu_max_mhz());
  else if(which==2)value=int(erhai_gpu_irq_control(-1));
  else value=int(erhai_gpu_irq_active());
  const int error=sysctl_handle_int(oid,&value,0,req);
  if(error || !req->newptr)return error;
  if(which==0) {
    if(value<0 || uint32_t(value)>erhai_gpu_max_mhz())return EINVAL;
    return ceilingSet(2,uint32_t(value)*1000)==kIOReturnSuccess?0:EIO;
  }
  if(which!=2)return EPERM;
  if(value!=0 && value!=1)return EINVAL;
  erhai_gpu_irq_control(value);   // Applied by the power-serialized service at its next status tick.
  return 0;
}
void registerGpuControls()
{
  if(!gCeilingLock)return;
  const char *names[]={"sm8750_gpu_max_mhz","sm8750_gpu_max_available_mhz","sm8750_gpu_irq","sm8750_gpu_irq_active",
      "sm8750_gpu_irq_attached","sm8750_gpu_irq_off","sm8750_gpu_irq_polled","sm8750_gpu_irq_count",
      "sm8750_gpu_fence_irqs","sm8750_gpu_fence_signals","sm8750_gpu_irq_attach_result",
      "sm8750_gpu_fence_late_wakes"};
  const char *descriptions[]={"GPU user ceiling MHz (0: none)","GPU highest available MHz (the table top, or the fastest level without ACD when ACD is off)",
      "GPU fence interrupts requested (0/1)","GPU fence interrupts active (0: polling fallback)",
      "GPU SPI attached", "GPU storm guard off", "GPU polling selected", "GIC GPU SPI dispatches",
      "GPU cache flush timestamp interrupts", "Fence interrupt signals to waiters", "Boot GPU SPI attach IOReturn",
      "Fence completions after polling deadlines"};
  for(unsigned i=0;i<sizeof names/sizeof names[0];++i) {
    auto &o=gGpuControls[i];
    const bool quad=i>=4,writable=i==0 || i==2;
    o.oid_parent=&sysctl__machdep_children;o.oid_number=OID_AUTO;
    o.oid_kind=int((quad?CTLTYPE_QUAD:CTLTYPE_INT)|CTLFLAG_LOCKED|CTLFLAG_OID2|(writable?CTLFLAG_RW:CTLFLAG_RD));
    o.oid_name=names[i];o.oid_handler=gpuControl;o.oid_arg2=int(i);o.oid_fmt=quad?"QU":"I";
    o.oid_descr=descriptions[i];o.oid_version=SYSCTL_OID_VERSION;
    sysctl_register_oid(&o);
  }
  // erhai: the GPU half of the frame timeline (FrameTrace.h): submissions with their pid, fence retirements, DCVS frequency.
  static struct sysctl_oid traceOids[2];
  static bool traceRegistered;
  if(!traceRegistered) {
    erhaiTraceRegister(traceOids,"erhai_trace_gpu_on","erhai_trace_gpu",
        [](struct sysctl_oid *oid,void *,int,struct sysctl_req *req) {return erhaiTraceControl(&erhai_trace_gpu,oid,req);},
        [](struct sysctl_oid *,void *,int,struct sysctl_req *req) {return erhaiTraceRead(&erhai_trace_gpu,req);});
    traceRegistered=true;
  }
}
} // namespace

// ---- the system suspend (A830Suspend.h, sm8750-gpu-suspend=1) --------------------------------------------------------------------
// kOff and kOn on a thread call (acknowledgeSetPowerState when done: the wait for quiet and a recovery can take seconds); the host
// votes in the platform sleep and wake actions (IOPlatformSleepAction / IOPlatformWakeAction, installed from the service's properties:
// IOCPUSleepKernel runs them after every driver's kOff and before any kOn). Lines through sm8750_a830_note: all of it is thread context
// and the logger thread may not run again before the CPUs park.
namespace {
bool gSuspendEnabled;           // sm8750-gpu-suspend=1
A830SuspendMachine gSuspend;
IOService *gService;            // the Sm8750Gpu instance
thread_call_t gPmCall;
unsigned long gPmTarget;
bool gJoined;
uint32_t gStartDone;
constexpr uint32_t kActionPriority = 100000;   // late in PreSleep, early in PostResume (the wake queue runs in reverse)
constexpr uint32_t kPmBudgetUs = 10 * 1000 * 1000;

void suspendPublish()
{
  if (!gService) return;
  char text[160];
  snprintf(text, sizeof text, "suspends %u, refused %u, votes down %u, vote failures %u, wakes %u (failed %u, over %u ms: %u), longest %u us",
           gSuspend.suspends, gSuspend.refusals, gSuspend.voteDowns,
           gSuspend.voteFailures, gSuspend.wakes, gSuspend.wakeFailures, A830SuspendWakeBoundMs, gSuspend.overBound,
           gSuspend.maxWakeUs);
  gService->setProperty("sm8750-gpu-suspend", text);
}

void suspendGpu()
{
  const unsigned n = gSuspend.suspends + gSuspend.refusals + 1;
  if (!gSuspend.sleepWanted()) {
    sm8750_a830_note("gpu suspend #%u: not taking part (its votes are still down): the GPU and its votes stay as they are", n);
    return;
  }
  A830SuspendReport r{};
  const IOReturn result = adreno830_suspend_gpu(&r);
  uint8_t outcome = A830SuspendFailed;
  if (result == kIOReturnSuccess) outcome = A830SuspendOk;
  else if (result == kIOReturnNotReady) outcome = A830SuspendOff;
  else if (result == kIOReturnNotResponding) outcome = A830SuspendLost;
  gSuspend.sleepDone(outcome);
  switch (outcome) {
  case A830SuspendOk:
    sm8750_a830_note("gpu suspend #%u: GPU down in %u.%03u ms (quiet after %u us; %s; %s): submissions wait for the resume", n,
                    (r.waitedUs + r.entryUs) / 1000, (r.waitedUs + r.entryUs) % 1000, r.waitedUs,
                    r.alreadyAsleep ? "already in its full slumber" : "full slumber entered",
                    r.cxCollapsed || r.alreadyAsleep ? "CX GDSC collapsed" : "CX STILL ON: another voter keeps the GDSC");
    a830FormatRsccSnap(adreno830_last_rscc_snap(), adreno830_cmd_db(), n, A830RsccMaxNoteBody,
                       [](void *, const char *line) { sm8750_a830_note("%s", line); }, nullptr);
    break;
  case A830SuspendOff:
    sm8750_a830_note("gpu suspend #%u: not taking part (the GPU is not running): its votes stay as they are", n);
    break;
  case A830SuspendLost:
    sm8750_a830_note("gpu suspend #%u: the GPU is lost: nothing of it is touched, its votes stay", n);
    break;
  default: {
    // The recovery has the GPU: it ends (brought back or lost) before this kOff does, so the sleep never freezes a GPU half down.
    A830PowerState *power = adreno830_power_state();
    if (power) power->waitSettled();
    const IOReturn c = sm8750power::cancelSystemSleep("Sm8750Gpu", "the GPU's slumber entry failed");
    sm8750_a830_note("gpu suspend #%u: the slumber entry FAILED (%#x); the recovery %s; cancel of the sleep: %s", n, unsigned(result),
                    !power ? "was not involved" : power->phase() == A830PowerActive ? "brought the GPU back" : "lost it",
                    c == kIOReturnSuccess ? "taken, nothing is suspended"
                    : c == kIOReturnUnsupported ? "REFUSED by the kernel (no sm8750-sleep): the system sleeps with the GPU up"
                    : c == kIOReturnNotReady ? "no system sleep in progress" : "too late");
    break;
  }
  }
  suspendPublish();
}

void votesDown()
{
  if (!gSuspend.votesDownWanted()) return;
  A830SuspendReport r{};
  const IOReturn result = adreno830_suspend_votes(&r);
  gSuspend.votesDownDone(result == kIOReturnSuccess);
  if (result == kIOReturnSuccess)
    sm8750_a830_note("gpu suspend: votes down in %u us: DDR %u -> %u MB/s, CX %#x -> %#x, MX %#x -> %#x", r.votesUs, r.ddrBefore / 1000,
                    r.ddrAfter / 1000, r.cxBefore, r.cxAfter, r.mxBefore, r.mxAfter);
  else
    sm8750_a830_note("gpu suspend: votes NOT lowered (rpmh %d, %#x): put back as they were; the GPU stays down", r.rpmh, unsigned(result));
  suspendPublish();
}

void votesUp(const char *where)
{
  if (!gSuspend.votesUpWanted()) return;
  A830SuspendReport r{};
  const IOReturn result = adreno830_resume_votes(&r);
  gSuspend.votesUpDone(result == kIOReturnSuccess);
  if (result == kIOReturnSuccess)
    sm8750_a830_note("gpu resume: votes back in %u us (%s): CX %#x MX %#x, DDR %u MB/s", r.votesUs, where, r.cxAfter, r.mxAfter,
                    r.ddrAfter / 1000);
  else
    sm8750_a830_note("gpu resume: votes NOT back (%s, rpmh %d): %s", where, r.rpmh,
                    strcmp(where, "kOn") ? "kOn tries again" : "the GPU stays asleep (its gate shut) until a later kOn");
  suspendPublish();
}

// What the wake's CX power-up found (A830CxWakeReading): whether GPU_CC kept the words the power-up programs and CX_MISC its TCM
// retention, and where a failed power-up stopped. One line after the wake's own.
void cxWakeNote(unsigned n, const A830CxWakeReading &cx)
{
  static const char *const steps[] = {"none", "gcc ahb", "resets", "CX GDSC", "GPLL0", "PLL0", "RCGs", "branches", "done"};
  static const char *const statuses[] = {"ok", "argument", "read/write failed", "timeout", "unexpected state"};
  char kept[320];
  int at = 0;
  if (!cx.compared)
    at = snprintf(kept, sizeof kept, "not compared (no reading after a power-up)");
  else if (!cx.lost)
    at = snprintf(kept, sizeof kept, "%u/%u words as after the last power-up", cx.compared, cx.compared);
  else {
    at = snprintf(kept, sizeof kept, "%u/%u words CHANGED since the last power-up:", __builtin_popcount(cx.lost), cx.compared);
    for (unsigned i = 0; i < A830CxKeptWords && at > 0 && size_t(at) < sizeof kept; ++i)
      if (cx.lost & (1u << i))
        at += snprintf(kept + at, sizeof kept - size_t(at), " +%#x %08x->%08x", Sm8750GpuKeptOffsets[i], cx.kept[i], cx.found[i]);
  }
  char tcm[24];
  if (cx.tcmRet == UINT32_MAX) snprintf(tcm, sizeof tcm, "not read");
  else snprintf(tcm, sizeof tcm, "%#x", cx.tcmRet);
  char failure[160] = "";
  if (cx.powerStatus)
    snprintf(failure, sizeof failure, "; the power-up stopped at %s (%s) on %s+%#x = %08x",
             cx.powerStep < sizeof steps / sizeof steps[0] ? steps[cx.powerStep] : "?",
             cx.powerStatus < sizeof statuses / sizeof statuses[0] ? statuses[cx.powerStatus] : "?",
             cx.powerBlock == Sm8750GpuGcc ? "GCC" : "GPU_CC", cx.powerOffset, cx.powerValue);
  sm8750_a830_note("gpu resume #%u: CX as found: GPU_CC %s; TCM_RET_CNTL %s%s%s", n, kept, tcm,
                  cx.coldFound ? ": CX lost, rebuilt cold" : "", failure);
  // The CX GDSC's words (GDSCR/CFG_GDSCR/GDS_HW_CTRL) and the GPU RSC's RSC_STATUS0_DRV0, on a line of their own: this wake against
  // the last one that powered up. Every word in full (%08x); the console continues a long line on the next ("+ ").
  char failed[48] = "";
  if (cx.powerStatus) snprintf(failed, sizeof failed, ", failure %08x/%08x/%08x", cx.gdscFail[0], cx.gdscFail[1], cx.gdscFail[2]);
  char prev[160] = "; no earlier wake that powered up";
  if (cx.prevValid)
    snprintf(prev, sizeof prev, "; the last good wake: off %08x/%08x/%08x, wake %08x/%08x/%08x, RSC %08x", cx.gdscPrevOff[0],
             cx.gdscPrevOff[1], cx.gdscPrevOff[2], cx.gdscPrevFound[0], cx.gdscPrevFound[1], cx.gdscPrevFound[2], cx.rsccPrevFound);
  sm8750_a830_note("gpu resume #%u: CX GDSC (GDSCR/CFG/HW_CTRL) up %08x/%08x/%08x, off %08x/%08x/%08x, wake %08x/%08x/%08x%s, RSC %08x%s", n,
                  cx.gdscUp[0], cx.gdscUp[1], cx.gdscUp[2], cx.gdscOff[0], cx.gdscOff[1], cx.gdscOff[2], cx.gdscFound[0],
                  cx.gdscFound[1], cx.gdscFound[2], failed, cx.rsccFound, prev);
  // The supplies and clocks the GDSC's power-up depends on: the APPS gfx/gmxc votes sent before it, and GPU_CC 0x9088/0x908c/0x9090
  // with the CLK_OFF bits of the six always-on CBCRs (bit i: 0x9004, 0x9008, 0x9064, 0x90cc, 0x93a4, 0x93a8) and of gcc_gpu_cfg_ahb_clk,
  // after the last power-up and where this one failed.
  char gx[64];
  if (cx.gxSent) snprintf(gx, sizeof gx, "gfx.lvl %u gmxc.lvl %u (rpmh %d)", cx.gfxHlvl, cx.gmxcHlvl, cx.gxRpmh);
  else snprintf(gx, sizeof gx, "none sent");
  char fail[96] = "";
  if (cx.powerStatus)
    snprintf(fail, sizeof fail, "; failure %08x/%08x/%08x, AON CLK_OFF %02x, cfg_ahb CLK_OFF %u", cx.cfgFail[0], cx.cfgFail[1],
             cx.cfgFail[2], cx.aonOffFail, cx.ahbOffFail);
  sm8750_a830_note("gpu resume #%u: CX supplies: APPS %s; GPU_CC 9088/908c/9090 up %08x/%08x/%08x, AON CLK_OFF %02x, cfg_ahb CLK_OFF %u%s", n,
                  gx, cx.cfgUp[0], cx.cfgUp[1], cx.cfgUp[2], cx.aonOffUp, cx.ahbOffUp, fail);
  // The same clocks as this wake and the last good one found them, before the votes and the power-up: per always-on CBCR (bit i as
  // above) CLK_OFF and enable, gcc_gpu_cfg_ahb_clk CLK_OFF/enable, GCC's GPLL0 branch votes for GPU_CC (bit 15/16) and GPLL0's lock.
  auto clocks = [](char *out, size_t size, const A830CxClocks &c) {
    if (!c.valid) snprintf(out, size, "not read");
    else
      snprintf(out, size, "AON CLK_OFF %02x EN %02x, cfg_ahb CLK_OFF %u EN %u, GPLL0 votes %u/%u lock %u", c.aonOff, c.aonEn, c.ahbOff,
               c.ahbEn, c.gpll0Vote, c.gpll0DivVote, c.gpll0Lock);
  };
  char pre[96], prevPre[96];
  clocks(pre, sizeof pre, cx.clocksPre);
  clocks(prevPre, sizeof prevPre, cx.clocksPrevPre);
  sm8750_a830_note("gpu resume #%u: CX clocks before the power-up: this wake %s; the last good wake %s", n, pre, prevPre);
}

void resumeGpu()
{
  votesUp("kOn");
  if (gSuspend.votesUpWanted() || !gSuspend.wakeWanted()) {
    suspendPublish();
    return;
  }
  A830SuspendReport r{};
  const IOReturn result = adreno830_resume_gpu(&r);
  gSuspend.wakeDone(result == kIOReturnSuccess, r.wakeUs);
  if (result != kIOReturnSuccess)
    sm8750_a830_note("gpu resume #%u: the WAKE FAILED (%#x): the recovery has the GPU", gSuspend.wakes + gSuspend.wakeFailures, unsigned(result));
  else
    sm8750_a830_note("gpu resume #%u: GPU awake in %u.%03u ms (%s the %u ms bound): the first frame waits for nothing", gSuspend.wakes,
                    r.wakeUs / 1000, r.wakeUs % 1000, r.wakeUs > A830SuspendWakeBoundMs * 1000 ? "OVER" : "within",
                    A830SuspendWakeBoundMs);
  cxWakeNote(gSuspend.wakes + gSuspend.wakeFailures, r.cx);
  suspendPublish();
}

void pmWork(thread_call_param_t, thread_call_param_t)
{
  if (gPmTarget == sm8750power::kOff) suspendGpu();
  else resumeGpu();
  if (gService) gService->acknowledgeSetPowerState();
}

// The starter thread, once the GPU runs: into the power tree (the contract's two states), so IOPMrootDomain takes the GPU down
// before a system sleep and up after it.
void suspendJoin()
{
  if (!gSuspendEnabled || !gService || gJoined) return;
  while (!__atomic_load_n(&gStartDone, __ATOMIC_ACQUIRE)) IOSleep(10);   // start() always ends with it set
  gPmCall = thread_call_allocate_with_options(pmWork, nullptr, THREAD_CALL_PRIORITY_KERNEL_HIGH, 0);
  gJoined = true;
  const IOReturn r = sm8750power::join(gService);
  sm8750_a830_note("gpu suspend: sm8750-gpu-suspend=1: %s the power tree (%#x): kOff waits for the GPU to be quiet, then the full slumber; "
                  "PreSleep: DDR to the keepalive minimum, CX/MX let go; PostResume puts them back; kOn wakes the GPU (bound %u ms)",
                  r == kIOReturnSuccess ? "joined" : "COULD NOT JOIN", unsigned(r),
                  A830SuspendWakeBoundMs);
  if (r != kIOReturnSuccess) gJoined = false;
  suspendPublish();
}
}  // namespace

// ---- the starter ------------------------------------------------------------------------------------------------------------------
namespace {
void run(void *, wait_result_t)
{
  islandStart();
  const IOReturn result = sm8750_a830_board_start();
  sm8750_a830_report(result);
  sm8750_a830_note("bring-up %s", adreno830_running() ? "done: the GPU runs" : "failed");
  if (adreno830_running()) suspendJoin();   // sm8750-gpu-suspend=1: the GPU's part of a system sleep (A830Suspend.h)
  else if (gSuspendEnabled) sm8750_a830_note("gpu suspend: sm8750-gpu-suspend=1 but the GPU does not run: not in the power tree");
  // Where the GPU-side streams go, once S3 programmed the SMMU, and again once the session's Metal clients are up. Only while the GPU
  // stays on: sm8750-gpu-slumber would collapse CX, and an unclocked SMMU read can hang the bus.
  const Adreno830Board *board = sm8750_a830_board();
  if (adreno830_running() && !board->knobs.slumber) {
    sm8750_a830_smmu_routes("after the bring-up");
    IOSleep(60000);
    // By now the GPU may sleep (its idle slumber, a system suspend's): read only while it is up, holding it
    // so (a slumber entry waits for the reader).
    A830PowerState *power = adreno830_power_state();
    if (!power || power->accessBegin(false)) {
      sm8750_a830_smmu_routes("60 s later");
      if (power) power->accessEnd(false);
    } else {
      sm8750_a830_note("SMMU routes (60 s later): skipped, the GPU sleeps (CX may be off: an unclocked SMMU read can hang the bus)");
    }
  }
}
}  // namespace

class Sm8750Gpu : public IOService {
  OSDeclareDefaultStructors(Sm8750Gpu)
public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  IOReturn setProperties(OSObject *properties) override;
  bool start(IOService *provider) override;
  IOReturn setPowerState(unsigned long state, IOService *device) override;
  IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2, void *param3,
                                void *param4) override;
  using IOService::callPlatformFunction;
};

OSDefineMetaClassAndStructors(Sm8750Gpu, IOService)

IOService *Sm8750Gpu::probe(IOService *provider, SInt32 *score)
{
  if (bootArg("sm8750-gpu", 0) != 2 || !OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
  return IOService::probe(provider, score);
}

// The panel's display power (NativeGopDisplay's sm8750-display-power, followed through its messages: package/include/Sm8750DisplayFollow.h),
// for the DCVS screen rule's word (pagani_screen_state: read only with sm8750-screenoff bit 1). The callback runs in NativeGopDisplay's
// gated power change.
extern "C" void adreno830_display_cx_wake(void);
namespace {
sm8750display::Follow gDisplayFollow;
void displayChanged(void *, int state)
{
  const bool off = state == sm8750display::kOff;
  if (!off) adreno830_display_cx_wake();
  const uint32_t before = __atomic_load_n(&pagani_screen_state, __ATOMIC_ACQUIRE);
  __atomic_store_n(&pagani_screen_state, sm8750gpu::screenWord(before, off), __ATOMIC_RELEASE);
}
}  // namespace

IOReturn Sm8750Gpu::setProperties(OSObject *properties)
{
  auto *dict = OSDynamicCast(OSDictionary, properties);
  if (!dict || !dict->getObject("AdrenoFirmware")) return IOService::setProperties(properties);
  if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
    return kIOReturnNotPrivileged;
  const IOReturn r = retainVendorFirmware(OSDynamicCast(OSDictionary, dict->getObject("AdrenoFirmware")));
  if (r != kIOReturnSuccess) return r;
  thread_t worker = nullptr;
  if (kernel_thread_start(run, nullptr, &worker) != KERN_SUCCESS) {
    releaseVendorFirmware();
    return kIOReturnNoResources;
  }
  thread_deallocate(worker);
  sm8750_a830_note("stock GPU firmware accepted");
  return kIOReturnSuccess;
}

bool Sm8750Gpu::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  static bool started;
  if (started) return true;
  started = true;
  nanoseconds_to_absolutetime(10ull * 1000000000ull, &gRowEvery);
  gService = this;
  registerGpuMemory();
  registerBandwidth();
  registerGpuBusy();
  registerGpuRecovery();
  gCeilingLock = IOLockAlloc();
  registerGpuControls();
  setProperty("sm8750-gpu-ceiling-clients", sm8750gpu::kCeilingClients, 32);   // docs/policy.md §5.3: one slot per caller
  gSuspendEnabled = bootArg("sm8750-gpu-suspend", 0) == 1;
  if (gSuspendEnabled) {
    // The platform sleep and wake actions (the host votes): installed from these properties when start() returns.
    setProperty("IOPlatformSleepAction", kActionPriority, 32);
    setProperty("IOPlatformWakeAction", kActionPriority, 32);
  }
  // The async line ring is not allocated yet: use the direct startup IOLog channel.
  sm8750_a830_note("start: A830 chip %#x", 0x44050001u);
  thread_t thread = nullptr;
  gRing.text = static_cast<char (*)[RingBytes]>(IOMallocZero(size_t(RingLines) * RingBytes));
  if (!gRing.text || kernel_thread_start(logger, nullptr, &thread) != KERN_SUCCESS) {
    sm8750_a830_note("FAILED: no line ring or logger thread (%u KiB)", RingLines * RingBytes / 1024);
    if (gRing.text) IOFree(gRing.text, size_t(RingLines) * RingBytes);
    gRing.text = nullptr;
  } else {
    thread_deallocate(thread);
    sm8750_a830_note("line ring %u x %u bytes, logger thread running", RingLines, RingBytes);
  }
  const bool following = gDisplayFollow.start(displayChanged, nullptr);
  sm8750_a830_note("display power: %s", following ? "following NativeGopDisplay's messages" : "NOT followed (no notification)");
  // For the display's frames, the thermal and power-profile ceilings and the LLCC island query (callPlatformFunction below).
  registerService();
  __atomic_store_n(&gStartDone, 1u, __ATOMIC_RELEASE);
  return true;
}

// The contract's two states (Sm8750PowerContract.h), only once the GPU runs and sm8750-gpu-suspend=1 (suspendJoin): the work on a
// thread call, acknowledged when done.
IOReturn Sm8750Gpu::setPowerState(unsigned long state, IOService *)
{
  if (!gJoined) return sm8750power::kAckNow;
  gPmTarget = state;
  if (gPmCall) {
    thread_call_enter(gPmCall);   // (one already queued takes the new target: IOPM never overlaps two changes of one driver)
    return kPmBudgetUs;
  }
  if (state == sm8750power::kOff) suspendGpu();
  else resumeGpu();
  return sm8750power::kAckNow;
}

extern "C" int sm8750_gpu_frame_wait(GpuFrame *frame)
{
  GpuDevice *device = GpuStarted();
  if (!device) return kIOReturnNotReady;
  GpuRun run{};
  IOReturn status = kIOReturnSuccess;
  for (const void *surface : frame->surfaces)
    if (surface && status == kIOReturnSuccess) status = device->waitSurface(surface, frame->deadline, &run);
  frame->fence = run.seq;
  frame->done = run.done;
  if (status == kIOReturnSuccess && run.done)
    adreno830_dcvs_frame(GpuAbsToNs(run.since), GpuAbsToNs(run.done), GpuAbsToNs(frame->wanted), GpuAbsToNs(frame->period));
  return status == kIOReturnAborted ? kIOReturnNotResponding : status;
}

// IOSurface.kext's exported members, as GpuUserClient.cpp takes a program's surfaces.
IOMemoryDescriptor *surfaceMemory(const OSObject *) __asm("__ZNK9IOSurface19getMemoryDescriptorEv");
uint64_t surfaceOffset(const OSObject *) __asm("__ZNK9IOSurface14getAllocOffsetEv");
uint64_t surfaceBytes(const OSObject *) __asm("__ZNK9IOSurface12getAllocSizeEv");

namespace {
Adreno830Scaler gScaler;   // the copy thread's of the external display (Sm8750GpuScale.h)

static IOReturn startScaler(GpuDevice *device, Adreno830Scaler &scaler, const char *name)
{
  auto *page = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, GpuPageBytes, GpuPageSize);
  if (!page) return kIOReturnNoMemory;
  memset(page->getBytesNoCopy(), 0, GpuPageBytes);
  GpuConnection *connection = device->open(static_cast<GpuPage *>(page->getBytesNoCopy()), page, 0, name, true);
  if (!connection) {
    page->release();
    return kIOReturnNoMemory;
  }
  return scaler.start(device, connection);
}

IOReturn scaleFrame(const GpuScale *request)
{
  if (!request) {
    gScaler.stop();
    return kIOReturnSuccess;
  }
  GpuDevice *device = GpuStarted();
  if (!device) return kIOReturnNotReady;
  if (!gScaler.ready()) {
    if (const IOReturn status = startScaler(device, gScaler, "external display")) return status;
  }
  auto *surface = static_cast<OSObject *>(const_cast<void *>(request->surface));
  surface->retain();
  if (const IOReturn status = gScaler.draw(*request, surface, surfaceMemory(surface), surfaceOffset(surface), surfaceBytes(surface)))
    return status;
  // To the clock the frame is all of it: from the start of the job that wrote the surface until now.
  const uint64_t done = mach_absolute_time();
  GpuRun written{};
  if (device->waitSurface(surface, done, &written) == kIOReturnSuccess && written.done)
    adreno830_dcvs_frame(GpuAbsToNs(written.since), GpuAbsToNs(done), GpuAbsToNs(request->wanted), GpuAbsToNs(request->period));
  return kIOReturnSuccess;
}
}  // namespace

IOReturn Sm8750Gpu::callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2, void *param3,
                                         void *param4)
{
  // The readers of the GPU's frames (GpuFrame.h). The display is linked before this kext, so it finds the service by class and calls here.
  if (functionName && functionName->isEqualTo(kGpuFrameFunction)) {
    return param1 ? sm8750_gpu_frame_wait(static_cast<GpuFrame *>(param1)) : kIOReturnBadArgument;
  }
  if (functionName && functionName->isEqualTo(kGpuScaleFunction)) return scaleFrame(static_cast<const GpuScale *>(param1));
  // Sm8750Thermal's passive trip (docs/drivers/thermal.md §10.5) and the power profile (Sm8750Policy, docs/policy.md §5.3): a reversible
  // DCVS ceiling, param1 = kHz (0 clears), param2 = the caller's slot (null: 0, thermal; 1 the power profile; 2..3 free). The lowest
  // non-zero slot is the ceiling (Sm8750GpuCeiling.h, adreno830_dcvs_set_ceiling; one set before S10 applies when the DCVS starts). A line
  // per change of the ceiling in force, the first 8 then every 10th, 100th, ...
  if (functionName && functionName->isEqualTo("sm8750-gpu-ceiling"))
    return ceilingSet(uintptr_t(param2), uintptr_t(param1));
  if (functionName && functionName->isEqualTo("sm8750-llcc-island-ready")) {
    if (!param1) return kIOReturnBadArgument;
    *static_cast<bool *>(param1) = islandReady();
    return kIOReturnSuccess;
  }
  // The system suspend's host votes (sm8750-gpu-suspend=1): IOCPUSleepKernel's PreSleep and PostResume platform actions.
  if (functionName && functionName->isEqualTo("IOPlatformSleepAction")) {
    if (gJoined) votesDown();
    return kIOReturnSuccess;
  }
  if (functionName && functionName->isEqualTo("IOPlatformWakeAction")) {
    if (gJoined) votesUp("PostResume");
    return kIOReturnSuccess;
  }
  return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
}

// ---- the macOS accelerator --------------------------------------------------------------------------------------------------------
// Metal's discovery (MTLIOAccelServiceGlobalContext) watches IOServiceMatching("IOAccelerator"); IOGPU's +[IOGPUMetalDevice
// registerAcceleratorService:] loads <MetalPluginName>.bundle from /Library/GPUBundles (trusted by gpu_bundle_find_trusted) and takes
// MetalPluginClassName if it subclasses IOGPUMetalDevice. Named after Apple's accelerator, as on iOS and in the VM, so sandbox profiles
// that name the class accept the plugin's open.
class AGXAccelerator : public IOAccelerator {
  OSDeclareDefaultStructors(AGXAccelerator)
public:
  bool start(IOService *provider) override;
  IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler) override;
};

OSDefineMetaClassAndStructors(AGXAccelerator, IOAccelerator)

bool AGXAccelerator::start(IOService *provider)
{
  if (!IOAccelerator::start(provider)) return false;
  registerService();
  sm8750_a830_note("Metal accelerator AGXAccelerator on %s (MetalPluginName TurnipMetal)", provider->getName());
  return true;
}

IOReturn AGXAccelerator::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
  return GpuNewUserClient(this, owningTask, securityID, type, properties, handler);
}

#include "Sm8750Mirror.h"
