// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Wifi: the Qualcomm WCN7860 Wi-Fi on PCIe0 of the SM8750, native at EL1. Facts and their sources: WifiHw.h.
// The radio comes up in levels, each ending the pass where it fails with WLAN_EN low and PERST# asserted:
//   2 power, 3 the PCIe link (WifiBringup.h), 4 the firmware over MHI (WifiMhi.h), 5 its QMI service (WifiWlfw.h),
//   6 the copy engine, the transport and the first scans (WifiLink.h), 7 the joins (WifiSta.h), 8 the data path (WifiDp.h).
// After a failure or a system sleep the pass starts again from level 2. Kernel arguments:
//   sm8750-wifi=N            0, the default: the chip is never touched; anything else runs the radio
//   sm8750-wifi-iova=1       the endpoint's stream translates a 32-bit window; 0: it bypasses, with physical addresses
//   sm8750-wifi-country=XX   the radio's country; without it the firmware keeps its own domain
//   sm8750-wifi-phy=N        the most wanted PHY of a join (WifiHtVht.h PhyKind)
//   sm8750-wifi-sleepoff=N   at a system sleep: 2, the default, powers the radio down until the wake; 1 until the next boot; 0
//                            keeps it on
//   sm8750-wifi-apple80211=1 the system's 802.11 front end is there: background scans keep its list fresh
//   sm8750-wifi-native-boot  reported by machdep.sm8750_wifi_native_boot, for the kick of airportd
//   sm8750-wifi-l8status=MS  how often the data path's counters are logged while associated; 0 only at the end
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <LogLine.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>   // gIODTPlane: /chosen/mac-address-wifi0
#include <libkern/libkern.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <Sm8750Irq.h>
#include <Sm8750PowerContract.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include "BootArg.h"
#include "CmdDbCopy.h"
#include "Sm8750WifiNet.h"
#include "Sm8750WifiRadio.h"
#include "Sm8750SmmuStream.h"
using sm8750smmu::SmmuPlan;
using sm8750smmu::applySmmuStream;
using sm8750smmu::planSmmuStream;
#include "WifiAwdlBridge.h"
#include "WifiBa.h"
#include "WifiBringup.h"
#include "WifiChannels.h"
#include "WifiDp.h"
#include "WifiFirmware.h"
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSDictionary.h>
IOReturn erhai_wifi_accept_firmware(OSData *&, OSDictionary *, uint64_t, bool *);
void erhai_wifi_release_firmware();
#include "WifiIrq.h"
#include "WifiLink.h"
#include "WifiMhi.h"
#include "WifiNet.h"
#include "WifiPbl.h"
#include "WifiProfile.h"
#include "WifiRddm.h"
#include "WifiSmmuWindow.h"
#include <Sm8750SmmuLock.h>
#include "WifiSta.h"
#include "WifiNameScan.h"
#include "WifiAssocSnapshot.h"
#include "WifiUserControl.h"
#include "WifiSurvey.h"
#include "WifiWlfw.h"
#define SM8750_WCN_RAILS_KERNEL
#include <Sm8750RpmhVote.h>
#include <Sm8750WcnRails.h>   // the PMU's six rails, shared with Sm8750Bluetooth (docs/drivers/bluetooth.md section 7)

using namespace sm8750wifi;

namespace { WifiUserControl gUserControl; }

extern "C" {
// Post-mortem breadcrumb (also in the console log): the last stage reached, negative when it failed there.
volatile int32_t sm8750_wifi_stage = 0;
// XNU's (osfmk/arm64): the bytes left on the current thread's kernel stack (or the interrupt stack it is on).
vm_offset_t ml_stack_remaining(void);
}

namespace {

struct Args {
  uint32_t level, iova, l8status, sleepOff, phy, apple80211;
  bool nativeBoot;
  char country[3];   // empty keeps the firmware's own domain
};
Args gArgs;
// The country every pass of the ladder puts the radio in: sm8750-wifi-country's, then the last one a SET 51 of the
// front end had the firmware confirm (a restart's pass asks for it again). Only the radio's thread writes it.
char gCountryWanted[3];

void readArgs()
{
  gArgs.level = bootArg("sm8750-wifi", 0);
  gArgs.iova = bootArg("sm8750-wifi-iova", 0);
  gArgs.l8status = bootArg("sm8750-wifi-l8status", 5000);
  if (gArgs.l8status && gArgs.l8status < 500) gArgs.l8status = 500;
  gArgs.sleepOff = bootArg("sm8750-wifi-sleepoff", 2);
  if (gArgs.sleepOff > 2) gArgs.sleepOff = 2;
  gArgs.phy = bootArg("sm8750-wifi-phy", 0);
  if (gArgs.phy > kPhyHe) gArgs.phy = 0;
  gArgs.nativeBoot = bootArg("sm8750-wifi-native-boot", 0) != 0;
  gArgs.apple80211 = bootArg("sm8750-wifi-apple80211", 0);
  // sm8750-wifi-country=XX: two capital letters, the build's system region. Anything else is not a country: the firmware's
  // own domain stays, and level 6 says so.
  char country[4] = {};
  if (PE_parse_boot_argn("sm8750-wifi-country", country, sizeof country) && countryValid(country) && !country[2]) {
    gArgs.country[0] = country[0];
    gArgs.country[1] = country[1];
  }
  for (unsigned i = 0; i < 3; ++i) gCountryWanted[i] = gArgs.country[i];
}

uint64_t nowMs();

// How the last association ended when it was not ours (StaDisconnect; 0: ours or none). The
// next join then scans before its choice.
uint32_t gRejoinScanCause = 0;

// ---- the ladder's stack ----
// The ladder's thread has XNU's 16 KiB kernel stack, less than a whole-object reset of Link and HttRx needs in temporaries: the
// objects are reset in place (renew, WifiHw.h). The least free stack seen at any log line is reported at each level's start.
constexpr vm_offset_t kStackBytes = 16384;
thread_t gLadderThread;
vm_offset_t gStackStart = kStackBytes, gStackLeast = kStackBytes;
int32_t gStackLeastAt;
inline void stackMark()
{
  if (!gLadderThread || current_thread() != gLadderThread) return;
  const vm_offset_t left = ml_stack_remaining();
  if (left < gStackLeast) {
    gStackLeast = left;
    gStackLeastAt = sm8750_wifi_stage;
  }
}

// ---- the log, and why part of it waits ----
// The console can hold the calling thread for seconds while the rest of the boot prints, and the firmware dies when its host is
// silent that long as it starts. From the boot loader's doorbell on, the ladder's thread keeps its lines in a heap buffer, each
// with its time since the doorbell. A helper thread prints them at every phase change and once one is kDeferAgeMs old, and says so
// when a level is past its hard deadline. Other threads print at once.
// 480 lines: level 5 has a line per answer (the board file alone is 21 segments) before level 6's lines.
constexpr unsigned kDeferLines = 480, kDeferBytes = 300;   // 144 000 bytes of heap while the ladder runs
constexpr unsigned kDeferTickMs = 50, kDeferAgeMs = 1000, kWatchGraceMs = 2000, kWatchRepeatMs = 30000, kWatchLines = 20;
char *gDeferBuf;
unsigned gDeferCount, gDeferDropped;   // gDeferCount: lines written (the ladder's thread only, published with a release store)
unsigned gDeferPrinted;                // lines printed (claimed one at a time, so the helper and the last flush never repeat one)
uint64_t gDeferSince;
thread_t gDeferThread;
uint32_t gDeferPhase;                  // bumped at every phase change: the helper prints what is held
uint32_t gPrinterRun, gPrinterExited;  // the helper runs / has returned (atomics)
constexpr uint32_t kUntilKicked = ~0u;
sm8750irq::Waiter gPrinterWork;        // the helper sleeps on it: a line held, a phase change, a deadline set, the end
// The current level's hard deadline (ms since boot; 0 none), for the ladder's own checks and the helper's watch.
uint64_t gLevelDeadline;
uint32_t gLevelNow;
// Lines of the ladder's thread printed at once instead of held (level 8's register blocks): the held ones are
// printed first, in order, so the kernel log has everything up to the block about to be touched.
volatile uint32_t gSyncNotes;
unsigned deferPrintHeld(const char *buffer);

void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...)
{
  stackMark();
  char line[erhai_log::kFormatBufSize];
  va_list ap;
  va_start(ap, fmt);
  const int n = vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  if (n < 0) line[0] = '\0';
  if (gDeferBuf && current_thread() == gDeferThread && gSyncNotes) {
    deferPrintHeld(gDeferBuf);
    const size_t used = strlen(line);
    if (used + 1 < sizeof line)
      snprintf(line + used, sizeof line - used, " [+%llu ms, printed at once]", (unsigned long long)(nowMs() - gDeferSince));
    erhai_log::logLine("Sm8750Wifi: ", line);
    return;
  }
  if (gDeferBuf && current_thread() == gDeferThread) {
    // A ring of kDeferLines: a line is written over only once the helper has printed it (level 8 runs for minutes after the
    // ladder's start, and its lines would not fit a buffer that is only filled once).
    const unsigned n = gDeferCount;
    // (a margin of 8 lines: a slot the helper has claimed and is still printing is never written over)
    if (n - __atomic_load_n(&gDeferPrinted, __ATOMIC_ACQUIRE) < kDeferLines - 8) {
      snprintf(gDeferBuf + (n % kDeferLines) * kDeferBytes, kDeferBytes, "%s [+%llu ms]", line,
               (unsigned long long)(nowMs() - gDeferSince));
      __atomic_store_n(&gDeferCount, n + 1, __ATOMIC_RELEASE);   // the helper reads the line only after this
      gPrinterWork.kick();
    } else {
      ++gDeferDropped;
    }
    return;
  }
  erhai_log::logLine("Sm8750Wifi: ", line);
}

// Prints held lines from `buffer` that nobody has printed yet, each claimed first; returns how many this call printed.
unsigned deferPrintHeld(const char *buffer)
{
  unsigned printed = 0;
  for (;;) {
    unsigned at = __atomic_load_n(&gDeferPrinted, __ATOMIC_ACQUIRE);
    const unsigned count = __atomic_load_n(&gDeferCount, __ATOMIC_ACQUIRE);
    if (at >= count) return printed;
    if (!__atomic_compare_exchange_n(&gDeferPrinted, &at, at + 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
    erhai_log::logLine("Sm8750Wifi: ", buffer + (at % kDeferLines) * kDeferBytes);
    ++printed;
  }
}

// The helper: held lines out at every phase change and when one has waited kDeferAgeMs; the level's hard deadline watched.
void deferPrinter(void *arg, wait_result_t)
{
  const char *buffer = static_cast<const char *>(arg);
  uint32_t phase = __atomic_load_n(&gDeferPhase, __ATOMIC_ACQUIRE);
  uint64_t pendingSince = 0, lastWatch = 0;
  unsigned watches = 0;
  while (__atomic_load_n(&gPrinterRun, __ATOMIC_ACQUIRE)) {
    const uint32_t seen = gPrinterWork.now();
    const uint64_t now = nowMs();
    const uint32_t nowPhase = __atomic_load_n(&gDeferPhase, __ATOMIC_ACQUIRE);
    bool pending = __atomic_load_n(&gDeferPrinted, __ATOMIC_ACQUIRE) < __atomic_load_n(&gDeferCount, __ATOMIC_ACQUIRE);
    if (!pending) pendingSince = 0;
    else if (!pendingSince) pendingSince = now;
    if (pending && (nowPhase != phase || now - pendingSince >= kDeferAgeMs)) {
      deferPrintHeld(buffer);
      pending = false;
      pendingSince = 0;
    }
    phase = nowPhase;
    const uint64_t deadline = __atomic_load_n(&gLevelDeadline, __ATOMIC_ACQUIRE);
    const bool due = !lastWatch || now - lastWatch >= kWatchRepeatMs;
    if (deadline && now > deadline + kWatchGraceMs && watches < kWatchLines && due) {
      lastWatch = now;
      ++watches;
      deferPrintHeld(buffer);
      IOLog("Sm8750Wifi: watchdog: level %u is %llu ms past its hard deadline and the ladder's thread has "
            "not come back; last stage %d, %u line(s) held so far (all printed above)\n",
            __atomic_load_n(&gLevelNow, __ATOMIC_ACQUIRE), (unsigned long long)(now - deadline), sm8750_wifi_stage,
            __atomic_load_n(&gDeferCount, __ATOMIC_ACQUIRE));
    }
    uint64_t next = pending ? pendingSince + kDeferAgeMs : now + kUntilKicked;
    if (deadline && watches < kWatchLines) {
      const uint64_t watch = watches ? lastWatch + kWatchRepeatMs : deadline + kWatchGraceMs + 1;
      if (watch < next) next = watch;
    }
    if (next > now) gPrinterWork.wait(seen, uint32_t(next - now));
  }
  __atomic_store_n(&gPrinterExited, 1u, __ATOMIC_RELEASE);
}

void deferStart()
{
  if (gDeferBuf) return;
  char *buffer = static_cast<char *>(IOMallocData(kDeferLines * kDeferBytes));
  if (!buffer) {
    note("log: no buffer to hold the lines while the firmware starts: they are printed as they come");
    return;
  }
  gDeferCount = gDeferDropped = gDeferPrinted = 0;
  gDeferSince = nowMs();
  gDeferThread = current_thread();
  __atomic_store_n(&gPrinterRun, 1u, __ATOMIC_RELEASE);
  __atomic_store_n(&gPrinterExited, 0u, __ATOMIC_RELEASE);
  thread_t printer = nullptr;
  const bool helper = kernel_thread_start(&deferPrinter, buffer, &printer) == KERN_SUCCESS;
  if (helper) thread_deallocate(printer);
  else __atomic_store_n(&gPrinterExited, 1u, __ATOMIC_RELEASE);
  note("log: from here until the ladder stops, this thread's lines are held with their time since now and printed by %s",
       helper ? "a helper thread at every phase change and within a second" : "this thread when the ladder stops (no helper thread)");
  gDeferBuf = buffer;
}

void deferFlush()
{
  char *buffer = gDeferBuf;
  if (!buffer) return;
  gDeferBuf = nullptr;   // from here note() prints again
  __atomic_store_n(&gPrinterRun, 0u, __ATOMIC_RELEASE);
  gPrinterWork.kick();
  // The helper may be inside IOLog (the console stalls it, not us); what it has not claimed yet is printed here.
  const uint64_t until = nowMs() + 3000;
  while (!__atomic_load_n(&gPrinterExited, __ATOMIC_ACQUIRE) && nowMs() < until) IOSleep(kDeferTickMs);
  const unsigned before = __atomic_load_n(&gDeferPrinted, __ATOMIC_ACQUIRE);
  const unsigned here = deferPrintHeld(buffer);
  IOLog("Sm8750Wifi: log: %u line(s) held for %llu ms, %u printed by the helper thread and %u now%s\n", gDeferCount,
        (unsigned long long)(nowMs() - gDeferSince), before, here,
        __atomic_load_n(&gPrinterExited, __ATOMIC_ACQUIRE) ? "" : " (the helper is still inside the console: its buffer is kept)");
  if (gDeferDropped)
    IOLog("Sm8750Wifi: log: %u line(s) came while %u held ones were not printed yet and were not kept\n", gDeferDropped,
          kDeferLines);
  if (__atomic_load_n(&gPrinterExited, __ATOMIC_ACQUIRE)) IOFreeData(buffer, kDeferLines * kDeferBytes);
}

// A phase change: the helper prints what is held (a stage, a level 4 phase, a level 5 or 6 step).
void deferPhase()
{
  __atomic_add_fetch(&gDeferPhase, 1u, __ATOMIC_ACQ_REL);
  gPrinterWork.kick();
}

void reportStack(const char *where)
{
  if (!gLadderThread) return;
  stackMark();
  note("stack: %lu of %lu bytes free at the thread's start, the least so far %lu (at stage %d); %s", (unsigned long)gStackStart,
       (unsigned long)kStackBytes, (unsigned long)gStackLeast, gStackLeastAt, where);
}

void stage(int32_t value, const char *what)
{
  sm8750_wifi_stage = value;
  note("%s %d: %s", value < 0 ? "FAILED at stage" : "stage", value < 0 ? -value : value, what);
  deferPhase();
}

// Each of levels 4, 5 and 6 begins with its hard deadline; every wait of the level ends once it is passed (levelLate), and the
// helper thread reports a ladder that does not come back from it. 60 s is this driver's own choice.
constexpr uint32_t kLevelDeadlineMs = 60000;
void levelBegin(uint32_t level, uint32_t ms)
{
  __atomic_store_n(&gLevelNow, level, __ATOMIC_RELEASE);
  __atomic_store_n(&gLevelDeadline, nowMs() + ms, __ATOMIC_RELEASE);
  gPrinterWork.kick();
}
void levelEnd() { __atomic_store_n(&gLevelDeadline, uint64_t(0), __ATOMIC_RELEASE); }
extern volatile uint32_t gStopRequested;
extern const char *volatile gStopWhy;
bool levelLate()
{
  // A stop asked for (a suspend, a shutdown) ends every wait of levels 4 to 6 as their hard deadline does: a restart's bring-up
  // that a system sleep interrupts gives the chip up at once (the power hook waits for the ladder to park the radio).
  if (__atomic_load_n(&gStopRequested, __ATOMIC_ACQUIRE) || gUserControl.radioStop()) return true;
  const uint64_t deadline = __atomic_load_n(&gLevelDeadline, __ATOMIC_ACQUIRE);
  return deadline && nowMs() > deadline;
}

inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}

// ------------------------------------------------------------------------------------------------------------- SPMI (observer)
// The arbiter's three windows (Sm8750SpmiObserver.h), mapped before the first command and kept: a command is a Sm8750Spmi.h
// transaction under the SPMI lock every kext shares, with interrupts masked, where nothing may map. The one store is EE 0's
// observer channel's read command.
constexpr struct {
  uint64_t base;
  uint32_t bytes;
} kSpmiWindows[] = {{kSpmiCore, kSpmiCoreBytes}, {kSpmiCnfg, kSpmiCnfgBytes}, {kSpmiObsv, kSpmiObsvBytes}};
uintptr_t gSpmiVa[3];   // by Window
bool mapSpmi()
{
  for (unsigned i = 0; i < 3; ++i) {
    IODeviceMemory *m = IODeviceMemory::withRange(kSpmiWindows[i].base, kSpmiWindows[i].bytes);
    IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (m) m->release();
    if (!map) return false;
    gSpmiVa[i] = uintptr_t(map->getVirtualAddress());
  }
  return true;
}
uint32_t spmiRd(void *, Window w, uint32_t off)
{
  if (off >= kSpmiWindows[unsigned(w)].bytes || (off & 3)) return 0xffffffffu;   // a status of "done, failed": the read ends at once
  return rd32(gSpmiVa[unsigned(w)] + off);
}
void spmiWr(void *, Window w, uint32_t off, uint32_t value)
{
  if (w != Window::obsv || off % kObsvStride != kObsvCmd || off >= kSpmiObsvBytes || (value >> 27) != kOpExtReadL) return;
  __asm__ volatile("str %w0, [%1]" ::"r"(value), "r"(gSpmiVa[unsigned(w)] + off) : "memory");
}
// The SPMI lock's counts (Sm8750Spmi.h), one line a report.
void reportSpmiLock(const char *when)
{
  char line[360];
  sm8750spmi::format(line, sizeof line);
  note("%s: %s", when, line);
}
void spmiDelay(void *, unsigned us) { IODelay(us); }
const Io gSpmi = {nullptr, spmiRd, spmiWr, spmiDelay};

// ------------------------------------------------------------------------------------------------- what the power-up asks of whom
// Each rail's RPMh address (cmd-db) and the PPID its regulator answered on; 0: not found, and a rail without both is never voted.
uint32_t gRailAddress[kRailCount];
uint32_t gRefClockAddress;
uint16_t gRailPpid[kRailCount];
int gRailApid[kRailCount];   // Valid only with the corresponding nonzero PPID.
// The PCIe NoC's bus clock manager (WifiHw.h, kNocBcmName): its RPMh address and aux data from cmd-db, and whether our vote stands.
struct NocBcm {
  Sm8750CmdDbBcm bcm = {};
  uint32_t vote = 0;
  int rc = Sm8750CmdDbUnreadable;
  bool voted = false;
};
NocBcm gNoc;

void readCmdDb()
{
  uint8_t *db = sm8750CmdDbCopy();
  if (!db) note("cmd-db: no copy");
  Sm8750CmdDbEntry vrm;
  for (unsigned i = 0; i < kRailCount; ++i) {
    sm8750_cmd_db_find(db, kRails[i].cmdDb, Sm8750CmdDbSlaveVrm, &vrm);
    gRailAddress[i] = vrm.addr;
  }
  sm8750_cmd_db_find(db, SM8750_WCN_REF_CLOCK, Sm8750CmdDbSlaveVrm, &vrm);
  gRefClockAddress = vrm.addr;
  gNoc.rc = sm8750_cmd_db_bcm(db, kNocBcmName, &gNoc.bcm);
  sm8750CmdDbFree(db);
}

// Under the PMU lock: Sm8750Bluetooth reads the same peripherals through the same observer channel. While the charger, the DSP and
// the thermal driver start, a regulator's reads can fail for longer than spmiRead's own retries: asked again for up to 3 s.
void findSupplies()
{
  if (!mapSpmi()) {
    note("SPMI: the arbiter's windows do not map: no regulator read");
    return;
  }
  unsigned silent = findRegulators(gSpmi, gRailPpid, gRailApid);
  for (unsigned again = 0; silent && again < 30; ++again) {
    IOSleep(100);
    silent = findRegulators(gSpmi, gRailPpid, gRailApid);
  }
  for (unsigned i = 0; i < kRailCount; ++i)
    if (!gRailPpid[i] || !gRailAddress[i])
      note("rail %s (%s): %s", kRails[i].supply, kRails[i].cmdDb, gRailPpid[i] ? "not in cmd-db" : "no regulator of its kind answers");
}

// ================================================================================= levels 2 and up: the windows and the writes
inline void wr32(uintptr_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]" ::"r"(v), "r"(a) : "memory"); }
inline void dsb() { __asm__ volatile("dsb sy" ::: "memory"); }

uint64_t nowMs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000;
}

// Each block is mapped as one window. hwRead and hwWrite refuse an offset outside it: an offset that came from the hardware (all
// ones while the endpoint does not answer) must never reach Device memory unaligned or out of range, which is a panic.
struct WindowMap {
  uint64_t pa;
  uint32_t bytes;
  const char *name;
  IOMemoryMap *map;
  uintptr_t va;
};
WindowMap gWin[kWinCount] = {
  {kGcc, 0x80000, "gcc", nullptr, 0},
  {kTlmm, 0x70000, "tlmm", nullptr, 0},
  {kTcsrPcie0ClkRef & ~0xfffull, 0x1000, "tcsr", nullptr, 0},
  {kParf, uint32_t(kParfBytes), "parf", nullptr, 0},
  {kPhy, uint32_t(kPhyBytes), "phy", nullptr, 0},
  {kDbi, uint32_t(kDbiBytes), "dbi", nullptr, 0},
  {kAtu, uint32_t(kAtuBytes), "atu", nullptr, 0},
  {kConfig, 0x1000, "cfg", nullptr, 0},
};

bool mapWindow(WindowMap &w)
{
  if (w.va) return true;
  IODeviceMemory *m = IODeviceMemory::withRange(w.pa, w.bytes);
  IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  if (!map) return false;
  w.map = map;
  w.va = uintptr_t(map->getVirtualAddress());
  return true;
}

bool mapWindows()
{
  for (unsigned i = 0; i < kWinCount; ++i)
    if (!mapWindow(gWin[i])) {
      note("cannot map the %s window (%#llx + %#x)", gWin[i].name, (unsigned long long)gWin[i].pa, gWin[i].bytes);
      return false;
    }
  return true;
}

void unmapWindows()
{
  for (unsigned i = 0; i < kWinCount; ++i)
    if (gWin[i].map) {
      gWin[i].map->release();
      gWin[i].map = nullptr;
      gWin[i].va = 0;
    }
}

// Every write is logged once with what it is and why; a repeat of the same kind (the 126 PHY sequence writes, the 256 cleared
// BDF-to-SID words) is counted instead of logged again.
unsigned gWrites, gBadAccess;
const char *gSeen[64];
unsigned gSeenCount, gSeenRepeats[64];

uint32_t hwRead(void *, unsigned win, uint32_t off)
{
  if (win >= kWinCount || !gWin[win].va || (off & 3) || off + 4 > gWin[win].bytes) {
    ++gBadAccess;
    return 0xffffffffu;
  }
  return rd32(gWin[win].va + off);
}

void hwWrite(void *, unsigned win, uint32_t off, uint32_t value, const char *what)
{
  if (win >= kWinCount || !gWin[win].va || (off & 3) || off + 4 > gWin[win].bytes) {
    ++gBadAccess;
    note("refused a write outside the %s window: +%#x = %08x (%s)", win < kWinCount ? gWin[win].name : "?", off, value, what);
    return;
  }
  wr32(gWin[win].va + off, value);
  dsb();
  ++gWrites;
  for (unsigned i = 0; i < gSeenCount; ++i)
    if (gSeen[i] == what) {
      ++gSeenRepeats[i];
      return;
    }
  if (gSeenCount < 64) {
    gSeen[gSeenCount] = what;
    gSeenRepeats[gSeenCount++] = 0;
  }
  note("write %s+%#x = %08x: %s", gWin[win].name, off, value, what);
}

// The writes of the level just finished (the counts are deltas, so each level's line stands on its own).
unsigned gWritesBefore, gKindsBefore;
void writeSummary(const char *level)
{
  char line[360];
  size_t n = 0;
  for (unsigned i = gKindsBefore; i < gSeenCount && n + 40 < sizeof line; ++i)
    if (gSeenRepeats[i]) n += size_t(snprintf(line + n, sizeof line - n, "%s%s x%u", n ? ", " : "", gSeen[i], gSeenRepeats[i] + 1));
  note("%s: %u writes (%u kinds, %u refused accesses in all)%s%s", level, gWrites - gWritesBefore, gSeenCount - gKindsBefore,
       gBadAccess, n ? "; repeated: " : "", n ? line : "");
  gWritesBefore = gWrites;
  gKindsBefore = gSeenCount;
}

void hwUdelay(void *, unsigned us) { IODelay(us); }
void hwMsleep(void *, unsigned ms) { IOSleep(ms); }
uint64_t hwNow(void *) { return nowMs(); }
void hwStep(void *, int step, const char *what)
{
  sm8750_wifi_stage = step;
  note("step %d: %s", step, what);
}

// Sm8750GpuPower.c's lock of the GCC vote words: 0 = free, else the holder's tag.
extern "C" {
extern volatile uint32_t sm8750_gcc_vote_owner;
}
constexpr uint32_t kTag = 0x57494649;   // "WIFI"
// Sm8750GpuPower.c sm8750_gcc_vote_owner spin step (upstream Sm8750Wifi.cpp)
constexpr unsigned kLockStepUs = 10;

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
    IODelay(kLockStepUs);
  }
}
void lockRelease(volatile uint32_t *word)
{
  uint32_t expected = kTag;
  __atomic_compare_exchange_n(word, &expected, 0u, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

// The GCC vote words and the collapse word are read-modify-written under A830's lock word (ErhaiTouch's protocol: 10 us steps, at
// most 50 ms; a holder that keeps it longer than that is reported and the update goes ahead, as the bits are only ever set).
int hwVoteLock(void *, int take)
{
  if (!take) {
    lockRelease(&sm8750_gcc_vote_owner);
    return 0;
  }
  uint32_t waits = 0;
  if (lockAcquire(&sm8750_gcc_vote_owner, &waits, 5000)) {
    if (waits) note("GCC vote lock taken after %u waits of %u us", waits, kLockStepUs);
    return 0;
  }
  note("GCC vote lock held by %#x for 50 ms: the votes are set anyway (bits are only ever set)",
       __atomic_load_n(&sm8750_gcc_vote_owner, __ATOMIC_ACQUIRE));
  return 0;
}

uint64_t nowUs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000;
}

// findSupplies has mapped the observer and verified each APID's peripheral identity.
// All callers run under the PMU lock. This function may also run under the DRV lock.
int hwPmic(void *, uint16_t ppid, uint8_t *status, uint8_t *enable, uint8_t *mode, uint16_t *millivolts)
{
  if (!ppid) return -19;
  for (unsigned i = 0; i < kRailCount; ++i) {
    if (gRailPpid[i] != ppid) continue;
    uint8_t regs[7];
    if (spmiRead(gSpmi, gRailApid[i], 0x08, status, 1) != ReadResult::ok ||
        spmiRead(gSpmi, gRailApid[i], 0x40, regs, sizeof(regs)) != ReadResult::ok) return -5;
    *millivolts = uint16_t(regs[0] | (uint16_t(regs[1]) << 8));
    *mode = regs[5];
    *enable = regs[6];
    return 0;
  }
  return -19;
}

// One batch of `count` commands of the resource at `base`, and its line.
int rpmhSend(const char *resource, uint32_t base, const Sm8750WcnVrmCmd *cmds, unsigned count, uint16_t ppid = 0, uint32_t *applied = nullptr)
{
  if (!base || !cmds || !count || count > 3) return -22;
  const uint64_t taken = nowUs();
  int rc = 0;
  Sm8750WcnVrmCmd needed[3];
  if (applied) {
    *applied = 0;
    uint8_t status = 0, enable = 0, mode = 0;
    uint16_t mv = 0;
    rc = hwPmic(nullptr, ppid, &status, &enable, &mode, &mv);
    unsigned n = 0;
    for (unsigned i = 0; !rc && i < count; ++i) {
      const Sm8750WcnVrmCmd &cmd = cmds[i];
      if ((cmd.reg == kVrmVoltage && mv < cmd.value) ||
          (cmd.reg == kVrmMode && mode < cmd.value) ||
          (cmd.reg == kVrmEnable && !(enable & 0x80u)))
        needed[n++] = cmd;
    }
    cmds = needed;
    count = n;
  }
  if (!rc && count) {
    sm8750_rpmh_cmd batch[3];
    for (unsigned i = 0; i < count; ++i) batch[i] = {base + cmds[i].reg, cmds[i].value, 1u};
    const int kr = sm8750_rpmh_write_batch(0u, batch, count);
    rc = kr == 0 ? 0 : kr == 6 ? -16 : kr == 49 ? -60 : -5;
    if (!rc && applied)
      for (unsigned i = 0; i < count; ++i) *applied |= 1u << (cmds[i].reg / 4u);
  }
  const uint64_t heldUs = nowUs() - taken;
  if (!count) {
    if (rc) note("SPMI %s: recheck failed (%d), no vote sent", resource, rc);
    return rc;
  }
  note("rsc: %s (%#x): %u command(s) via sm8750_rpmh_write_batch %s in %llu us",
       resource, base, count, rc == 0 ? "completed" : rc == -16 ? "NOT sent (busy)" : "NOT completed",
       (unsigned long long)heldUs);
  return rc;
}

// One Wi-Fi PMU client, serialized by the cross-radio PMU lock.
uint32_t gAppliedPmuFields;
int hwVrm(const char *resource, const Sm8750WcnVrmCmd *cmds, unsigned count)
{
  if (!cmds || !count || count > 3) return -22;
  uint32_t base = 0;
  uint16_t ppid = 0;
  for (unsigned i = 0; i < kRailCount; ++i) {
    const char *a = kRails[i].cmdDb, *b = resource;
    unsigned k = 0;
    while (k < 8 && a[k] && a[k] == b[k]) ++k;
    if (k == 8 || a[k] == b[k]) {
      base = gRailAddress[i];
      ppid = gRailPpid[i];
      break;
    }
  }
  if (!base) {
    note("rsc: %s: no RPMh resource of that name in cmd-db, nothing sent", resource);
    return -19;
  }
  for (unsigned i = 0; i < count; ++i) {
    const uint32_t reg = cmds[i].reg;
    if (reg != kVrmEnable && reg != kVrmMode && reg != kVrmVoltage) return -22;
    if (reg == kVrmEnable && cmds[i].value != 1) {
      note("VRM %s: cannot withdraw a shared DRV enable vote", resource);
      return -45;
    }
  }
  return rpmhSend(resource, base, cmds, count, ppid, &gAppliedPmuFields);
}

// The PCIe NoC's bus clock manager (WifiHw.h): voted before level 3's clocks, as pcie-qcom votes its "pcie-mem" path, at the
// peak of the link level 3 trains (Gen x 2 lanes; average 0, as pcie-qcom asks); withdrawn (commit, not valid) wherever the chip
// is given up. A cmd-db entry without aux data gets the smallest vote that keeps the NoC on.
void nocVote(bool on)
{
  if (!on && !gNoc.voted) return;
  if (gNoc.rc) {
    if (on) note("PCIe NoC: %s is not in cmd-db (%d): not voted; the chip's DMA may not reach memory", kNocBcmName, gNoc.rc);
    return;
  }
  const uint64_t kbps = on ? uint64_t(kPcieLanes) * pcieLaneKbps(kLinkGen) : 0;
  uint32_t peak = on ? bcmVote(kbps, gNoc.bcm.unit, gNoc.bcm.width, kNocBusWidth) : 0;
  const bool smallest = on && !peak;
  if (smallest) peak = 1;
  const Sm8750WcnVrmCmd cmd = {0, bcmCommand(0, peak)};
  const int rc = rpmhSend(kNocBcmName, gNoc.bcm.addr, &cmd, 1);
  note("PCIe NoC: %s %s: peak %llu kB/s (Gen%u x%u) -> vote %u%s (unit %u, width %u, bus width %u), command %08x: %s (%d)",
       kNocBcmName, on ? "voted" : "withdrawn", (unsigned long long)kbps, kLinkGen, kPcieLanes, peak,
       smallest ? " (the smallest: no aux data)" : "", gNoc.bcm.unit, gNoc.bcm.width, kNocBusWidth, cmd.value,
       rc ? "NOT taken" : "taken", rc);
  if (!rc) {
    gNoc.voted = on;
    gNoc.vote = peak;
  }
}

// pciePowerDown's NoC step: the vote goes once the controller's clocks are off, before its power domain (Linux's order).
void hwBusRelease(void *) { nocVote(false); }

const Hw gHw = {nullptr, hwRead, hwWrite, hwUdelay, hwMsleep, hwNow, hwVoteLock, hwPmic, hwStep, hwBusRelease};

// The rails helper both radios run (Sm8750WcnRails.h; its words are Sm8750Gpu's): this driver's own votes (hwVrm)
// and regulator read (hwPmic, the observer channel). The PMU lock also keeps
// Sm8750Bluetooth's SPMI reads of the same peripherals out of ours.
int wcnVrm(void *, const char *resource, const Sm8750WcnVrmCmd *cmds, unsigned count)
{
  if (!strcmp(resource, SM8750_WCN_REF_CLOCK)) return rpmhSend(resource, gRefClockAddress, cmds, count);
  return hwVrm(resource, cmds, count);
}
SM8750_WCN_KERNEL_RAILS(gWcn, Sm8750WcnTagWifi, "Sm8750Wifi", wcnVrm, hwPmic, nullptr);
// Wi-Fi no longer runs on the rails: its owner bit back.
unsigned wcnPutOwners() { return sm8750_wcn_rails_put(&gWcn.rails, SM8750_WCN_WLAN); }
void wcnPut() { (void)wcnPutOwners(); }
// Collapse PCIe0 and its PHY after WLAN_EN is low and PERST# is asserted; the PCIe NoC's vote goes between its clocks and its
// power domain (hwBusRelease), or here when the controller's windows were never mapped.
void irqClose();
PcieSleepState pcieDownNow()
{
  irqClose();
  if (!gWin[kWinGcc].va || !gWin[kWinTcsr].va || !gWin[kWinParf].va) {
    nocVote(false);
    return {};
  }
  return pciePowerDown(gHw);
}
// A level from 3 up gave the chip up: the rails' owner bit goes, then PCIe0 with the PCIe NoC's vote (PCIe0 is Wi-Fi's alone).
bool gChipHeld;   // level 2 came up and nothing has given the chip up since (the restart powers it down only then)
PcieSleepState chipRelease()
{
  wcnPut();
  gChipHeld = false;
  return pcieDownNow();
}
void chipPut() { (void)chipRelease(); }

// ------------------------------------------------------------------------------------------------------ the levels' reports
void reportPower(const PowerState &p)
{
  for (unsigned i = 0; i < kRailCount; ++i) {
    const Rail &rail = kRails[i];
    const RailVote &r = p.rails[i];
    if (!rail.order) {
      note("rail %s %s (%s): %u mV en %02x -> %u mV en %02x; never voted (%s)", rail.supply, rail.regulator, rail.cmdDb,
           r.millivolts, r.enable, r.millivoltsAfter, r.enableAfter, rail.shared);
      continue;
    }
    note("rail %s %s (%s) %#x: before %s %u mV mode %02x en %02x -> after %s %u mV mode %02x en %02x", rail.supply,
         rail.regulator, rail.cmdDb, r.address, r.read ? "read" : "unread", r.millivolts, r.mode, r.enable,
         r.readAfter ? "read" : "unread", r.millivoltsAfter, r.modeAfter, r.enableAfter);
  }
  note("pins: WLAN_EN cfg %08x io %08x, PERST# cfg %08x io %08x, CLKREQ# cfg %08x io %08x, SW_CTRL io %08x (in %u)", p.wlanEnCfg,
       p.wlanEnIo, p.perstCfg, p.perstIo, p.clkreqCfg, p.clkreqIo, p.swCtrlIo, p.swCtrlIo & 1u);
  note("level 2: step %d (%s)", p.step, p.error ? errorName(p.error) : "done");
}

void reportLink(const LinkState &l)
{
  note("GCC: collapse %08x -> %08x, pcie0 gdsc %08x cfg %08x, phy gdsc %08x cfg %08x after %u polls", l.collapseBefore,
       l.collapseAfter, l.gdsc, l.gdscCfg, l.phyGdsc, l.phyGdscCfg, l.gdscPolls);
  note("GCC: votes 0x52008 %08x 0x52000 %08x, aux rcg %08x/%08x rchng rcg %08x/%08x pipe mux %08x, clkref %08x, branches-off %03x",
       l.vote8, l.vote0, l.auxRcg, l.auxCfg, l.rchngRcg, l.rchngCfg, l.pipeMux, l.clkref, l.branchOff);
  note("GCC: resets pcie0 %08x pcie0_phy %08x; pipe cbcr %08x", l.bcr[0], l.bcr[1], l.pipeCbcr);
  note("PARF: device type %08x phy_ctrl %08x dbi base %08x atu base %08x slave space hi %08x sys %08x ltssm %08x", l.parfDeviceType,
       l.parfPhyCtrl, l.parfDbiBase, l.parfAtuBase, l.parfSlvSpaceHi, l.parfSysCtrl, l.parfLtssm);
  note("PHY: %u writes, PCS status1 %08x (%s) after %u polls of 100 us", l.phyWrites, l.pcsStatus,
       (l.pcsStatus & kPcsPhyStatus) ? "not ready" : "ready", l.phyPolls);
  note("PARF: BDF-to-SID hash of %#x is %u, entry %08x, cfg %08x (%s)", kEndpointRid, l.sidHash, l.sidEntry, l.sidCfg,
       (l.sidCfg & kParfBdfToSidBypass) ? "bypass" : "table");
  note("root port: id %08x buses %08x command %08x pcie cap %#x link ctl2 %08x; PERST# low %u ms", l.rootId, l.busNumbers,
       l.rootCommand, l.expCap, l.linkCtl2, l.perstLowMs);
  note("root port: windows as found: I/O %04x upper %08x, prefetchable %08x upper %08x:%08x; closed: I/O %04x, prefetchable %08x",
       l.ioBefore, l.ioUpperBefore, l.prefBefore, l.prefBaseHiBefore, l.prefLimitHiBefore, l.io, l.pref);
  note("link: debug0 %08x (LTSSM %#x %s) debug1 %08x (%s) status %08x (Gen%u x%u) after %u ms", l.debug0, l.debug0 & kLtssmMask,
       ltssmName(l.debug0), l.debug1, (l.debug1 & kPortDebug1LinkUp) ? "up" : "down", l.linkStatus, (l.linkStatus >> 16) & 0xfu,
       (l.linkStatus >> 20) & 0x3fu, l.linkMs);
  note("endpoint: id %08x (%s) class %08x subsystem %08x pcie cap %#x msi cap %#x after %u polls", l.endpointId,
       idIsEndpoint(l.endpointId) ? "17cb:110e, the WCN7860" : "not the WCN7860", l.endpointClass, l.endpointSubsys,
       l.endpointCap, l.endpointMsiCap, l.endpointPolls);
  note("BAR0: mask %08x -> %llu KiB at %#llx (value %08x), command %08x; iATU ctrl2 %08x/%08x, memory base/limit %08x", l.barMask,
       (unsigned long long)(l.barBytes / 1024), (unsigned long long)l.barAddress, l.barValue, l.command, l.atuCtrl2[0],
       l.atuCtrl2[1], l.memBaseLimit);
  note("level 3: step %d (%s)", l.step, l.error ? errorName(l.error) : "done");
}

// =========================================================================================== level 3's tail: the SMMU stream
// The endpoint's stream (0x1401) through a bypass context bank, exactly as Sm8750Dwc3 gives stream 0x40 and NativeUfs the UFS one
// (SmmuStream.h): a free group and a free bank, nothing of an existing UFS / GPU / USB entry touched, and an entry the firmware
// already left that bypasses is kept as it is.
IOMemoryMap *gSmmuMap;
uintptr_t gSmmuVa;
unsigned gEndpointBank = ~0u, gSmmuPages = 0;   // stream 0x1401's bypass bank (level 3's tail), for the fault report

uint32_t smmuRead(uint32_t off) { return rd32(gSmmuVa + off); }

// Mapped on demand, by level 3's tail and by the 32-bit window.
bool mapSmmu()
{
  if (gSmmuVa) return true;
  IODeviceMemory *m = IODeviceMemory::withRange(kSmmu, kSmmuBytes);
  IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  if (!map) {
    note("SMMU: cannot map %#llx", (unsigned long long)kSmmu);
    return false;
  }
  gSmmuMap = map;
  gSmmuVa = uintptr_t(map->getVirtualAddress());
  return true;
}

bool smmuStream(uint16_t stream)
{
  if (!mapSmmu()) return false;
  const SmmuPlan p = planSmmuStream(stream, kSmmuBytes, smmuRead);
  note("SMMU stream %#x: groups %u banks %u pages %u; %s slot %u (smr %08x s2cr %08x sctlr %08x cbar %08x cba2r %08x) -> %s bank %u%s%s",
       stream, p.groups, p.banks, p.pages, p.reuse ? "existing entry" : "free", p.slot, p.smr, p.s2cr, p.sctlr, p.cbar, p.cba2r,
       p.keep ? "keep" : "bypass", p.bank, p.error ? ": " : "", p.error ? p.error : "");
  if (p.error) return false;
  const uint64_t deadline = nowMs() + 100;
  const char *failure = applySmmuStream(p, stream, smmuRead, [](uint32_t off, uint32_t v) { wr32(gSmmuVa + off, v); dsb(); },
                                        [deadline] { return nowMs() >= deadline; });
  note("SMMU stream %#x: %s (slot %u: smr %08x s2cr %08x)", stream, failure ? failure : p.keep ? "left as it was" : "bypass set",
       p.slot, smmuRead(0x800 + 4 * p.slot), smmuRead(0xc00 + 4 * p.slot));
  if (!failure && stream == kStreamEndpoint) {
    gEndpointBank = p.bank;
    gSmmuPages = p.pages;
  }
  return failure == nullptr;
}

// ================================================================================================== level 4: DMA, BAR0, MHI
// The DMA window: one physically contiguous range below 2^36 (what ath12k and the 13T's cnss2 both allow this chip).
// With sm8750-wifi-iova=1 (what tools/build sets), SM8750 PCIe0 and apps_smmu are hardware cache-coherent (sm8750.dtsi pcie0/apps_smmu
// dma-coherent), so the CPU uses XNU's normal WB-RWA cached mapping directly and matches it in the SMMU stage-1 PTEs.
// Only the bypass debug path (sm8750-wifi-iova=0) falls back to a write-combined alias.
IOBufferMemoryDescriptor *gDmaBuffer;
IOMemoryMap *gDmaMap;
Arena gArena;
uint64_t gDmaPa;

void cleanToPoc(const void *start, size_t length)
{
  uint64_t ctr = 0;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
  const uintptr_t line = uintptr_t(4) << ((ctr >> 16) & 15);
  for (uintptr_t a = uintptr_t(start) & ~(line - 1); a < uintptr_t(start) + length; a += line)
    __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
  dsb();
}

bool dmaWindow()
{
  if (gArena.va) return true;
  const uint64_t bytes = kDmaWindowBytes;
  IOBufferMemoryDescriptor *buffer = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
      kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), bytes,
      0x0000000fffe00000ull);   // 36 bits, 2 MiB aligned
  if (!buffer) {
    note("dma: no %llu MiB contiguous below 2^36", (unsigned long long)(bytes >> 20));
    return false;
  }
  if (buffer->prepare() != kIOReturnSuccess) {
    buffer->release();
    note("dma: the window could not be prepared");
    return false;
  }
  IOByteCount contiguous = 0;
  const uint64_t pa = buffer->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
  uint8_t *cached = static_cast<uint8_t *>(buffer->getBytesNoCopy());
  if (!pa || !cached || contiguous < bytes || pa + bytes > (1ull << 36)) {
    buffer->complete();
    buffer->release();
    note("dma: the window is not usable (pa %#llx contiguous %llu)", (unsigned long long)pa, (unsigned long long)contiguous);
    return false;
  }
  bzero(cached, size_t(bytes));
  uint8_t *va = nullptr;
  if (gArgs.iova) {
    dsb();
    va = cached;
  } else {
    cleanToPoc(cached, size_t(bytes));
    gDmaMap = buffer->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
    va = gDmaMap ? reinterpret_cast<uint8_t *>(gDmaMap->getVirtualAddress()) : nullptr;
    if (!va) {
      buffer->complete();
      buffer->release();
      note("dma: no write-combined mapping of the window");
      return false;
    }
  }
  gDmaBuffer = buffer;
  gDmaPa = pa;
  // sm8750-wifi-iova=1: the chip's addresses are the 32-bit window's, which the SMMU translates to this range (iovaWindow()
  // below, called once stream 0x1401 has its bank); otherwise they are physical, which only works while the stream bypasses.
  arenaInit(gArena, va, gArgs.iova ? uint64_t(kIovaWindowBase) : pa, uint32_t(bytes));
  note("dma: %llu MiB at %#llx (%s mapping %p), the endpoint's addresses are %s",
       (unsigned long long)(bytes >> 20), (unsigned long long)pa, gArgs.iova ? "cached dma-coherent" : "write-combined", va,
       gArgs.iova ? "this window's 32-bit addresses (stream 0x1401 translates)" : "physical (stream 0x1401 bypasses)");
  return true;
}

// ---- the 32-bit window for the endpoint's stream (WifiSmmuWindow.h), with sm8750-wifi-iova=1 ----
// The page table is a buffer of its own, not part of the window: the chip can reach every byte of the window, and its own
// translation tables must not be among them. The context bank uses coherent WBWA/ISH walks (sm8750.dtsi apps_smmu dma-coherent).
IOBufferMemoryDescriptor *gIovaTable;
iova::Window gIovaWindow;
iova::Plan gIovaPlan;

bool iovaWindow()
{
  if (!mapSmmu()) return false;
  IOBufferMemoryDescriptor *table = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
      kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), iova::kTableBytes,
      0x0000000ffffff000ull);   // 36 bits, 4 KiB aligned
  if (!table || table->prepare() != kIOReturnSuccess) {
    if (table) table->release();
    note("iova: no page table of %llu bytes", (unsigned long long)iova::kTableBytes);
    return false;
  }
  IOByteCount contiguous = 0;
  const uint64_t tablePa = table->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
  uint64_t *words = static_cast<uint64_t *>(table->getBytesNoCopy());
  if (!tablePa || !words || contiguous < iova::kTableBytes) {
    table->complete();
    table->release();
    note("iova: the page table is not usable (pa %#llx)", (unsigned long long)tablePa);
    return false;
  }
  if (!iova::buildWindow(gIovaWindow, words, words + 512, tablePa, gDmaPa, kDmaWindowBytes,
                         kIovaWindowBase, true)) {
    table->complete();
    table->release();
    note("iova: the window (%#x + %u MiB over %#llx) does not fit the rule", kIovaWindowBase, kDmaWindowBytes >> 20,
         (unsigned long long)gDmaPa);
    return false;
  }
  dsb();   // order coherent page-table writes before SMMU bank activation
  gIovaTable = table;
  // The self-check before the chip is given any of these addresses: every block translates to where the window really is.
  for (uint32_t block = 0; block < gIovaWindow.blocks; ++block) {
    const uint64_t at = uint64_t(gIovaWindow.base) + uint64_t(block) * kIovaBlockBytes;
    if (iova::translate(gIovaWindow, at) == gDmaPa + uint64_t(block) * kIovaBlockBytes) continue;
    note("iova: the table does not translate %#llx: the window is not usable", (unsigned long long)at);
    return false;
  }
  const char *failure = nullptr;
  uint32_t rbSctlr = 0, rbCba2r = 0, rbCbar = 0, rbTtbr0Hi = 0, rbTtbr0Lo = 0, rbTcr = 0, rbTcr2 = 0, rbMair0 = 0, rbFsr = 0;
  uint32_t rbSmr = 0, rbS2cr = 0;
  {
    Sm8750AppsSmmuGuard smmuGuard(0x57494630u);
    if (!smmuGuard.held) {
      gIovaPlan.error = "apps SMMU lock timeout";
    } else {
      gIovaPlan = iova::plan(kStreamEndpoint, kSmmuBytes, [](uint32_t off) { return smmuRead(off); });
      if (!gIovaPlan.error) {
        const uint64_t deadline = nowMs() + 100;
        failure = iova::apply(gIovaPlan, kStreamEndpoint, tablePa, [](uint32_t off) { return smmuRead(off); },
                              [](uint32_t off, uint32_t v) { wr32(gSmmuVa + off, v); dsb(); },
                              [deadline] { return nowMs() >= deadline; }, true);
        const uint32_t cb = gIovaPlan.cb;
        if (failure) {
          rbSctlr = smmuRead(cb + iova::kCbSctlr);
          rbCba2r = smmuRead(iova::cba2rOffset(gIovaPlan.bank));
          rbCbar = smmuRead(iova::cbarOffset(gIovaPlan.bank));
          rbTtbr0Hi = smmuRead(cb + iova::kCbTtbr0Hi);
          rbTtbr0Lo = smmuRead(cb + iova::kCbTtbr0Lo);
          rbTcr = smmuRead(cb + iova::kCbTcr);
          rbTcr2 = smmuRead(cb + iova::kCbTcr2);
          rbMair0 = smmuRead(cb + iova::kCbMair0);
          rbFsr = smmuRead(cb + iova::kCbFsr);
          wr32(gSmmuVa + cb + iova::kCbSctlr, 0);   // the bank off again: the stream never pointed at it
          dsb();
        } else {
          rbSmr = smmuRead(0x800 + 4 * gIovaPlan.slot);
          rbS2cr = smmuRead(0xc00 + 4 * gIovaPlan.slot);
          rbSctlr = smmuRead(cb + iova::kCbSctlr);
        }
      }
    }
  }
  note("iova: window %#x + %u MiB -> %#llx in %u blocks of 2 MiB, table at %#llx; SMMU groups %u banks %u pages %u: %s slot %u "
       "bank %u (output %u bits)",
       gIovaWindow.base, gIovaWindow.bytes >> 20, (unsigned long long)gDmaPa, gIovaWindow.blocks,
       (unsigned long long)tablePa, gIovaPlan.groups, gIovaPlan.banks, gIovaPlan.pages,
       gIovaPlan.reuse ? "the stream's own" : "free", gIovaPlan.slot, gIovaPlan.bank, iova::kPaBits[gIovaPlan.pasize]);
  if (gIovaPlan.error) {
    note("iova: no context bank for stream %#x: %s", kStreamEndpoint, gIovaPlan.error);
    return false;
  }
  if (failure) {
    note("iova: stream %#x did not take the window: %s", kStreamEndpoint, failure);
    note("iova: bank %u read back: sctlr %08x (wrote %08x) cba2r %08x (1) cbar %08x (%08x) ttbr0 %08x:%08x (%08x:%08x) tcr %08x (%08x) "
         "tcr2 %08x mair0 %08x (%08x) fsr %08x",
         gIovaPlan.bank, rbSctlr, iova::kSctlrWindow, rbCba2r, rbCbar, iova::kCbarStage1, rbTtbr0Hi, rbTtbr0Lo,
         iova::ttbr0Hi(tablePa, gIovaPlan.bank), uint32_t(tablePa), rbTcr, iova::kTcrCoherent, rbTcr2, rbMair0,
         iova::kMair0Coherent, rbFsr);
    return false;
  }
  note("iova: stream %#x translates through bank %u (smr %08x s2cr %08x sctlr %08x)", kStreamEndpoint, gIovaPlan.bank,
       rbSmr, rbS2cr, rbSctlr);
  return true;
}

IOMemoryMap *gBarMap;
uintptr_t gBarVa;
uint32_t gBarBytes;

bool mapBar(uint64_t pa, uint32_t bytes)
{
  if (gBarVa) return true;
  if (!pa || !bytes || bytes > 0x400000) return false;
  IODeviceMemory *m = IODeviceMemory::withRange(pa, bytes);
  IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  if (!map) return false;
  gBarMap = map;
  gBarVa = uintptr_t(map->getVirtualAddress());
  gBarBytes = bytes;
  return true;
}

uint32_t barRd(void *, uint32_t off)
{
  if ((off & 3) || off + 4 > gBarBytes) {
    ++gBadAccess;
    return 0xffffffffu;
  }
  return rd32(gBarVa + off);
}
void barWr(void *, uint32_t off, uint32_t value)
{
  if ((off & 3) || off + 4 > gBarBytes) {
    ++gBadAccess;
    return;
  }
  dmaWmb();   // order normal-memory DMA descriptors/buffers before any MMIO write (Linux writel __iowmb)
  wr32(gBarVa + off, value);
  dsb();
}
const MhiIo gMhiIo = {nullptr, barRd, barWr};

// The chip's own registers above 0x80000 through its remap window; level 4 reads only the SoC version, for the log, and level 6
// reaches the copy engine's rings the same way. One thread owns the window (the interrupt handler never touches the chip), so
// the two accesses of a windowed read or write are never interleaved with another's.
uint32_t chipRead(uint32_t address)
{
  if (address < kChipWindowStart) return barRd(nullptr, address);
  barWr(nullptr, kChipWindowReg, kChipWindowEnable | ((address >> kChipWindowShift) & kChipWindowMask));
  (void)barRd(nullptr, kChipWindowReg);
  return barRd(nullptr, kChipWindowStart + (address & kChipWindowRange));
}
void chipWrite(uint32_t address, uint32_t value)
{
  if (address < kChipWindowStart) {
    barWr(nullptr, address, value);
    return;
  }
  barWr(nullptr, kChipWindowReg, kChipWindowEnable | ((address >> kChipWindowShift) & kChipWindowMask));
  (void)barRd(nullptr, kChipWindowReg);
  barWr(nullptr, kChipWindowStart + (address & kChipWindowRange), value);
}
uint32_t chipIoRead(void *, uint32_t address) { return chipRead(address); }
void chipIoWrite(void *, uint32_t address, uint32_t value) { chipWrite(address, value); }
const ChipIo gChipIo = {nullptr, chipIoRead, chipIoWrite};

// ---- level 4's diagnostics (P16, 2026-11-12: the boot loader never took the image, BHI status ffffffff, error ef0e0003) ----
// The MHI register block as the chip has it, eight words a line: the core registers, BHI (the serial number at +0x40 masked: it is
// per unit) and BHIe. Reads only, of registers both MHI hosts read.
void dumpRegs(const char *when, const char *what, uint32_t base, uint32_t bytes, uint32_t masked)
{
  for (uint32_t off = 0; off < bytes; off += 32) {
    char line[120];
    size_t n = 0;
    for (uint32_t k = off; k < off + 32 && k < bytes && n + 10 < sizeof line; k += 4)
      n += size_t(k == masked ? snprintf(line + n, sizeof line - n, " --------")
                              : snprintf(line + n, sizeof line - n, " %08x", barRd(nullptr, base + k)));
    note("level 4: %s: %s +%02x:%s", when, what, off, line);
  }
}
void dumpMhi(const char *when, const MhiBoot &b)
{
  dumpRegs(when, "MHI", 0, kMhiCoreDumpBytes, ~0u);
  dumpRegs(when, "BHI", b.bhi, kBhiDumpBytes, kBhiSerialNumber);
  dumpRegs(when, "BHIe", b.bhie, kBhieDumpBytes, ~0u);
}

// What level 4's loop watches besides the state machine, one line whenever any of it changes (at most kSnapLines lines).
struct MhiSnap {
  uint32_t status = 0, ee = 0, bhi = 0, err = 0, bhie = 0;
  bool operator!=(const MhiSnap &o) const { return status != o.status || ee != o.ee || bhi != o.bhi || err != o.err || bhie != o.bhie; }
};
constexpr unsigned kSnapLines = 48;
MhiSnap mhiSnap(const MhiBoot &b)
{
  MhiSnap s;
  s.status = barRd(nullptr, kMhiStatus);
  s.ee = barRd(nullptr, b.bhi + kBhiExecEnv);
  s.bhi = barRd(nullptr, b.bhi + kBhiStatus);
  s.err = barRd(nullptr, b.bhi + kBhiErrCode);
  s.bhie = barRd(nullptr, b.bhie + kBhieTxVecStatus);
  return s;
}
void noteSnap(const char *when, uint64_t ms, const MhiSnap &s)
{
  note("level 4: %s +%llu ms: MHISTATUS %08x (state %#x%s%s), EE %08x, BHI status %08x, error code %08x, BHIe status %08x", when,
       (unsigned long long)ms, s.status, (s.status >> kMhiStateShift) & 0xffu, (s.status & kMhiStatusReady) ? ", ready" : "",
       (s.status & kMhiStatusSysErr) ? ", SYSERR" : "", s.ee, s.bhi, s.err, s.bhie);
}

// The chip's power-on reset before BHI (WifiPbl.h chipPowerOnReset: ath12k's whole power-up recipe), then the MHI host's clear of
// the receive vector block. chipRead/chipWrite write the window register before every access, so the window the global reset
// clears needs nothing restored here.
void chipPowerOn(MhiBoot &b)
{
  ChipReset r;
  chipPowerOnReset(gChipIo, [](unsigned ms) { IOSleep(ms); }, b.bhi, r);
  const unsigned rx = mhiClearRxVectors(b);
  note("level 4: chip power-on reset: chip LTSSM %08x -> %08x (%u writes), GCC hot reset %08x -> %08x, interrupts cleared, QFPROM "
       "power %08x -> %08x (VDD4BLOW %s), BHIe vector words cleared, Q6 cookie %08x",
       r.ltssmBefore, r.ltssm, r.ltssmWrites, r.hotResetBefore, r.hotReset, r.qfpromBefore, r.qfprom,
       (r.qfpromBefore & kChipQfpromVdd4Blow) ? (r.qfprom & kChipQfpromVdd4Blow ? "was on, still on" : "was on, now off")
                                              : "was off",
       r.cookie);
  note("level 4: chip power-on reset: warm entry %08x -> %08x, reset cause %08x, global reset %08x -> %08x%s, MHISTATUS %08x -> "
       "%08x after MHICTRL's reset, EE %08x; %u receive vector words cleared",
       r.warm, r.warmAfter, r.cause, r.globalBefore, r.globalAfter, r.linkLost ? " (the link went down)" : "", r.mhiStatusBefore,
       r.mhiStatusAfter, r.ee, rx);
}

// What the boot loader reports it read from the chip's fuses (WifiPbl.h bhiIdentity): counts and a digest, never the values.
void noteIdentity(const char *when, const MhiBoot &b)
{
  if (b.bhi + kBhiOemPkHash + 4 * kBhiOemPkHashWords > b.reglen) return;
  const BhiIdentity id = bhiIdentity([](uint32_t off) { return barRd(nullptr, off); }, b.bhi);
  note("level 4: BHI identity %s: MSM hardware ID %u of %u words non-zero, OEM public key hash %u of %u non-zero (%u all ones), "
       "digest %08x",
       when, id.hwIdNonZero, kBhiMsmHwIdWords, id.pkHashNonZero, kBhiOemPkHashWords, id.pkHashAllOnes, id.digest);
}

// ---- the TLP counters of both ends, the image as the chip reads it ----
RasDes gRasRoot, gRasEndpoint;

uint32_t cfgRd(uint32_t off) { return hwRead(nullptr, kWinCfg, off); }
void cfgWr(uint32_t off, uint32_t v) { hwWrite(nullptr, kWinCfg, off, v, "endpoint TLP counter control"); }
uint32_t dbiRd(uint32_t off) { return hwRead(nullptr, kWinDbi, off); }
void dbiWr(uint32_t off, uint32_t v) { hwWrite(nullptr, kWinDbi, off, v, "root port TLP counter control"); }

// ---- the interrupt (WifiIrq.h) ----
// The MSIs are addressed to a page of the DMA window nothing else uses. The receiver keeps them from it, so a changed pattern
// says that the chip sent an MSI and the receiver did not take it.
constexpr uint32_t kMsiPageFill = 0xa5a5a5a5u;
volatile uint32_t *gMsiPage;
uint64_t gMsiAddress;
MsiSetup gMsi;
IOSimpleLock *gMsiLock;
MsiReceiver gMsiReceiver;   // under gMsiLock
sm8750irq::SpiLine gMsiLine;
sm8750irq::Waiter gWork;    // the one word the ladder's thread sleeps on

struct DbiIo {
  uint32_t read(uint32_t off) const { return rd32(gWin[kWinDbi].va + off); }
  void write(uint32_t off, uint32_t v) const
  {
    wr32(gWin[kWinDbi].va + off, v);
    dsb();
  }
};

void msiWr(uint32_t off, uint32_t v) { hwWrite(nullptr, kWinCfg, off, v, "endpoint MSI capability / command"); }

// Primary interrupt context, on the boot CPU.
void msiInterrupt(void *)
{
  IOSimpleLockLock(gMsiLock);
  const uint32_t vectors = gMsiReceiver.take(DbiIo());
  IOSimpleLockUnlock(gMsiLock);
  if (vectors || gMsiLine.stray()) gWork.kick();
}

template <class Do>
void withMsiReceiver(Do act)
{
  const IOInterruptState was = IOSimpleLockLockDisableInterrupt(gMsiLock);
  act(gMsiReceiver);
  IOSimpleLockUnlockEnableInterrupt(gMsiLock, was);
}

void irqReport(const char *when)
{
  const DbiIo dbi;
  const bool open = gMsiReceiver.open;
  note("interrupts %s: %llu taken (MHI %llu, copy engine %llu, data path %llu); SPI %u %s, %llu delivered, %llu stray; receiver "
       "status %08x mask %08x enable %08x; the MSIs' page %s", when, (unsigned long long)gMsiReceiver.taken,
       (unsigned long long)gMsiReceiver.takenMhi, (unsigned long long)gMsiReceiver.takenCe,
       (unsigned long long)gMsiReceiver.takenDp, kMsiSpi, gMsiLine.live() ? "on" : gMsiLine.tripped ? "off (a storm)" : "not attached",
       (unsigned long long)gMsiLine.count(), (unsigned long long)gMsiLine.strays, open ? dbi.read(kDbiMsiStatus) : 0,
       open ? dbi.read(kDbiMsiMask) : 0, open ? dbi.read(kDbiMsiEnable) : 0,
       !gMsiPage ? "missing" : *gMsiPage == kMsiPageFill ? "untouched" : "written: the receiver let an MSI by");
}

bool irqOpen(const LinkState &link)
{
  uint64_t bus = 0;
  uint8_t *page = arenaAlloc(gArena, 4096, &bus);
  if (!gMsiLock) gMsiLock = IOSimpleLockAlloc();
  if (!page || !gMsiLock) return false;
  gMsiPage = reinterpret_cast<volatile uint32_t *>(page);
  *gMsiPage = kMsiPageFill;
  dsb();
  gMsiAddress = bus;
  hwWrite(nullptr, kWinParf, kParfIntAllMask, hwRead(nullptr, kWinParf, kParfIntAllMask) | kParfIntMsiLines,
          "PARF: the MSI lines let through");
  withMsiReceiver([](MsiReceiver &r) { r.start(DbiIo(), gMsiAddress); });
  if (gMsiLine.up) {
    gMsiLine.enable();
  } else {
    const IOReturn rc = gMsiLine.attach(sm8750irq::intid(kMsiSpi), false, msiInterrupt, nullptr);
    note("level 4: interrupts: SPI %u attached: %#x, readback %#x, router %#llx", kMsiSpi, rc, gMsiLine.readback,
         (unsigned long long)gMsiLine.router);
  }
  const bool on = msiEnable(gMsi, cfgRd, msiWr, link.endpointMsiCap, bus, kMsiVectorMhi);
  note("level 4: interrupts: the endpoint's MSI: cap %#x control %04x -> %04x (%s addresses), address %08x:%08x data %04x, command "
       "%08x: %s; PARF's gate %08x",
       gMsi.cap, gMsi.ctlBefore, gMsi.ctl, gMsi.is64 ? "64-bit" : "32-bit", gMsi.addressHi, gMsi.addressLo, gMsi.data, gMsi.command,
       on ? "on" : gMsi.why, hwRead(nullptr, kWinParf, kParfIntAllMask));
  return true;
}

// Before the controller loses its power: the handler touches no register of it after this, and the line of a block without power
// says nothing.
void irqClose()
{
  if (!gMsiLock) return;
  gMsiLine.disable();
  withMsiReceiver([](MsiReceiver &r) { r.stop(DbiIo()); });
}

// ---- the ladder's thread's sleep ----
// Every wait of levels 5 to 8 and of the park between two passes is one sleep on gWork: an interrupt ends it, and so does every
// other thread that leaves something for this one (workKick). `seen` is gWork's generation from before the turn looked at
// anything, so nothing that came during the turn is slept over.
constexpr uint32_t kStepMs = 2;   // between two turns of a state machine that moves a step a turn
SleepWatch gSleepWatch;
sm8750irq::WakeStats gWakeStats;

void workKick() { gWork.kick(); }

template <class Entries>
struct WorkPort {
  uint32_t seen;
  Entries entries;
  bool kicked() const { return gWork.now() != seen; }
  void arm() const { withMsiReceiver([](MsiReceiver &r) { r.arm(DbiIo()); }); }
  bool wait(uint32_t ms) const { return gWork.wait(seen, ms); }
  bool live() const { return gMsiLine.live(); }
  uint64_t interrupts() const { return gMsiReceiver.taken; }
};

// `entries()`: whether a ring has something for the next turn.
template <class Entries>
__attribute__((noinline)) void workSleep(uint32_t seen, uint32_t ms, Entries entries)
{
  const Slept slept = sleepForWork(gSleepWatch, WorkPort<Entries>{seen, entries}, ms);
  if (slept == Slept::no) return;
  gWakeStats.count(slept == Slept::interrupt ? sm8750irq::Woke::irq : slept == Slept::kick ? sm8750irq::Woke::kick : sm8750irq::Woke::timeout);
  // (one lost alone may be an entry that came as the sleep ran out)
  if (slept == Slept::lost && gSleepWatch.inARow == 3) irqReport("lost (three sleeps in a row ended with entries in a ring)");
  sm8750irq::WakeStats::Window w;
  if (gWakeStats.due(nowMs(), &w))
    note("wakes: %u in %u s: %u by an interrupt, %u by a kick, %u by the clock; %u interrupt(s) lost since the boot", w.wakeups,
         w.seconds, w.irqs, w.kicks, w.timeouts, gSleepWatch.lost);
}

void rasArm()
{
  gRasRoot.at = rasDesFind(dbiRd);
  gRasEndpoint.at = rasDesFind(cfgRd);
  rasDesArm(gRasRoot, dbiRd, dbiWr);
  rasDesArm(gRasEndpoint, cfgRd, cfgWr);
  note("level 4: TLP counters: root port %s%#x (%u of %u on), endpoint %s%#x (%u of %u on)", gRasRoot.at ? "at " : "none ",
       gRasRoot.at, __builtin_popcount(gRasRoot.on), kRasEventCount, gRasEndpoint.at ? "at " : "none ", gRasEndpoint.at,
       __builtin_popcount(gRasEndpoint.on), kRasEventCount);
}

void rasLine(const char *who, const RasDes &r)
{
  if (!r.at) return;
  char line[300];
  size_t n = 0;
  for (unsigned i = 0; i < kRasEventCount && n + 24 < sizeof line; ++i)
    n += size_t(((r.on >> i) & 1u) ? snprintf(line + n, sizeof line - n, " %s %u", kRasEvents[i].name, r.delta[i])
                                   : snprintf(line + n, sizeof line - n, " %s -", kRasEvents[i].name));
  note("dma: TLPs since the doorbell, %s:%s", who, line);
}

void rasReport()
{
  rasDesRead(gRasRoot, dbiRd, dbiWr);
  rasDesRead(gRasEndpoint, cfgRd, cfgWr);
  rasLine("root port", gRasRoot);
  rasLine("endpoint", gRasEndpoint);
  if (!gRasRoot.at) return;
  // The reading: reads from the chip, and what went back. A 512 KiB image is about a thousand reads of 512 bytes.
  const uint32_t reads = rasDelta(gRasRoot, 7, 0x0c), data = rasDelta(gRasRoot, 7, 0x07), bare = rasDelta(gRasRoot, 7, 0x06);
  if (!rasOn(gRasRoot, 7, 0x0c)) return;
  if (!reads)
    note("dma: the root port received no read request from the chip: the boot loader refused before it fetched anything");
  else
    note("dma: the chip asked for data %u time(s); the root port answered with %u completion(s) with data and %u without (%s)",
         reads, data, bare, bare ? "errors: a read the SMMU or the NoC refused" : data ? "the reads were served" : "no answer");
}

// The image as the chip reads it: the boot loader's buffer and the file's parts in the window, read through its write-combined
// mapping (DRAM), against the stock file's identity.
struct ImageParts {
  Span spans[1 + kMhiMaxSegments];
  unsigned count = 0, fileFrom = 0;   // the file is spans[fileFrom .. count)
  uint32_t bytes = 0;
};
ImageParts gImage;
constexpr uint32_t kBounceBytes = 16384;

void imageHash(const char *when, bool whole)
{
  if (!gImage.count) return;
  uint8_t *bounce = static_cast<uint8_t *>(IOMallocData(kBounceBytes));
  if (!bounce) return note("firmware: %s: no buffer to hash the image through", when);
  auto copy = [](uint8_t *to, const uint8_t *from, uint32_t n) { memcpy(to, from, n); };
  uint8_t sbl[32], file[32];
  hashSpans(gImage.spans, 1, bounce, kBounceBytes, copy, sbl);
  const bool sblStock = sha256Same(sbl, kAmssStockSblSha256);
  if (!whole) {
    IOFreeData(bounce, kBounceBytes);
    note("firmware: %s: the boot loader in the window %s (sha256 %02x%02x%02x%02x...)", when,
         sblStock ? "is still the stock file's first 512 KiB" : "is NOT the stock file's first 512 KiB", sbl[0], sbl[1], sbl[2],
         sbl[3]);
    return;
  }
  // The whole file: the boot loader's buffer is its first 512 KiB, the segments the rest (peach's split; WCN7850's layout would
  // carry the whole file in the segments, and the line says so).
  hashSpans(gImage.spans + gImage.fileFrom, gImage.count - gImage.fileFrom, bounce, kBounceBytes, copy, file);
  IOFreeData(bounce, kBounceBytes);
  const bool fileStock = gImage.bytes == kAmssStockBytes && sha256Same(file, kAmssStockSha256);
  note("firmware: %s: boot loader sha256 %02x%02x%02x%02x... (%s), the file as the window holds it, %u bytes, sha256 "
       "%02x%02x%02x%02x... (%s)",
       when, sbl[0], sbl[1], sbl[2], sbl[3], sblStock ? "the stock file's first 512 KiB" : "NOT the stock boot loader", gImage.bytes,
       file[0], file[1], file[2], file[3], fileStock ? "matches the board firmware manifest" : "board firmware digest mismatch");
}

// After a failed level 4: where the chip's DMA went. The PCI status and AER words of both ends (a request the root complex
// refused leaves "received master/target abort" or an AER bit in the endpoint; a completion that never came, a completion
// timeout), the controller's interrupt status, the SMMU's global fault (an unmatched stream: sGFSYNR1 holds the stream it came
// with) and the endpoint bank's fault registers. Reads only.
uint32_t aerAt(unsigned win)
{
  uint32_t at = kExtCapStart;
  for (unsigned guard = 0; at >= kExtCapStart && at + 0x14 <= 0x1000 && guard < 32; ++guard) {
    const uint32_t h = hwRead(nullptr, win, at);
    if (!h || h == 0xffffffffu) return 0;
    if ((h & 0xffffu) == kExtCapAer) return at;
    at = (h >> 20) & 0xffcu;
  }
  return 0;
}
void dmaReport(const LinkState &link)
{
  const uint32_t epAer = aerAt(kWinCfg), rpAer = aerAt(kWinDbi), epStatus = hwRead(nullptr, kWinCfg, 0x04);
  note("dma: endpoint command/status %08x%s, device control/status %08x; AER%s uncorrectable %08x correctable %08x", epStatus,
       (epStatus & kStatusErrorBits) ? " (error bits set)" : "", link.endpointCap ? hwRead(nullptr, kWinCfg, link.endpointCap + 0x08) : 0,
       epAer ? "" : " (no capability)", epAer ? hwRead(nullptr, kWinCfg, epAer + kAerUncorrectable) : 0,
       epAer ? hwRead(nullptr, kWinCfg, epAer + kAerCorrectable) : 0);
  note("dma: root port command/status %08x, secondary status %04x, device control/status %08x, BAR0 %08x BAR1 %08x; AER%s "
       "uncorrectable %08x correctable %08x; PARF interrupt status %08x",
       hwRead(nullptr, kWinDbi, kDbiCommand), hwRead(nullptr, kWinDbi, 0x1c) >> 16,
       link.expCap ? hwRead(nullptr, kWinDbi, link.expCap + 0x08) : 0, hwRead(nullptr, kWinDbi, 0x10), hwRead(nullptr, kWinDbi, 0x14),
       rpAer ? "" : " (no capability)", rpAer ? hwRead(nullptr, kWinDbi, rpAer + kAerUncorrectable) : 0,
       rpAer ? hwRead(nullptr, kWinDbi, rpAer + kAerCorrectable) : 0, hwRead(nullptr, kWinParf, kParfIntAllStatus));
  if (!gSmmuVa) return;
  note("dma: SMMU sCR0 %08x, global fault sGFSR %08x sGFSYNR0 %08x sGFSYNR1 %08x (stream %#x) sGFSYNR2 %08x sGFAR %08x:%08x",
       smmuRead(0x000), smmuRead(0x048), smmuRead(0x050), smmuRead(0x054), smmuRead(0x054) & 0xffffu, smmuRead(0x058),
       smmuRead(0x044), smmuRead(0x040));
  const bool window = gArgs.iova && !gIovaPlan.error && gIovaPlan.cb;
  const unsigned bank = window ? gIovaPlan.bank : gEndpointBank;
  if (bank == ~0u) return;
  const uint32_t cb = window ? gIovaPlan.cb : (gSmmuPages + bank) * 4096u;
  note("dma: SMMU bank %u (%s): sctlr %08x fsr %08x far %08x:%08x fsynr0 %08x", bank, window ? "the 32-bit window" : "bypass",
       smmuRead(cb + iova::kCbSctlr), smmuRead(cb + iova::kCbFsr), smmuRead(cb + 0x064), smmuRead(cb + 0x060), smmuRead(cb + 0x068));
}

MhiContexts gContexts;
Ipcr gIpcr;                       // level 5's two channels, planned by level 4 before the boot when level 5 follows
bool gIpcrPlanned;
uint32_t gMhiRegLen;
MhiBoot gBoot;                   // level 4's register layout (BHI, BHIe), for the crash report of any later level
const LinkState *gLinkState;      // for dmaReport after a crash

// The endpoint quiesced before its link goes to L2, as ath12k_pci_power_down does before the PCI core and pcie-qcom suspend it
// (behaviour only): its MSI off, then the chip's software reset (WifiPbl.h chipSwReset: its processors and DMA engines stop). Only
// while the chip's registers are reachable: level 4 has mapped BAR0 and read the MHI layout (gLinkState), and the link is up.
struct ChipQuiesce {
  bool done = false, msiOff = false;
  ChipReset reset;
};
ChipQuiesce gQuiesce;
void chipQuiesce()
{
  renew(gQuiesce);
  if (!gLinkState || !gBarVa || !gWin[kWinDbi].va || !gWin[kWinGcc].va || !pcieAccessible(gHw) ||
      !(hwRead(nullptr, kWinDbi, kPortDebug1) & kPortDebug1LinkUp))
    return;
  if (gMsi.enabled && gMsi.cap) {
    msiWr(gMsi.cap, cfgRd(gMsi.cap) & ~(uint32_t(kMsiCtlEnable) << 16));
    gQuiesce.msiOff = true;
  }
  chipSwReset(gChipIo, [](unsigned ms) { IOSleep(ms); }, gQuiesce.reset);
  gQuiesce.done = true;
}

// PCIe0's suspend in Linux's order (WifiBringup.h pcieSuspend), the endpoint quiesced first; endpointOff gives the rails' owner
// bit back once PERST# is asserted and WLAN_EN low. The caller has the TLMM window.
template <class EndpointOff>
PcieSuspend pcieSuspendNow(EndpointOff endpointOff)
{
  irqClose();
  chipQuiesce();
  PcieSuspend s;
  if (gWin[kWinGcc].va && gWin[kWinTcsr].va && gWin[kWinParf].va && gWin[kWinDbi].va) {
    s = pcieSuspend(gHw, endpointOff);
  } else {
    safeOff(gHw);
    endpointOff();
    s.down = pcieDownNow();
  }
  IOLog("Sm8750Wifi: pcie0 suspend: chip reset %u (msi off %u, global reset %08x -> %08x%s), link %s: PME_Turn_Off %u, L2 %u "
        "(LTSSM %#x -> %#x, %u polls); PERST# then WLAN_EN; NoC vote withdrawn %u before the power domain\n",
        gQuiesce.done, gQuiesce.msiOff, gQuiesce.reset.globalBefore, gQuiesce.reset.globalAfter,
        gQuiesce.reset.linkLost ? ", the link went down under it" : "",
        !s.l2.accessible ? "controller down" : s.l2.linkUp ? "up" : "not up", s.l2.sent, s.l2.reached,
        s.l2.ltssmBefore & kLtssmMask, s.l2.ltssmAfter & kLtssmMask, s.l2.polls, s.down.busReleased);
  return s;
}

// ---- the crash dump (WifiRddm.h) ----
// Given to the chip before the boot loader's doorbell, right after the receive block's clear, as the MHI host gives its table in
// the power-up's preparation; read back once the firmware reports its crash dump environment or a system error.
Rddm gRddm;
bool gRddmArmed, gCrashReported;
constexpr uint32_t kRddmEnterMs = 1000, kRddmWaitMs = 3000, kRddmRearmMs = 1500;

void rddmSetup(const MhiBoot &b)
{
  if (!rddmPlan(gRddm, gArena, kRddmBytes)) {
    note("level 4: crash dump: the DMA window has no room for %u KiB of segments: not given to the chip", kRddmBytes / 1024);
    return;
  }
  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);
  gRddmArmed = true;
  note("level 4: crash dump: %u segments of %u KiB from bus %#llx, the vector table at %#llx (%u bytes), given to the chip "
       "before the boot with session %#x (receive status %08x)",
       gRddm.segments, gRddm.segBytes / 1024, (unsigned long long)gRddm.segBus[0], (unsigned long long)gRddm.tableBus,
       gRddm.tableBytes, gRddm.seq, barRd(nullptr, b.bhie + kBhieRxVecStatus));
}

// Whether the device has written anything into the first segment's first page yet (the re-arm below only happens to a dump that
// never started).
bool rddmTouched()
{
  if (!gRddm.segments) return false;
  for (uint32_t i = 0; i < 4096; i += 8)
    if (*reinterpret_cast<volatile uint64_t *>(gRddm.seg[0] + i)) return true;
  return false;
}

// The firmware died (`when` says where): what MHI and BHI say, the dump once the chip has written it, its decode, and where the
// chip's DMA went. Once per boot; bounded by kRddmEnterMs + kRddmWaitMs.
void crashReport(const char *when)
{
  if (gCrashReported) return;
  gCrashReported = true;
  // The firmware is dead: nothing waits on this host any more, and the crash's own lines must never be the ones a full buffer
  // drops, so the held lines come out first and these are printed as they are written.
  deferFlush();
  const MhiBoot &b = gBoot;
  MhiHealth h = mhiHealth(gMhiIo, b.bhi);
  note("crash: %s: MHISTATUS %08x (state %#x%s), EE %s, BHI error code %08x, debug %08x %08x %08x, receive status %08x", when,
       h.status, h.state, h.sysErr ? ", SYSERR" : "", mhiEeName(h.ee), barRd(nullptr, b.bhi + kBhiErrCode),
       barRd(nullptr, b.bhi + kBhiErrDbg1), barRd(nullptr, b.bhi + kBhiErrDbg2), barRd(nullptr, b.bhi + kBhiErrDbg3),
       barRd(nullptr, b.bhie + kBhieRxVecStatus));
  const uint64_t start = nowMs();
  while (!h.rddm && !h.gone && nowMs() - start < kRddmEnterMs) {   // a system error comes first; the dump environment follows
    IOSleep(5);
    h = mhiHealth(gMhiIo, b.bhi);
  }
  if (!h.rddm) note("crash: the chip is not in its crash dump environment after %llu ms (EE %s%s)",
                    (unsigned long long)(nowMs() - start), mhiEeName(h.ee), h.gone ? ", MHISTATUS all ones" : "");
  if (!gRddmArmed) {
    note("crash: no dump segments were given to the chip: the reason cannot be read back");
  } else {
    uint32_t poll = kRddmWaiting;
    bool rearmed = false;
    while (nowMs() - start < kRddmEnterMs + kRddmWaitMs) {
      poll = rddmPoll(gRddm, gMhiIo, b.bhie);
      if (poll != kRddmWaiting) break;
      // A dump that never started by now: the table given once more with a new session (the device may only look at the doorbell
      // in its dump environment). Never while data is arriving.
      if (!rearmed && h.rddm && nowMs() - start >= kRddmRearmMs && !rddmTouched()) {
        rddmArm(gRddm, gMhiIo, b.bhie, gRddm.seq + 0x101u);
        rearmed = true;
      }
      IOSleep(5);
    }
    note("crash: dump %s after %llu ms: receive status %08x (session %s%s)", rddmPollName(poll),
         (unsigned long long)(nowMs() - start), gRddm.status, rddmSessionMatches(gRddm) ? "ours" : "not ours",
         rearmed ? "; the table was given once more" : "");
    uint8_t *scratch = static_cast<uint8_t *>(IOMallocData(kRddmScratchBytes));
    RddmReport *rep = static_cast<RddmReport *>(IOMallocData(sizeof(RddmReport)));
    if (!scratch || !rep) {
      note("crash: no memory to decode the dump");
    } else {
      const uint32_t serial = barRd(nullptr, b.bhi + kBhiSerialNumber);
      rddmDecode(gRddm, scratch, [](uint8_t *to, const uint8_t *from, uint32_t n) { memcpy(to, from, n); }, serial, *rep);
      note("crash: dump: %u of %u segment(s) hold data, the data ends at +%#llx", rep->segmentsWithData, gRddm.segments,
           (unsigned long long)rep->dataEnd);
      if (rep->header) {
        note("crash: dump header: version %#x, %u bytes (%s), %u entr%s", rep->version, rep->headerBytes,
             rep->sizeFirst ? "the size first" : "the version first", rep->entries, rep->entries == 1 ? "y" : "ies");
        for (uint32_t i = 0; i < rep->files; ++i) {
          const RddmFile &f = rep->file[i];
          note("crash: file %u: \"%s\" (\"%s\"), %llu bytes at +%#llx%s, device address %#llx", i, f.name, f.description,
               (unsigned long long)f.size, (unsigned long long)f.offset, f.inDump ? "" : " (not inside the segments)",
               (unsigned long long)f.base);
        }
      } else if (rep->why) {
        note("crash: dump header not decoded (%s): first words %08x %08x", rep->why, rep->word0, rep->word1);
      }
      if (rep->reason[0])
        note("crash: the firmware's failure reason (file \"%s\"): \"%s\"", rep->file[rep->reasonFile].name, rep->reason);
      else if (rep->reasonFile >= 0)
        note("crash: the failure reason file \"%s\" is empty", rep->file[rep->reasonFile].name);
      for (unsigned i = 0; i < rep->strings; ++i)
        note("crash: error-like text in the first segment at +%#llx: \"%s\"", (unsigned long long)rep->string[i].at,
             rep->string[i].text);
      if (!rep->reason[0] && rep->dataEnd)
        note("crash: %u error-like string(s) in the first segment, %u shown; nothing else of the dump is printed",
             rep->candidates, rep->strings);
    }
    if (scratch) IOFreeData(scratch, kRddmScratchBytes);
    if (rep) IOFreeData(rep, sizeof(RddmReport));
  }
  dumpMhi("at the crash", b);
  if (gLinkState) dmaReport(*gLinkState);   // the SMMU's fault registers say whether the chip's DMA left the window
  irqReport("at the crash");
}

struct FirmwarePlan {
  FwLayout layout;
  uint32_t bytes = 0, segments = 0, tableEntries = 0;
  uint64_t sblBus = 0, tableBus = 0, contextBus = 0, segmentBus[kMhiMaxSegments] = {};
  int rc = 0;
};

// The image into the DMA window: the boot loader into its buffer, each 512 KiB segment into its own, then the BHIe vector table.
// Nothing of it is logged.
bool loadFirmware(FirmwarePlan &plan)
{
  plan.rc = sm8750_wifi_firmware_stat(kAmssName, &plan.bytes);
  if (plan.rc) {
    note("firmware: no %s (%d%s)", kAmssName, plan.rc, plan.rc == Sm8750WifiFwNotReady ? ": not handed over yet" : "");
    return false;
  }
  uint8_t magic[kElfMagicBytes] = {};
  const bool haveMagic = plan.bytes > kMhiSblBytes &&
                         !sm8750_wifi_firmware_read(kAmssName, kMhiSblBytes, magic, sizeof magic);
  if (!firmwareLayout(haveMagic ? magic : nullptr, plan.bytes, kMhiSblBytes, plan.layout)) {
    note("firmware: %s (%u bytes) has no usable layout", kAmssName, plan.bytes);
    return false;
  }
  note("firmware: %s, %u bytes: boot loader %u bytes, %s image %u bytes at %u", kAmssName, plan.bytes, plan.layout.sblBytes,
       plan.layout.split ? "a second ELF" : "the whole file", plan.layout.imageBytes, plan.layout.imageOffset);
  plan.segments = (plan.layout.imageBytes + kMhiSegBytes - 1) / kMhiSegBytes;
  if (plan.segments > kMhiMaxSegments) {
    note("firmware: %u segments of 512 KiB is more than the %u this driver plans for", plan.segments, kMhiMaxSegments);
    return false;
  }
  uint8_t *sbl = arenaAlloc(gArena, kMhiSblBytes, &plan.sblBus);
  if (!sbl) return note("firmware: the DMA window has no room for the boot loader"), false;
  if (sm8750_wifi_firmware_read(kAmssName, 0, sbl, plan.layout.sblBytes))
    return note("firmware: the boot loader could not be read"), false;
  // The parts as the chip will read them, for the identity check below and the one after a failure: the boot loader's
  // buffer, then the segments. With peach's split the file is the buffer and the segments; with one image it is the segments.
  renew(gImage);
  gImage.spans[gImage.count++] = Span{sbl, plan.layout.sblBytes};
  uint64_t addresses[kMhiMaxSegments] = {};
  for (uint32_t i = 0; i < plan.segments; ++i) {
    uint8_t *segment = arenaAlloc(gArena, kMhiSegBytes, &plan.segmentBus[i]);
    if (!segment) return note("firmware: the DMA window has no room for segment %u", i), false;
    const uint32_t done = i * kMhiSegBytes, left = plan.layout.imageBytes - done;
    if (sm8750_wifi_firmware_read(kAmssName, plan.layout.imageOffset + done, segment, left < kMhiSegBytes ? left : kMhiSegBytes))
      return note("firmware: segment %u could not be read", i), false;
    addresses[i] = plan.segmentBus[i];
    gImage.spans[gImage.count++] = Span{segment, left < kMhiSegBytes ? left : kMhiSegBytes};
  }
  gImage.fileFrom = plan.layout.split ? 0 : 1;
  gImage.bytes = plan.bytes;
  BhieEntry *table = reinterpret_cast<BhieEntry *>(arenaAlloc(gArena, 4096, &plan.tableBus));
  if (!table) return note("firmware: the DMA window has no room for the vector table"), false;
  plan.tableEntries = bhieTable(table, 4096 / sizeof(BhieEntry), addresses, plan.layout.imageBytes, kMhiSegBytes);
  if (!plan.tableEntries) return note("firmware: the vector table does not fit"), false;
  dsb();
  note("firmware: in the window: boot loader at %#llx, %u segments, vector table at %#llx (%u entries)",
       (unsigned long long)plan.sblBus, plan.segments, (unsigned long long)plan.tableBus, plan.tableEntries);
  imageHash("in the window", true);
  return true;
}

constexpr uint32_t kMhiPhaseTimeoutMs = 20000;   // each phase of the firmware's start; our choice (ath12k mhi.c: 90 s)
int level4(const LinkState &link)
{
  if (!mapBar(link.barAddress, link.barBytes > kBar0BytesExpected ? kBar0BytesExpected : link.barBytes)) {
    note("level 4: BAR0 (%#llx + %u) could not be mapped", (unsigned long long)link.barAddress, link.barBytes);
    return -14;
  }
  note("level 4: BAR0 mapped (%#llx + %#x); MHIREGLEN %08x, BHIOFF %08x, BHIEOFF %08x, MHISTATUS %08x",
       (unsigned long long)link.barAddress, gBarBytes, barRd(nullptr, kMhiRegLen), barRd(nullptr, kMhiBhiOff),
       barRd(nullptr, kMhiBhieOff), barRd(nullptr, kMhiStatus));
  MhiBoot boot;
  if (!mhiOpen(boot, gMhiIo, gBarBytes)) {
    note("level 4: the MHI register layout is not usable (reglen %08x bhi %08x bhie %08x): %s", boot.reglen, boot.bhi, boot.bhie,
         mhiFailName(boot.error));
    safeOff(gHw);
    return -5;
  }
  gMhiRegLen = boot.reglen;
  gBoot = boot;
  gLinkState = &link;
  const uint32_t version = chipRead(kChipTcsrSocHwVersion);
  note("level 4: BHI at %#x, BHIe at %#x, EE %s, state %#x; chip TCSR version %08x (major %u)", boot.bhi, boot.bhie,
       mhiEeName(mhiEeRead(boot)), mhiStateRead(boot), version, (version >> 8) & 0xfu);
  noteIdentity("at the start", boot);
  FirmwarePlan plan;
  if (!loadFirmware(plan)) {
    safeOff(gHw);
    return -2;
  }
  MhiContexts &contexts = gContexts;
  uint64_t contextBus = 0;
  uint8_t *contextVa = arenaAlloc(gArena, kMhiContextBytes, &contextBus);
  if (!contextVa || !mhiContextsPlan(contexts, contextVa, contextBus, kMhiContextBytes)) {
    note("level 4: no room for the MHI contexts");
    safeOff(gHw);
    return -12;
  }
  // What the chip's own host does before the doorbell (WifiPbl.h): its power-on reset of the chip, the receive vector block
  // cleared, MSI enabled; the MHI context registers only once the device reports READY (the loop below).
  chipPowerOn(boot);
  noteIdentity("after the chip's reset", boot);
  rddmSetup(boot);
  if (!irqOpen(link)) {
    note("level 4: no memory for the interrupt");
    safeOff(gHw);
    return -12;
  }
  // Level 5's two channels: their rings and buffers now, out of the same window, so that nothing but doorbells and the start
  // commands is left for after mission mode (the MHI host initialises every context its configuration names before the
  // power-up; mhiContextsPlan wrote the two channels' fixed fields).
  gIpcrPlanned = ipcrPlan(gIpcr, gArena, contexts);
  note("level 4: channels %u and %u %s", kChanIpcrOut, kChanIpcrIn,
       gIpcrPlanned ? "planned before the boot (state disabled, burst mode disabled, the data event ring)"
                    : "could not be planned: the DMA window has no room (level 5 will stop)");
  dsb();
  note("level 4: contexts at %#llx (channels %u, event rings %u: control at %#llx, data at %#llx, command ring at %#llx), "
       "given to the device at READY, as the MHI host does",
       (unsigned long long)contextBus, kMhiChannels, kMhiEventRings, (unsigned long long)contexts.eventBus[0],
       (unsigned long long)contexts.eventBus[1], (unsigned long long)contexts.commandBus);
  // The image reaches the chip through the write-combined mapping only: everything written so far is pushed out before the doorbell
  // (the dsb above; barWr ends every register write with another).
  note("level 4: the image: %u bytes at bus %#llx (%s), aligned to %llu KiB; the vector table at %#llx", plan.layout.sblBytes,
       (unsigned long long)plan.sblBus, gArgs.iova ? "the 32-bit window, translated by the SMMU" : "physical, the stream bypasses",
       (unsigned long long)(arenaAlign(kMhiSblBytes) >> 10), (unsigned long long)plan.tableBus);
  dumpMhi("before the doorbell", boot);
  rasArm();
  deferStart();   // from the doorbell on, the console must not hold this thread
  uint32_t phase = mhiBegin(boot, 0, plan.sblBus, plan.layout.sblBytes, plan.tableBus,
                            plan.tableEntries * uint32_t(sizeof(BhieEntry)), uint32_t(nowMs()) | 1u);
  if (phase == kMhiSblLoading)
    note("level 4: boot begun in phase %s (EE %s); BHI status %08x before, %08x after this host cleared it (%s)",
         mhiPhaseName(phase), mhiEeName(boot.ee), boot.statusBefore, boot.statusCleared,
         boot.clearTook ? "the clear took" : "the clear did not take: that value is the register's own, not an error");
  else
    note("level 4: boot begun in phase %s (EE %s)", mhiPhaseName(phase), mhiEeName(boot.ee));
  const uint64_t started = nowMs();
  uint64_t since = started;
  uint32_t last = phase, steps = 0;
  MhiSnap seen = mhiSnap(boot);
  unsigned snapLines = 1;
  noteSnap("after the doorbell", 0, seen);
  while (phase != kMhiDone && phase != kMhiFailed) {
    if (phase == kMhiNeedContexts) {
      dsb();
      mhiContextsProgram(contexts, gMhiIo, boot.reglen);
      phase = mhiContextsDone(boot);
    } else {
      phase = mhiStep(boot);
      if (phase != kMhiNeedContexts && phase != kMhiDone && phase != kMhiFailed) mhiEventAck(contexts, gMhiIo, boot.reglen);
    }
    ++steps;
    const uint64_t now = nowMs();
    const MhiSnap snap = mhiSnap(boot);
    if (snap != seen) {
      if (snapLines < kSnapLines) noteSnap("changed", now - started, snap);
      else if (snapLines == kSnapLines) note("level 4: further register changes are not logged (%u lines)", kSnapLines);
      ++snapLines;
      seen = snap;
    }
    if (phase != last) {
      note("level 4: %s after %llu ms (EE %s, state %#x)", mhiPhaseName(phase), (unsigned long long)(now - started),
           mhiEeName(boot.ee), boot.state);
      deferPhase();
      last = phase;
      since = now;
      if (!levelLate()) continue;
    }
    if (now - since > kMhiPhaseTimeoutMs || levelLate()) {
      if (__atomic_load_n(&gStopRequested, __ATOMIC_ACQUIRE))
        note("level 4: a stop was asked for (%s) in phase %s", gStopWhy, mhiPhaseName(phase));
      else if (levelLate())
        note("level 4: the level's hard deadline (%u ms) passed in phase %s", kLevelDeadlineMs, mhiPhaseName(phase));
      phase = mhiTimedOut(boot);
      break;
    }
    IOSleep(5);
  }
  note("level 4: %s after %llu ms, %u steps, %u context writes, %u event acknowledgements; EE %s, state %#x, BHI status %08x, "
       "error code %08x (%s)",
       phase == kMhiDone ? "mission mode" : "stopped", (unsigned long long)(nowMs() - started), steps, contexts.writes,
       contexts.acks, mhiEeName(mhiEeRead(boot)), boot.state, boot.lastStatus, boot.errcode, mhiFailName(boot.error));
  if (phase != kMhiDone) {
    note("level 4: failed in phase %s: BHI error code %08x, debug %08x %08x %08x; BHI status %08x before the clear, %08x after "
         "(%s); %u register change line(s)",
         mhiPhaseName(boot.failedPhase), boot.errcode, boot.errdbg[0], boot.errdbg[1], boot.errdbg[2], boot.statusBefore,
         boot.statusCleared, boot.clearTook ? "it took" : "not taken or not reached", snapLines);
    rasReport();   // first: the counters as close to the refusal as the log allows
    noteSnap("at the end", nowMs() - started, mhiSnap(boot));
    dumpMhi("at the end", boot);
    dmaReport(link);
    irqReport("at the end");
    imageHash("after the failure", false);
    noteIdentity("at the end", boot);
    if (boot.error == kMhiErrRddm || boot.error == kMhiErrSysErr) crashReport("level 4, before mission mode");
    safeOff(gHw);
    return -1;
  }
  // Mission mode. What the MHI host does first (its mission-mode transition): the device kept awake through the wake doorbell, so
  // that it stays in M0 while the host starts the channels; this host keeps it asserted while its levels run.
  const bool rung = mhiDevWake(gMhiIo, boot.reglen, true);
  note("level 4: device wake %s", rung ? "asserted (channel 127's doorbell = 1)" : "NOT asserted: the doorbell array is outside BAR0");
  rasReport();
  irqReport("at mission mode");
  const MhiHealth health = mhiHealth(gMhiIo, boot.bhi);
  if (health.dead()) {
    crashReport("level 4, right after mission mode");
    safeOff(gHw);
    return -1;
  }
  return 0;
}

// =============================================== level 5: the IPC router's channels, QRTR, and the firmware's QMI service
// The transport (WifiChannels.h) over the contexts level 4 gave the chip, the copied router (WifiQrtr.c) on top of it, and the
// WLFW client (WifiWlfw.h) on top of that. Everything runs on this thread, woken by MHI's interrupt: no allocation after the
// window, and every wait is bounded by kWlfwTimeoutMs.
QcomQrtr gRouter;
WlfwClient gClient;
unsigned gQrtrUnrouted;
// The firmware's service as it was announced: the instance word this family uses (WifiHw.h), or, when only another instance of
// service 69 is announced, that one (logged; the chip's own host looks the service up by its instance, which this driver has from
// the documents, not from a boot).
uint32_t gWlfwInstance = kWlfwInstanceWord;
bool wlfwFind(uint32_t *node, uint32_t *port)
{
  if (!qcom_qrtr_find_service(&gRouter, kWlfwService, kWlfwInstanceWord, node, port)) {
    gWlfwInstance = kWlfwInstanceWord;
    return true;
  }
  for (uint32_t i = 0; i < gRouter.remote_count; ++i)
    if (gRouter.remote[i].service == kWlfwService) {
      gWlfwInstance = gRouter.remote[i].instance;
      if (node) *node = gRouter.remote[i].node;
      if (port) *port = gRouter.remote[i].port;
      return true;
    }
  return false;
}

// The link's send: a packet that already sits in one of our outbound buffers is submitted as it is; a control packet the router
// built on its stack (hello, resume) is copied into a free buffer first.
int qrtrSend(void *, const uint8_t *packet, uint32_t length)
{
  for (unsigned i = 0; i < kIpcrOutBuffers; ++i)
    if (gIpcr.tx[i].va == packet) return ipcrSubmitTx(gIpcr, gMhiIo, i, length) ? 0 : -1;
  const int index = ipcrClaimTx(gIpcr);
  if (index < 0 || length > gIpcr.tx[index].bytes) return -1;
  memcpy(gIpcr.tx[index].va, packet, length);
  return ipcrSubmitTx(gIpcr, gMhiIo, unsigned(index), length) ? 0 : -1;
}

// A data packet for our port: the client's next message.
void qrtrReceive(void *, QcomQrtr *, uint32_t, uint32_t, uint32_t, const uint8_t *data, uint32_t length)
{
  wlfwReceive(gClient, data, length);
}

// What the client needs: a buffer with room for the router's header in front of the message, the send, the firmware files of the
// stock partition, memory of the window, and one line per step.
uint8_t *wlfwClaim(void *, uint32_t *capacity)
{
  const int index = ipcrClaimTx(gIpcr);
  if (index < 0) return nullptr;
  *capacity = gIpcr.tx[index].bytes - QCOM_QRTR_HEADER;
  return gIpcr.tx[index].va + QCOM_QRTR_HEADER;
}
uint64_t gWlfwSentAt;   // when the request outstanding went out (its answer's line says how long it took)
int wlfwSendMessage(void *, uint8_t *buffer, uint32_t length)
{
  uint8_t *base = buffer - QCOM_QRTR_HEADER;
  uint32_t node = 0, port = 0;
  if (!wlfwFind(&node, &port)) return -1;
  gWlfwSentAt = nowMs();
  for (unsigned i = 0; i < kIpcrOutBuffers; ++i)
    if (gIpcr.tx[i].va == base)
      return qcom_qrtr_send_buffer(&gRouter, base, gIpcr.tx[i].bytes, kQrtrClientPort, node, port, length);
  return -1;
}
uint32_t wlfwFileSize(void *, const char *name)
{
  uint32_t bytes = 0;
  return sm8750_wifi_firmware_stat(name, &bytes) ? 0 : bytes;
}
int wlfwFileRead(void *, const char *name, uint64_t offset, void *to, uint32_t bytes)
{
  return sm8750_wifi_firmware_read(name, offset, to, bytes);
}
uint64_t wlfwMemory(void *, uint32_t bytes, uint8_t **va)
{
  uint64_t bus = 0;
  uint8_t *p = arenaAlloc(gArena, bytes, &bus);
  if (!p) return 0;
  if (va) *va = p;
  return bus;
}
void wlfwStepNote(void *, int step, const char *what)
{
  sm8750_wifi_stage = step;
  note("step %d: %s", step, what);
  // What each download step sends (names and sizes only: nothing of a file is ever printed).
  auto file = [&](const char *name, const char *kind) {
    const uint32_t bytes = wlfwFileSize(nullptr, name);
    if (!bytes) return note("step %d: %s: %s is missing from the board firmware", step, kind, name);
    note("step %d: %s: %s, %u bytes, %u segment(s) of at most %u, file identifier %#x", step, kind, name, bytes,
         (bytes + kWlfwMaxDataBytes - 1) / kWlfwMaxDataBytes, kWlfwMaxDataBytes, gClient.boardId);
  };
  if (step == kWlfwStepRegdb) {
    note("step %d: board identifiers: the chip's capability %s%#x, the radio's capability %s%#x; the downloads carry %#x", step,
         gClient.haveCapBoard ? "" : "gave none: ", gClient.haveCapBoard ? gClient.capBoardId : kBoardIdDefault,
         gClient.havePhyBoard ? "" : "gave none: ", gClient.havePhyBoard ? gClient.phyBoardId : kBoardIdDefault, gClient.boardId);
    file(kRegdbName, "the regulatory database (kind 4)");
  } else if (step == kWlfwStepBoard) {
    const char *why = nullptr;
    const char *name = wlfwBoardFile(gClient, &why);
    note("step %d: board file %s for board %#x: %s", step, name, gClient.boardId, why);
    file(name, "the board file (kind 1, at most 256 KiB sent)");
  } else if (step == kWlfwStepM3 || step == kWlfwStepAuxUc) {
    const char *name = step == kWlfwStepM3 ? kM3Name : kAuxUcName;
    note("step %d: %s, %u bytes, by address", step, name, wlfwFileSize(nullptr, name));
  } else if (step == kWlfwStepQdss) {
    file(kQdssName, "the trace configuration");
  }
  deferPhase();
}

// Every answer and indication of the firmware's service, with its codes (WlfwIo::event).
const char *wlfwIndicationName(uint16_t message)
{
  switch (message) {
  case kWlfwRequestMemInd: return "the firmware asks for memory";
  case kWlfwFwMemReadyInd: return "the firmware's memory is ready";
  case kWlfwFwReadyInd: return "the firmware is ready";
  default: return "one this driver does not act on";
  }
}
void wlfwEventNote(void *, const WlfwEvent &e)
{
  if (e.kind == kWlfwEventIndication) {
    note("step %d: indication %#06x: %s", e.step, e.message, wlfwIndicationName(e.message));
    return;
  }
  if (e.kind == kWlfwEventUnexpected) {
    note("step %d: unexpected message %#06x transaction %u%s%s (counted, not acted on)", e.step, e.message, e.transaction,
         e.hasResult ? ", a response or a refusal" : "", e.message == kWlfwFwReadyInd ? ": a ready indication before its time" : "");
    return;
  }
  char what[120] = "";
  if (e.segment >= 0)
    snprintf(what, sizeof what, ", %s segment %d of %u, %u bytes%s", e.file ? e.file : "?", e.segment + 1, e.segments, e.bytes,
             e.last ? ", the last" : "");
  note("step %d: answer to %#06x (transaction %u%s) after %llu ms: %s result %u error %#x%s", e.step, e.message, e.transaction,
       what, (unsigned long long)(nowMs() - gWlfwSentAt), !e.hasResult ? "no result TLV," : "", e.result, e.error,
       !e.hasResult ? "" : e.result == kQmiResultSuccess ? " (accepted)" : " (refused)");
}

// One turn: the event rings walked, every received packet given to the router, the buffers given back to the chip, and the
// chip's health read (MHISTATUS and the execution environment: two register reads). Returns how many events were seen; `stop` is
// set when the chip reported an environment this driver cannot go on from (its crash dump environment, a system error), and
// gChipDead says that it died rather than refused.
bool gChipDead;
unsigned gM0Events, gM1Answers;
unsigned pump(bool &stop)
{
  bool fatal = false;
  const unsigned seen = ipcrPoll(gIpcr, gContexts, gMhiIo, [&](uint32_t kind, uint32_t, uint32_t code, uint32_t length,
                                                               uint8_t *va) {
    switch (kind) {
    case kIpcrPacket:
      if (qcom_qrtr_receive(&gRouter, va, length)) ++gQrtrUnrouted;
      break;
    case kIpcrState:
      note("level 5: the chip reports state %#x", code);
      if (code == kStateM0) {
        // The MHI host's M0 in mission mode: every event ring, the command ring with a command waiting, every running channel
        // rung again, so that a device that came back from a low-power state sees where the host is.
        ++gM0Events;
        ipcrRingAll(gIpcr, gContexts, gMhiIo);
      } else if (code == kStateM1) {
        // The device idled although the wake doorbell is asserted: the MHI host's answer is M2, and a host that still needs the
        // device then toggles the wake doorbell, which brings it back to M0.
        ++gM1Answers;
        mhiSetState(gMhiIo, kStateM2);
        mhiDevWake(gMhiIo, gMhiRegLen, false);
        mhiDevWake(gMhiIo, gMhiRegLen, true);
      } else if (code == kStateSysErr) {
        fatal = true;
      }
      break;
    case kIpcrEe:
      note("level 5: the chip reports environment %s", mhiEeName(code));
      if (code == kEeRddm) fatal = true;
      break;
    default:
      break;
    }
  });
  // Every buffer a packet came back in goes onto channel 21's ring again (from the walk after 21's start on: before it the
  // transport posts nothing, since 21's preparation puts its ring back at the base).
  if (seen) ipcrPostRx(gIpcr, gMhiIo);
  // A flow-control answer the link refused when it was due goes out now (the firmware sends nothing more to our port without it).
  qcom_qrtr_poll(&gRouter);
  const MhiHealth h = mhiHealth(gMhiIo, gBoot.bhi);
  if (h.dead()) fatal = true;
  if (fatal) gChipDead = true;
  stop = fatal;
  return seen;
}

// Until the chip has written an event, or `until`.
void eventSleep(uint32_t seen, uint64_t until)
{
  const uint64_t now = nowMs();
  if (now < until) workSleep(seen, uint32_t(until - now), [] { return mhiEventPending(gContexts); });
}

// A channel started: its ring into its context, one command on the primary ring, then its completion event.
bool startChannel(uint32_t channel)
{
  if (!ipcrStart(gIpcr, gMhiIo, channel)) {
    note("level 5: the start command for channel %u could not be queued (%s)", channel,
         gIpcr.error ? gIpcr.error : "a command is in flight");
    return false;
  }
  // Boot 10o's first pass: channel 20's start got no completion in 2 s (once in about 20 boots; the restart's pass then started
  // it in 4 ms) and the pass was lost. The command ring's and the event rings' doorbells are rung again at 250 and 1000 ms, as
  // the MHI host does at an M0 (a doorbell the device missed while it settled into mission mode is then seen); a start that
  // still gets nothing leaves the rings' state in the log.
  using namespace ipcrdetail;
  const uint64_t began = nowMs(), deadline = began + kMhiCommandTimeoutMs;
  unsigned rerings = 0;
  while (nowMs() < deadline && !levelLate()) {
    const uint32_t seen = gWork.now();
    bool stop = false;
    pump(stop);
    if (stop) {
      note("level 5: the chip died while channel %u was being started", channel);
      return false;
    }
    if ((channel == kChanIpcrOut && gIpcr.started[0]) || (channel == kChanIpcrIn && gIpcr.started[1])) {
      if (rerings)
        note("level 5: channel %u started %llu ms after its command, %u ring(s) of the doorbells later", channel,
             (unsigned long long)(nowMs() - began), rerings);
      return true;
    }
    if (gIpcr.commandErrors) {
      note("level 5: the chip refused to start channel %u (completion code %#x)", channel, gIpcr.lastCode);
      return false;
    }
    const uint64_t at = nowMs() - began;
    if ((rerings == 0 && at >= 250) || (rerings == 1 && at >= 1000)) {
      ++rerings;
      const unsigned rung = ipcrRingAll(gIpcr, gContexts, gMhiIo);
      note("level 5: no completion yet for the start of channel %u after %llu ms: %u doorbell(s) rung again (MHI state %#x, "
           "the command ring: the chip read to %#llx, written to %#llx)",
           channel, (unsigned long long)at, rung, mhiStateRead(gBoot), (unsigned long long)get64(gIpcr.cmd.ctx + kChanRp),
           (unsigned long long)get64(gIpcr.cmd.ctx + kChanWp));
    }
    eventSleep(seen, rerings == 0 ? began + 250 : rerings == 1 ? began + 1000 : deadline);
  }
  {
    uint8_t *ev = mhiEventCtx(gContexts, 0);
    note("level 5: no completion for the start of channel %u within %u ms (MHI state %#x, EE %s; the command ring: the chip read "
         "to %#llx, written to %#llx, element %#llx waiting; the control event ring: read to %#llx, written to %#llx)",
         channel, kMhiCommandTimeoutMs, mhiStateRead(gBoot), mhiEeName(mhiEeRead(gBoot)),
         (unsigned long long)get64(gIpcr.cmd.ctx + kChanRp), (unsigned long long)get64(gIpcr.cmd.ctx + kChanWp),
         (unsigned long long)gIpcr.cmdPending, (unsigned long long)(ev ? get64(ev + 28) : 0),
         (unsigned long long)(ev ? get64(ev + 36) : 0));
  }
  return false;
}

// Where the two channels and the data event ring are, as this host and as the chip's contexts have them: the line that says
// whether the chip took what was posted (its read pointers moved), and what came back.
int ipcrElementOf(const ChanRing &r, uint64_t ptr)
{
  return ptr == r.bus + uint64_t(r.elements) * kMhiElement ? int(r.elements) : ipcrSlotOf(r, ptr);
}
void ipcrReport(const char *when)
{
  using namespace ipcrdetail;
  const ChanRing &o = gIpcr.out, &i = gIpcr.in;
  if (!o.ctx || !i.ctx) return;
  uint8_t *ev = mhiEventCtx(gContexts, kIpcrEventRing);
  const uint64_t evBase = get64(ev + 12), evRp = get64(ev + 28), acked = gContexts.acked[kIpcrEventRing];
  // Three lines: a held line has room for 300 bytes (kDeferBytes), and one line cut the 2026-11-12 boots' report in half.
  note("level 5: %s: channel 20 state %#x, the chip's read pointer at element %d, ours %u, written to %u (%u owed), %u "
       "completion(s) (last code %#x), %u doorbell(s)",
       when, ipcrChanState(o), ipcrElementOf(o, get64(o.ctx + kChanRp)), o.rp, o.wp, ipcrOutstanding(o), o.events, o.lastCode,
       o.doorbells);
  note("level 5: %s: channel 21 state %#x, the chip's read pointer at element %d, ours %u, written to %u (%u buffers posted), "
       "%u completion(s) (last code %#x, %u bytes), %u doorbell(s)",
       when, ipcrChanState(i), ipcrElementOf(i, get64(i.ctx + kChanRp)), i.rp, i.wp, ipcrRxPosted(gIpcr), i.events, i.lastCode,
       i.lastLength, i.doorbells);
  note("level 5: %s: data event ring: the chip at element %lld, this host at %lld; %u event(s) dropped, %u element(s) given "
       "back unread, %u error code(s), %u doorbell-mode event(s)",
       when, (long long)(evRp - evBase) / int(kMhiElement), (long long)(acked - evBase) / int(kMhiElement), gIpcr.dropped,
       gIpcr.skipped, gIpcr.transferErrors, gIpcr.dbModes);
}

int level5()
{
  stage(500, "level 5: the IPC router's channels, QRTR, and the WLAN firmware's QMI service");
  const uint64_t entered = nowMs();
  if (!gIpcrPlanned && !(gIpcrPlanned = ipcrPlan(gIpcr, gArena, gContexts))) {
    stage(-500, "level 5: the DMA window has no room for the channels' rings and buffers");
    safeOff(gHw);
    return -1;
  }
  if (!ipcrOpen(gIpcr, gMhiIo, gMhiRegLen)) {
    stage(-500, "level 5: the chip's doorbell arrays are not where the register space says");
    safeOff(gHw);
    return -2;
  }
  note("level 5: channels %u and %u planned (%u elements each, %u KiB of buffers), channel doorbells at %#x, event doorbells "
       "at %#x",
       kChanIpcrOut, kChanIpcrIn, kIpcrElements, (kIpcrRxBuffers + kIpcrOutBuffers) * kIpcrBufferBytes / 1024, gIpcr.chdb,
       gIpcr.erdb);
  if (!startChannel(kChanIpcrOut) || !startChannel(kChanIpcrIn)) {
    if (gChipDead) crashReport("level 5, starting the IPC router's channels");
    stage(-501, "level 5: a channel did not start");
    safeOff(gHw);
    return -3;
  }
  // The inbound channel's buffers, right after its start (the walk that saw the start's completion has normally posted them
  // already; this call posts whatever is still free).
  ipcrPostRx(gIpcr, gMhiIo);
  note("level 5: both channels run (states %#x / %#x) %llu ms after level 5 began, %u receive buffers posted (channel 21's "
       "ring written to element %u, %u doorbell(s))",
       ipcrChanState(gIpcr.out), ipcrChanState(gIpcr.in), (unsigned long long)(nowMs() - entered), ipcrRxPosted(gIpcr),
       gIpcr.in.wp, gIpcr.in.doorbells);
  if (!ipcrRxPosted(gIpcr)) {
    ipcrReport("no receive buffer on channel 21");
    stage(-501, "level 5: channel 21 runs but has no receive buffer: the chip could not answer");
    safeOff(gHw);
    return -3;
  }
  // The router. The chip's router speaks first on this link (the Linux host only ever answers a hello), and the copied router
  // answers it; ours goes out only if the chip has said nothing within kHelloWaitMs.
  qcom_qrtr_init(&gRouter, kQrtrLocalNode, qrtrSend, nullptr);
  if (qcom_qrtr_add_client(&gRouter, kQrtrClientPort, qrtrReceive, nullptr)) {
    stage(-502, "level 5: the router's client port could not be added");
    safeOff(gHw);
    return -4;
  }
  constexpr uint32_t kHelloWaitMs = 500;
  bool died = false;
  const uint64_t helloFrom = nowMs();
  while (!gRouter.hello_received && nowMs() - helloFrom < kHelloWaitMs && !levelLate()) {
    const uint32_t seen = gWork.now();
    bool stop = false;
    pump(stop);
    if (stop) {
      died = true;
      break;
    }
    if (!gRouter.hello_received) eventSleep(seen, helloFrom + kHelloWaitMs);
  }
  const bool chipFirst = gRouter.hello_received;
  if (!gRouter.hello_sent && !died) qcom_qrtr_start(&gRouter);
  note("level 5: router: %s", chipFirst ? "the chip said hello first and was answered"
                              : died   ? "the chip died before it said hello"
                                       : "no hello from the chip within 500 ms: ours went first");
  // Our hello (or our answer to the chip's) must complete on channel 20: its transfer completion names the element it took.
  uint32_t node = 0, port = 0;
  uint64_t deadline = nowMs() + kWlfwTimeoutMs, helloDone = 0;
  auto helloSeen = [&]() {
    if (!helloDone && gIpcr.txDone) helloDone = nowMs();
  };
  helloSeen();
  while (!died && nowMs() < deadline && !levelLate()) {
    const uint32_t seen = gWork.now();
    bool stop = false;
    pump(stop);
    helloSeen();
    if (stop) {
      died = true;
      break;
    }
    if (wlfwFind(&node, &port)) break;
    eventSleep(seen, deadline);
  }
  if (helloDone)
    note("level 5: router: our %s completed on channel 20 %llu ms after the router began (code %#x, %u packet(s) out, %u "
         "completed)",
         chipFirst ? "answer to the chip's hello" : "hello", (unsigned long long)(helloDone - helloFrom), gIpcr.out.lastCode,
         gIpcr.sent, gIpcr.txDone);
  else
    note("level 5: router: our %s was %s (%u packet(s) out, none completed by the chip)",
         chipFirst ? "answer to the chip's hello" : "hello", gRouter.hello_sent ? "sent and never completed" : "not sent",
         gIpcr.sent);
  if (died || !gRouter.hello_received || !wlfwFind(&node, &port)) {
    note("level 5: hello %s, %u services announced, %u packets in (%u unrouted), %u received that were not router packets (the "
         "transport delivered %u)%s",
         gRouter.hello_received ? "answered" : "unanswered", gRouter.remote_count, gRouter.rx_packets, gRouter.rx_unrouted,
         gRouter.rx_bad, gIpcr.received, levelLate() ? "; the level's hard deadline passed" : "");
    ipcrReport("waiting for the firmware's service");
    for (uint32_t r = 0; r < gRouter.remote_count && r < 8; ++r)
      note("level 5: the chip announced service %u instance %#x on node %u port %#x", gRouter.remote[r].service,
           gRouter.remote[r].instance, gRouter.remote[r].node, gRouter.remote[r].port);
    if (gChipDead) crashReport("level 5, waiting for the firmware's QMI service");
    stage(-502, "level 5: the firmware's QMI service was not announced on the router");
    safeOff(gHw);
    return -5;
  }
  note("level 5: the router is up (our node %u port %#x, the chip's node %u; the firmware's service %u instance %#x on port %u%s)",
       kQrtrLocalNode, kQrtrClientPort, gRouter.remote_node, kWlfwService, gWlfwInstance, port,
       gWlfwInstance == kWlfwInstanceWord ? "" : ": not the instance word this family was expected to announce, used anyway");
  // The service's exchange.
  WlfwIo io;
  io.ctx = nullptr;
  io.claim = wlfwClaim;
  io.send = wlfwSendMessage;
  io.file_size = wlfwFileSize;
  io.file_read = wlfwFileRead;
  io.memory = wlfwMemory;
  io.step = wlfwStepNote;
  io.event = wlfwEventNote;
  const uint64_t started = nowMs();
  if (!wlfwStart(gClient, io)) {
    note("level 5: the first request was not sent: %s", wlfwErrorName(gClient.error));
    stage(-503, "level 5: the QMI exchange did not start");
    safeOff(gHw);
    return -6;
  }
  int last = gClient.step;
  unsigned heard = 0;   // responses and indications so far: each one is progress, and the next request gets its own deadline
  deadline = nowMs() + kWlfwTimeoutMs;
  while (gClient.step != kWlfwStepDone && gClient.step != kWlfwStepStopped) {
    const uint32_t seen = gWork.now();
    bool stop = false;
    pump(stop);
    if (stop) {
      wlfwTimedOut(gClient);
      note("level 5: the chip reported a system error or its crash dump environment during %s", wlfwStepName(last));
      break;
    }
    const unsigned now = gClient.responses + gClient.indications;
    if ((gClient.step != last || now != heard) && !levelLate()) {   // a step moved or an answer came: a deadline of its own
      last = gClient.step;
      heard = now;
      deadline = nowMs() + kWlfwTimeoutMs;
      continue;
    }
    if (nowMs() > deadline || levelLate()) {
      if (levelLate()) note("level 5: the level's hard deadline (%u ms) passed during %s", kLevelDeadlineMs, wlfwStepName(last));
      wlfwTimedOut(gClient);
      break;
    }
    eventSleep(seen, deadline);
  }
  // What the firmware said, and what was sent to it.
  if (gClient.error == kWlfwErrTimeout && gClient.timedOutWaiting) {
    char what[120] = "";
    if (gClient.outSegment >= 0)
      snprintf(what, sizeof what, ", %s segment %d of %u, %u bytes%s", gClient.outFile ? gClient.outFile : "?",
               gClient.outSegment + 1, gClient.outSegments, gClient.outBytes, gClient.outLast ? ", the last" : "");
    note("level 5: unanswered: request %#06x (transaction %u%s), sent %llu ms before the stop", gClient.pendingMessage,
         gClient.pending, what, (unsigned long long)(nowMs() - gWlfwSentAt));
  }
  note("level 5: the chip: chip %#x family %#x system-on-chip %#x, board %#x, %u radio(s)%s", gClient.chipId,
       gClient.chipFamily, gClient.socId, gClient.boardId, gClient.radios, gClient.singleChipMlo ? ", single-chip multi-link" : "");
  note("level 5: board identifiers: the chip's capability %s%#x, the radio's capability %s%#x (only noted); board file %s",
       gClient.haveCapBoard ? "" : "gave none, so ", gClient.haveCapBoard ? gClient.capBoardId : kBoardIdDefault,
       gClient.havePhyBoard ? "" : "gave none: ", gClient.havePhyBoard ? gClient.phyBoardId : kBoardIdDefault,
       wlfwBoardFile(gClient, nullptr));
  note("level 5: the firmware: version %#x built %s, capabilities %#llx, status %#llx, %u MAC(s), %u mV", gClient.fwVersion,
       gClient.buildTimestamp[0] ? gClient.buildTimestamp : "?", (unsigned long long)gClient.fwCaps,
       (unsigned long long)gClient.fwStatus, gClient.macs, gClient.voltageMv);
  note("level 5: memory: %u request(s), %u region(s) of %u KiB asked for, %u KiB given", gClient.memRequests,
       gClient.regionCount, gClient.regionBytes / 1024, gClient.regionGiven / 1024);
  for (uint32_t i = 0; i < gClient.regionCount && i < 8; ++i)
    note("level 5: region %u: %u KiB of %s at %#llx", i, gClient.regions[i].size / 1024,
         wlfwMemTypeName(gClient.regions[i].type), (unsigned long long)gClient.regions[i].address);
  note("level 5: %u requests, %u responses, %u indications, %u download segments, %u unexpected messages",
       gClient.requests, gClient.responses, gClient.indications, gClient.segments, gClient.unexpected);
  note("level 5: the transport: %u packets out, %u in, %u completions, %u commands, %u events dropped, %u refused claims; "
       "the router: %u packets in, %u data, %u unrouted, %u refused sends",
       gIpcr.sent, gIpcr.received, gIpcr.txDone, gIpcr.commands, gIpcr.dropped, gIpcr.refused, gRouter.rx_packets,
       gRouter.rx_data, gRouter.rx_unrouted, gRouter.tx_refused);
  // The firmware's router asks for a RESUME_TX on its fifth packet to our port and sends nothing more from its tenth without
  // one: every request answered, none owed, is the healthy reading.
  note("level 5: flow control: %u data packet(s) asked for an answer, %u RESUME_TX sent (from our port %#x to the sender, naming "
       "node %u port %#x), %s",
       gRouter.rx_confirms, gRouter.resumes_sent, kQrtrClientPort, kQrtrLocalNode, kQrtrClientPort,
       gRouter.resume_owed ? "one still owed (the link refused it)" : "none owed");
  const bool done = gClient.step == kWlfwStepDone;
  note("level 5: %s after %llu ms (step %d: %s%s%s)", done ? "the firmware is ready" : "stopped",
       (unsigned long long)(nowMs() - started), done ? gClient.step : gClient.failedStep,
       wlfwStepName(done ? gClient.step : gClient.failedStep), done ? "" : ", ", done ? "" : wlfwErrorName(gClient.error));
  note("level 5: MHI after mission mode: %u M0 event(s) answered by ringing every doorbell, %u M1 answered with M2", gM0Events,
       gM1Answers);
  ipcrReport(done ? "at the firmware's ready" : "where it stopped");
  if (!done) {
    if (gChipDead) {
      crashReport("level 5, during the QMI exchange");
    } else {   // the chip lives: whether its DMA left the window or a request was refused on the link is in these
      rasReport();
      if (gLinkState) dmaReport(*gLinkState);
      irqReport("where level 5 stopped");
    }
    safeOff(gHw);
    return -7;
  }
  return 0;
}

// ============================================== level 6: the copy engine, the host transport and the firmware's messages
// The rings come out of the same window as levels 4 and 5 (the firmware's regions are already in it), the pipes are the ones
// level 5 described to the firmware, and everything runs on this one thread, woken by the copy engine's interrupt: no allocation
// after the window. Every wait is bounded (LinkOptions).
// The ladder's passes: the current one, and the restarts so far.
struct PassEnd {
  uint32_t pass = 0;
  int level = 0;              // the level the pass reached
  bool failed = false;        // that level failed
  bool opened = false;        // the port opened on this pass (Wi-Fi was back)
  uint64_t level7At = 0;      // when level 7 began on this pass (the profile's wait is counted from here)
  uint64_t profileAt = 0;     // when the join profile was handed to this pass's first join
};
PassEnd gPass;
Ce gCe;
HttRx gHtt;                         // the receive rings and their buffers, out of the same window
bool gHttPlanned;
Dp gDp;                             // level 8: the data path's rings (WifiDp.h), out of the same window
bool gDpPlanned;
Link gLink;
volatile bool gLinkRunning;         // the ladder's thread is inside level 6 or 7: the power hook asks it to stop instead of racing
volatile uint32_t gRadioUsable;     // 1 from a pass's level 6 hand-off to level 7 until chip-down or level 7's end (DRIVER_AVAILABLE)
volatile uint32_t gStopRequested;   // set by the power hook, read by the ladder each turn
const char *volatile gStopWhy = "a stop";   // what asked (stopRadio's caller: "suspend", "shutdown")

void linkNote(void *, int step, const char *what)
{
  sm8750_wifi_stage = step;
  note("step %d: %s", step, what);
  deferPhase();
}

// Every list published (sm8750_wifi_scan_done): the front end tells airportd its scan cache changed when this moves.
uint32_t gScanPublished;

// The scan's result in the registry: one entry per network, and a line for the log. The addresses are published whole (the
// macOS side needs them to join later) and masked in the log.
void publishScan(IOService *owner, const ScanList &list)
{
  OSArray *array = OSArray::withCapacity(list.count ? list.count : 1);
  if (!array) return;
  for (uint32_t i = 0; i < list.count; ++i) {
    const ScanEntry &entry = list.entries[i];
    OSDictionary *one = OSDictionary::withCapacity(8);
    if (!one) break;
    char bssid[24] = {};
    scanFormatBssid(entry, true, bssid, sizeof bssid);
    OSString *ssid = OSString::withCString(entry.ssidLength ? entry.ssid : "");
    OSString *address = OSString::withCString(bssid);
    OSNumber *channel = OSNumber::withNumber(uint64_t(entry.channel), 32);
    OSNumber *freq = OSNumber::withNumber(uint64_t(entry.freq), 32);
    OSNumber *rssi = OSNumber::withNumber(uint64_t(uint32_t(entry.rssi)), 32);
    OSNumber *beacons = OSNumber::withNumber(uint64_t(entry.beacons), 32);
    OSNumber *probes = OSNumber::withNumber(uint64_t(entry.probes), 32);
    if (ssid) one->setObject("ssid", ssid);
    if (address) one->setObject("bssid", address);
    if (channel) one->setObject("channel", channel);
    if (freq) one->setObject("freq", freq);
    if (rssi) one->setObject("rssi", rssi);
    if (beacons) one->setObject("beacons", beacons);
    if (probes) one->setObject("probes", probes);
    one->setObject("hidden", entry.hidden ? kOSBooleanTrue : kOSBooleanFalse);
    // For the apple80211 scan results (Sm8750Wifi80211.h): the name's own bytes, the
    // capability field, the beacon interval, the rates and the RSN element as the frame carried them.
    OSData *ssidRaw = OSData::withBytes(entry.ssidRaw, entry.ssidLength <= kSsidMax ? entry.ssidLength : kSsidMax);
    OSNumber *capability = OSNumber::withNumber(uint64_t(entry.capability), 32);
    OSNumber *interval = OSNumber::withNumber(uint64_t(entry.beaconInterval), 32);
    OSData *rates = entry.rateCount ? OSData::withBytes(entry.rates, entry.rateCount <= sizeof entry.rates ? entry.rateCount
                                                                                                         : sizeof entry.rates)
                                    : nullptr;
    OSData *rsn = entry.rsnElementLength ? OSData::withBytes(entry.rsnElement, entry.rsnElementLength) : nullptr;
    OSData *rsnxe = (entry.rsnxeLength && !entry.rsnxeMalformed) ? OSData::withBytes(entry.rsnxe, entry.rsnxeLength) : nullptr;
    if (ssidRaw) one->setObject("ssid-raw", ssidRaw);
    if (capability) one->setObject("capability", capability);
    if (interval) one->setObject("beacon-interval", interval);
    if (rates) one->setObject("rates", rates);
    if (rsn) one->setObject("rsn", rsn);
    if (rsnxe) one->setObject("rsnxe", rsnxe);
    OSSafeReleaseNULL(ssidRaw);
    OSSafeReleaseNULL(capability);
    OSSafeReleaseNULL(interval);
    OSSafeReleaseNULL(rates);
    OSSafeReleaseNULL(rsn);
    OSSafeReleaseNULL(rsnxe);
    OSSafeReleaseNULL(ssid);
    OSSafeReleaseNULL(address);
    OSSafeReleaseNULL(channel);
    OSSafeReleaseNULL(freq);
    OSSafeReleaseNULL(rssi);
    OSSafeReleaseNULL(beacons);
    OSSafeReleaseNULL(probes);
    array->setObject(one);
    one->release();
  }
  owner->setProperty("sm8750-wifi-scan", array);
  array->release();
  __atomic_add_fetch(&gScanPublished, 1u, __ATOMIC_RELEASE);
  char line[200];
  snprintf(line, sizeof line, "%u network(s), %u frame(s) (%u beacon, %u probe), %u ignored, %u dropped", list.count,
           list.frames, list.beacons, list.probes, list.ignored, list.dropped);
  owner->setProperty("sm8750-wifi-scan-summary", line);
  // One line per network for the boot's first two lists; after that the summary only: a list of up to kScanEntriesMax networks
  // every background scan would otherwise be that many console lines on this thread.
  static uint32_t detailed;
  if (detailed >= 2) return;
  ++detailed;
  for (uint32_t i = 0; i < list.count; ++i) {
    const ScanEntry &entry = list.entries[i];
    char bssid[24] = {};
    scanFormatBssid(entry, false, bssid, sizeof bssid);
    char heard[40] = {};
    if (entry.offChannel) snprintf(heard, sizeof heard, ", heard at %u MHz", entry.heardFreq);
    note("level 6: network %u: a name of %u byte(s)%s, bssid %s channel %u (%u MHz%s) signal %d dBm, %u beacon(s) %u probe(s)", i,
         unsigned(entry.ssidLength), entry.hidden ? " (it does not say its name)" : "", bssid, entry.channel, entry.freq, heard, int(entry.rssi),
         entry.beacons, entry.probes);
  }
}

// Level 8's rings out of the window and programmed block by block, each block's line printed at once (and a short wait) before
// its first access: a block that takes the system down is the last line in the console and in the kernel log.
void level8Program()
{
  constexpr unsigned kBlockTraceMs = 5;   // our choice, for the console to print the line
  const uint32_t before = gArena.used;
  gDpPlanned = dpPlan(gDp, gArena, &gHtt);
  gSyncNotes = 1;
  note("level 8: the data path's rings %s (%u bytes of the window; %u of %u used)",
       gDpPlanned ? "planned" : "NOT planned: the window has no room for them", gArena.used - before, gArena.used, gArena.bytes);
  if (gDpPlanned) {
    dpProgramBlocks(gDp, gChipIo, gMsiAddress, [](uint32_t block) {
      const DpBlockRange g = dpBlockRange(gDp, block);
      if (g.r2)
        note("level 8: block %u: %s: registers %#x-%#x and %#x-%#x", block, dpBlockName(block), g.first, g.last, g.r2,
             g.r2 + 4);
      else
        note("level 8: block %u: %s: registers %#x-%#x", block, dpBlockName(block), g.first, g.last);
      IOSleep(kBlockTraceMs);
    });
    note("level 8: %u register writes; the reads of block 0: REO1_GEN_ENABLE %#x, the idle link ring's misc %#x", gDp.writes,
         gDp.probeGen, gDp.probeIdleMisc);
  }
  gSyncNotes = 0;
}

// One step of a machine that moves over the copy engine alone.
void linkSleep(uint32_t seen)
{
  workSleep(seen, kStepMs, [] { return cePending(gCe); });
}

// The teardown: the scan stopped and the virtual device deleted, waited for (bounded), then the rings disabled.
bool gLinkTornDown;   // linkTeardown ran since level 6's linkBegin (stopRadio's does not run it twice)
void linkTeardown()
{
  if (gLinkTornDown) return;
  gLinkTornDown = true;
  const uint64_t deadline = nowMs() + 1000;
  bool idle = false;
  while (!idle && nowMs() < deadline) {
    const uint32_t seen = gWork.now();
    idle = linkStopRequest(gLink, nowMs());
    if (!idle) linkSleep(seen);
  }
  linkDisable(gLink);
  note("level 6: the teardown: the scan %s, the virtual device %s, the rings disabled%s",
       !gLink.scanStarted ? "was not running" : gLink.scanTimedOut ? "was stopped by this driver" : "ended by itself",
       gLink.deleted ? "deleted" : "was not created",
       idle ? "" : " (the chip had not taken everything: the rings were disabled anyway)");
}

// ---- the country ----
// The front end's view of it: the country of the domain the firmware last set (15:0, two characters) and a generation (31:16)
// that moves with every change of it. Only the radio's thread writes it; Sm8750Wifi80211 reads it (sm8750_wifi_country).
volatile uint32_t gCountryNow;
uint32_t gRegPublished;   // the accepted regulatory events (Link::regAccepted) the published domain covers
IOLock *gProfileLock;
struct sm8750_wifi_reg_channels gRegChannels;   // guarded by gProfileLock; updated before gCountryNow
// A change of the front end's (SET 51): its serial (31:16) and country (15:0), posted by sm8750_wifi_set_country; the answer: the
// serial (31:16) and the result (15:0, 0 or an errno). The radio's thread takes a request (gCountryTaken) and runs it on the
// link (gCountryServing, 0 when none).
volatile uint32_t gCountryAsk, gCountryAnswer;
uint32_t gCountryTaken, gCountryServing;
constexpr uint32_t kCountryAskWaitMs = kCountryWaitMsDefault + 2000;   // the link's own wait, and the turns around it

void countryAnswer(uint32_t serial, int error)
{
  __atomic_store_n(&gCountryAnswer, (serial & 0xffffu) << 16 | (uint32_t(error) & 0xffffu), __ATOMIC_RELEASE);
}

// The domain the firmware set (Link::reg) logged and published: the registry property, the front end's word.
void publishRegDomain(IOService *owner, unsigned level)
{
  const RegDomain &reg = gLink.reg;
  gRegPublished = gLink.regAccepted;
  note("level %u: the regulatory domain: country \"%s\" (%#x), country number %u, domain %#x, radar region %u, status %u, "
       "radio %u of %u, bandwidths 2.4 GHz %u-%u MHz 5 GHz %u-%u MHz, %u rule(s) (%u of the 2.4 GHz band, %u of the 5 GHz band; "
       "%u read, %u not read)%s",
       level, reg.alpha2, reg.country, reg.countryId, reg.domainCode, reg.dfsRegion, reg.status, reg.pdevId, reg.numPhy,
       reg.minBw24, reg.maxBw24, reg.minBw5, reg.maxBw5, reg.rules24 + reg.rules5, reg.rules24, reg.rules5, reg.ruleCount,
       reg.rulesDropped, reg.extended ? " (the extended event)" : "");
  for (uint32_t i = 0; i < reg.ruleCount && i < 8; ++i)
    note("level %u: regulatory rule %u: %u-%u MHz, up to %u MHz wide, %d dBm, flags %#x%s%s%s", level, i, reg.rule[i].startKhz,
         reg.rule[i].endKhz, reg.rule[i].maxBwMhz, int(reg.rule[i].powerDbm), reg.rule[i].flags,
         (reg.rule[i].flags & kRegRuleFlagDisabled) ? " disabled" : "", (reg.rule[i].flags & kRegRuleFlagNoIr) ? " passive" : "",
         (reg.rule[i].flags & kRegRuleFlagRadar) ? " radar" : "");
  owner->setProperty("sm8750-wifi-regulatory-country", reg.alpha2);
  // Publish regulatory channels under gProfileLock before updating gCountryNow so readers observing the new country
  // generation already see the matching channel table.
  struct sm8750_wifi_reg_channels snapshot = {};
  regBuildChannels(reg, snapshot);
  if (gProfileLock) {
    IOLockLock(gProfileLock);
    snapshot.generation = gRegChannels.generation + 1;
    gRegChannels = snapshot;
    IOLockUnlock(gProfileLock);
  }
  const uint32_t chars = uint32_t(uint8_t(reg.alpha2[0])) << 8 | uint8_t(reg.alpha2[1]);
  const uint32_t was = __atomic_load_n(&gCountryNow, __ATOMIC_ACQUIRE);
  if ((was & 0xffffu) != chars) __atomic_store_n(&gCountryNow, ((((was >> 16) + 1) & 0xffffu) << 16) | chars, __ATOMIC_RELEASE);
}

// The tablet's Wi-Fi address (WifiWmi.h boardMacFrom over /chosen/mac-address-wifi0): en0's, which Sm8750Wifi::start gives its
// function as local-mac-address, and the station's, which level 6 gives the virtual device.
BoardMac boardMac(uint8_t *mac)
{
  IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  OSData *d = chosen ? OSDynamicCast(OSData, chosen->getProperty("mac-address-wifi0")) : nullptr;
  const auto *bytes = d ? static_cast<const uint8_t *>(d->getBytesNoCopy()) : nullptr;
  const BoardMac board = boardMacFrom(bytes, d ? d->getLength() : 0, mac);
  OSSafeReleaseNULL(chosen);
  return board;
}

// The level as a whole: twelve message steps, the regulatory wait, two scans, the data interface's version and rings, and two
// waits for the radio's statistics (LinkOptions).
constexpr uint32_t kLevel6Ms = kWmiTimeoutMs * 12 + 2000 + kScanWaitMsDefault * 2 + 4000 + 2000;
int level6(IOService *owner)
{
  stage(600, "level 6: the copy engine, the host transport and the firmware's messages");
  if (!cePlan(gCe, gArena, kCePipeMaskWithHtt)) {
    stage(-600, "level 6: the DMA window has no room for the copy engine's rings and buffers");
    safeOff(gHw);
    return -1;
  }
  // The receive rings and their buffers are filled before anything is announced; a window without room only leaves them out.
  gHttPlanned = httPlan(gHtt, gArena);
  if (gHttPlanned) httFill(gHtt);
  note("level 6: the receive rings: %s (a refill ring of %u buffers of %u bytes for the firmware, %u radio buffer rings of "
       "%u, an error ring of %u, %u status rings of %u buffers; the buffers return to software ring 1)",
       gHttPlanned ? "planned and filled, announced after the first scan" : "not planned: the window has no room for them",
       kRxRefillEntries - 1, kRxBufferBytes, kRxRadios, kRxMacBufEntries, kRxErrDstEntries, kRxRadios, kRxMonStatusEntries - 1);
  // The data path's rings too, so that a buffer released during the scan finds its ring.
  gDpPlanned = false;
  if (gHttPlanned) level8Program();
  ceProgram(gCe, gChipIo, gMsiAddress);
  unsigned posted = 0;
  for (unsigned i = 0; i < kCeHostPipeCount; ++i) posted += cePostRx(gCe, gChipIo, i);
  note("level 6: %u pipes: %u, %u, %u and %u; %u receive buffers posted, %u register writes", kCeHostPipeCount,
       kCeHostPipes[0].pipe, kCeHostPipes[1].pipe, kCeHostPipes[2].pipe, kCeHostPipes[3].pipe, posted, gCe.writes);
  LinkOptions options;
  options.htt = gHttPlanned ? &gHtt : nullptr;
  // The station takes en0's address (Sm8750WifiEthernet's), the tablet's Wi-Fi address.
  const BoardMac board = boardMac(options.ownMac);
  options.ownMacSet = true;
  options.ownMacFrom = board == BoardMac::own           ? "/chosen/mac-address-wifi0 (en0's)"
                       : board == BoardMac::placeholder ? "/chosen/mac-address-wifi0 (en0's; the build's placeholder, no tablet's own)"
                                                        : "the build's placeholder (en0's; no usable /chosen/mac-address-wifi0)";
  // The radio's country before its channel list (none: the firmware's own domain stays)
  for (unsigned i = 0; i < 3; ++i) options.country[i] = gCountryWanted[i];
  if (!countryValid(options.country))
    note("level 6: the country: no sm8750-wifi-country: the firmware's own regulatory domain stays");
  gLink.note = linkNote;
  gLink.noteCtx = nullptr;
  const uint64_t started = nowMs();
  linkBegin(gLink, gCe, gChipIo, options, started);
  gLinkTornDown = false;
  gLinkRunning = true;
  const uint64_t overall = started + kLevel6Ms + options.countryWaitMs;
  int step = gLink.step;
  while (step != kLinkDone && step != kLinkStopped && step != kLinkHandOff) {
    if (__atomic_load_n(&gStopRequested, __ATOMIC_ACQUIRE)) {
      note("level 6: a suspend asked the radio to stop during %s", linkStepName(step));
      break;
    }
    const uint32_t seen = gWork.now();
    step = linkRun(gLink, nowMs());
    // Released buffers are given back from here on; frames are counted and dropped (nothing is associated yet).
    if (gDpPlanned && gDp.programmed) dpPoll(gDp, gChipIo, [](uint32_t, const uint8_t *, uint32_t, uint32_t) {});
    if (mhiHealth(gMhiIo, gBoot.bhi).dead()) {   // MHI still carries the firmware's health while the copy engine runs
      note("level 6: the chip reported a system error or its crash dump environment during %s", linkStepName(step));
      gChipDead = true;
      break;
    }
    if (nowMs() > overall || levelLate()) {
      note("level 6: the ladder as a whole ran out of time during %s", linkStepName(step));
      break;
    }
    if (step != kLinkDone && step != kLinkStopped) linkSleep(seen);
  }
  if (gDpPlanned && gDp.programmed)
    note("level 8 during level 6: received %u entries, released %u (%u posted again, %u not ours), exceptions %u; the "
         "release ring %u/%u (hardware/ours)",
         gDp.st.rxEntries, gDp.st.relEntries, gDp.st.relRecycled, gDp.st.relOther, gDp.st.excEntries,
         gDp.rel3.theirs ? (*gDp.rel3.theirs % (gDp.rel3.entries * gDp.rel3.words)) / gDp.rel3.words : 0u, gDp.rel3.ours);
  // What the firmware said, and what the scan found.
  note("level 6: the transport: %u credits of %u bytes, %u endpoints, version %#x; our endpoint %d (pipes %u out, %u in), "
       "%u credit reports (%u credits), %u control messages",
       gLink.htc.credits, gLink.htc.creditSize, gLink.htc.endpoints, gLink.htc.version, gLink.endpoint,
       gLink.endpoint > 0 ? gLink.htc.ep[gLink.endpoint].ulPipe : 0u,
       gLink.endpoint > 0 ? gLink.htc.ep[gLink.endpoint].dlPipe : 0u, gLink.htc.creditReports, gLink.htc.creditsGiven,
       gLink.controlMessages);
  note("level 6: the chip: %u radio chain(s), board %#x, high-throughput %#x very-high-throughput %#x (5G ext %#x), system %#x, "
       "%u scan channel(s), %u radio(s), chain mask %#x, %u memory request(s)",
       gLink.caps.rfChains, gLink.caps.boardId, gLink.caps.htCaps, gLink.caps.vhtCaps, gLink.caps.heRadio.vht5,
       gLink.caps.sysCaps, gLink.caps.scanChannels, gLink.caps.supportedMacs, gLink.caps.chainMask, gLink.caps.memRequests);
  if (gLink.ready.seen) {
    char mac[24] = {};
    ScanEntry asAddress;
    bool zero = true;
    for (unsigned i = 0; i < 6; ++i) {
      asAddress.bssid[i] = gLink.ready.mac[i];
      zero = zero && gLink.ready.mac[i] == 0;
    }
    scanFormatBssid(asAddress, false, mac, sizeof mac);
    note("level 6: the address behind the ready event: %s", gLink.ready.extraMacs
             ? (gLink.ready.extraMacSeen ? "usable (it is what the virtual device takes when the firmware's own is zeros)"
                                         : "announced but not usable (zeros or a group address)")
             : "none announced");
    note("level 6: the firmware is ready: status %#x, %u peer(s), %u extra address(es); the chip's own address %s%s",
         gLink.ready.status, gLink.ready.totalPeers, gLink.ready.extraMacs, zero ? "is all zeros" : mac,
         zero ? " (this chip's firmware reports none: the unit's own is in the persist partition)" : "");
  }
  // en1 must carry the virtual device's own address (the station's frames carry it; a level 8 frame from en1 with another
  // source address would be the firmware's to drop): the address the device was created with is what Sm8750WifiEthernet
  // takes. It is never logged whole.
  if (wmiMacUsable(gLink.vdevMac)) {
    OSData *bytes = OSData::withBytes(gLink.vdevMac, sizeof gLink.vdevMac);
    if (bytes) {
      owner->setProperty("sm8750-wifi-mac", bytes);
      bytes->release();
    }
  }
  // The radio's set-up: what went out before the virtual device, and what the firmware's own
  // regulatory event said. The device's address is never printed, only where it came from.
  note("level 6: the radio's set-up: hardware mode %s%s, %u of %u parameter(s), the channel list %s; the virtual device's "
       "address comes from %s; the last command went out at step %d",
       gLink.hwModeSent ? "sent" : "not sent",
       gLink.hwModeSent ? (gLink.hwModeAnswered ? gLink.hwModeStatus ? " (refused)" : " (accepted)" : " (not answered)") : "",
       gLink.paramsSent, kPdevParamCount,
       gLink.chanListSent ? (gLink.chanListFromEvent ? "sent from the firmware's regulatory event" : "sent from this driver's "
                                                                                                     "own list")
                          : "not sent",
       gLink.vdevMacFrom, gLink.lastCommandStep);
  if (gLink.chanListSent)
    note("level 6: the channel list: %u channel(s) (%u passive, %u radar), %u left out of the 2.4 GHz band and %u of the "
         "5 GHz band",
         gLink.chanList.count, gLink.chanList.passive, gLink.chanList.radar, gLink.chanList.left24, gLink.chanList.left5);
  if (gLink.reg.seen)
    publishRegDomain(owner, 6);
  else
    note("level 6: the regulatory domain: the firmware sent no regulatory event (the channel list is this driver's "
         "own)");
  if (countryValid(gLink.countryAsked)) {
    const uint64_t took =
        gLink.countrySentAt && gLink.countryDoneAt > gLink.countrySentAt ? gLink.countryDoneAt - gLink.countrySentAt : 0;
    const bool kept = gLink.countryResult == kCountryRefused || gLink.countryResult == kCountryTimeout;
    note("level 6: the country: %s asked (sm8750-wifi-country): %s%s (%llu ms, status %u; %u regulatory event(s), %u refusing); "
         "the radio's domain is %s",
         gLink.countryAsked, linkCountryResultName(gLink.countryResult), kept ? ": the firmware keeps its domain" : "",
         (unsigned long long)took, gLink.countryStatus, gLink.regEvents, gLink.regRefused,
         gLink.reg.seen ? gLink.reg.alpha2 : "none");
  }
  if (gLink.unknownEvents) {
    char ids[120] = {};
    uint32_t at = 0;
    for (uint32_t i = 0; i < gLink.unknownEvents && i < 8 && at + 12 < sizeof ids; ++i)
      at += uint32_t(snprintf(ids + at, sizeof ids - at, "%s%#x", i ? ", " : "", gLink.unknownEvent[i]));
    note("level 6: %u event(s) this level knows nothing about: %s", gLink.unknownEvents, ids);
  }
  // What each scan round saw (the first without the receive buffers, the second with them), the radio's own counters,
  // the data interface and the rings, and every event identifier with its count.
  note("level 6: the data interface: %s, version %s%u.%u, %u message(s) out, %u in (types %#x %#x %#x %#x), %u peer map(s); "
       "rings announced %u of %u; refill: %u buffer(s) given, the firmware's tail at %u; status buffers given back %u; error "
       "entries %u; radio buffer rings filled to %u and %u",
       gLink.httRefused ? "refused" : gLink.httEndpoint > 0 ? "connected" : "not connected",
       gHtt.versionSeen ? "" : "not answered, ", gHtt.versionMajor, gHtt.versionMinor, gLink.httMessages, gHtt.t2hMessages,
       gHtt.t2hTypes[0], gHtt.t2hTypes[1], gHtt.t2hTypes[2], gHtt.t2hTypes[3], gHtt.peerMaps, gHtt.announced, kHttRings,
       gHtt.refillPosted, gHtt.refillTaken, gHtt.statusRecycled, gHtt.errorsSeen, gHtt.macBufFilled[0], gHtt.macBufFilled[1]);
  for (uint32_t r = 0; r < 2; ++r) {
    const ScanRound &round = gLink.rounds[r];
    if (!round.ran) continue;
    note("level 6: scan round %u (%s): %s, %u scan event(s), %u channel visit(s), %u management frame(s), %u network(s) new "
         "in this round",
         r + 1, r ? "with the receive buffers" : "before the receive buffers",
         round.completed ? wmiScanReasonName(round.reason) : round.started ? "it did not report an end" : "it did not start",
         round.scanEvents, round.channels, round.mgmtFrames, round.networks);
    // The channel visits: frequency, noise floor, and the busy and receiving shares of the visit's cycles (a radio that hears
    // the air has busy and receiving cycles even when it keeps no frame).
    for (uint32_t i = 0; i < round.visits; i += 6) {
      char line[260] = {};
      uint32_t at = 0;
      for (uint32_t k = i; k < round.visits && k < i + 6 && at + 40 < sizeof line; ++k) {
        const ChanVisit &v = round.visit[k];
        const uint32_t busy = v.cycles ? uint32_t(uint64_t(v.busy) * 100 / v.cycles) : 0;
        const uint32_t rx = v.cycles ? uint32_t(uint64_t(v.rxFrames) * 100 / v.cycles) : 0;
        at += uint32_t(snprintf(line + at, sizeof line - at, "%s%u: nf %d busy %u%% rx %u%%", k > i ? "; " : "", v.freq,
                                int(v.noiseFloor), busy, rx));
      }
      note("level 6: round %u visits: %s", r + 1, line);
    }
    if (round.stats.seen)
      note("level 6: round %u radio: nf %d, cycles %u (busy %u, receiving %u, transmitting %u), PHY errors %u; received: "
           "statuses %u, MPDUs to the host %u and to the firmware %u (MSDUs %u and %u), MPDU errors %u, PHY errors %u (%u "
           "dropped)",
           r + 1, int(round.stats.noiseFloor), round.stats.cycles, round.stats.busyCycles, round.stats.rxCycles,
           round.stats.txCycles, round.stats.phyErrCount, round.stats.statusRcvd, round.stats.httMpdus, round.stats.locMpdus,
           round.stats.httMsdus, round.stats.locMsdus, round.stats.mpduErrs, round.stats.phyErrs, round.stats.phyErrDrop);
    else
      note("level 6: round %u radio: the statistics were not answered", r + 1);
  }
  for (uint32_t i = 0; i < gLink.eventKinds; i += 8) {
    char line[200] = {};
    uint32_t at = 0;
    for (uint32_t k = i; k < gLink.eventKinds && k < i + 8 && at + 20 < sizeof line; ++k)
      at += uint32_t(snprintf(line + at, sizeof line - at, "%s%#x x%u", k > i ? ", " : "", gLink.eventCount[k].id,
                              gLink.eventCount[k].count));
    note("level 6: events by identifier: %s%s", line, gLink.eventKindsDropped && i + 8 >= gLink.eventKinds ? " (and more)" : "");
  }
  note("level 6: the scan: %u channel(s) asked for, started %u, %u scan event(s), %u channel visit(s), %s%s",
       gLink.request.channelCount, gLink.scanStarted ? 1u : 0u, gLink.scanEventsSeen, gLink.scanChannels,
       gLink.scanCompleted ? wmiScanReasonName(gLink.scanReason) : "it did not report an end",
       gLink.scanTimedOut ? " (after this driver stopped waiting for it)" : "");
  publishScan(owner, gLink.scan);
  note("WMI MAC config: advertised=%u submitted=%u scan=%#x default-fw=%#x",
       gLink.macConfigSeen, gLink.macConfigSent, gLink.concurrentScanConfig, gLink.firmwareModeConfig);
  note("level 6: %u commands, %u events (%u extended capability), %u management frames (%u refused by the firmware's own "
       "checks, %u unreadable), %u unexpected messages, %u messages dropped, %u credit waits; the copy engine: %u out "
       "(%u bytes), %u in (%u bytes), %u completions, %u refused claims, %u dropped",
       gLink.commands, gLink.events, gLink.extEvents, gLink.mgmtFrames, gLink.scan.badFrames, gLink.scan.ignored,
       gLink.unexpected, gLink.badMessages, gLink.creditWaits, gCe.sent, gCe.bytesOut, gCe.received, gCe.bytesIn,
       gCe.completions, gCe.refused, gCe.dropped);
  const bool handOff = gLink.step == kLinkHandOff;
  const bool done = gLink.step == kLinkDone || handOff;
  note("level 6: %s after %llu ms (step %d: %s%s%s)", done ? "the scan is done" : "stopped",
       (unsigned long long)(nowMs() - started), done ? gLink.step : gLink.failedStep,
       linkStepName(done ? gLink.step : gLink.failedStep), done ? "" : ", ", done ? "" : linkErrorName(gLink.error));
  // Level 7 keeps the device and the rings: its own teardown comes after the join (level7()).
  if (!handOff) {
    linkTeardown();
    gLinkRunning = false;
  }
  char state[200];
  snprintf(state, sizeof state, "step %d %s%s%s; %u network(s), endpoint %d, %u credits", done ? gLink.step : gLink.failedStep,
           linkStepName(done ? gLink.step : gLink.failedStep), done ? "" : ": ", done ? "" : linkErrorName(gLink.error),
           gLink.scan.count, gLink.endpoint, gLink.htc.credits);
  owner->setProperty("sm8750-wifi-level6", state);
  if (!done) {
    if (gChipDead) crashReport("level 6");
    safeOff(gHw);
    return -2;
  }
  return 0;
}

// The power contract (Sm8750PowerContract.h): on a suspend the radio stops. The ladder's own thread owns the
// hardware, so the hook asks it to stop and waits for it (bounded); then the scan and the virtual device are gone, the rings
// are disabled, and WLAN_EN goes low with PERST# asserted. Nothing is brought back on the wake.
PowerState gPower;                   // the rails and pins as level 2 left them
volatile uint32_t gSleeps, gWakes;   // system sleeps and wakes seen with the radio kept on
bool gRadioStopped;
bool gStopLeftToLadder;   // stopRadio found the ladder's thread still at work and left the power-down to it
// While kCycle stays set (wifiOffPins() not read back off yet), the radio-off is retried at the old loop's pace.
constexpr uint32_t kOffPinRetryMs = 20;

void profileClear();

void stopRadio(const char *why)
{
  if (__atomic_load_n(&gRadioStopped, __ATOMIC_ACQUIRE) || !gArgs.level) return;
  __atomic_store_n(&gRadioStopped, true, __ATOMIC_RELEASE);
  profileClear();   // the join profile does not outlive the radio
  gStopWhy = why;
  __atomic_store_n(&gStopRequested, 1u, __ATOMIC_RELEASE);
  workKick();
  const uint64_t deadline = nowMs() + 2500;   // level 7's fast teardown (each answer 300 ms) fits in it
  while (gLinkRunning && nowMs() < deadline) IOSleep(10);
  note("%s: stopping the radio (the ladder's thread %s)", why, gLinkRunning ? "did not finish in 2.5 s" : "is done");
  if (gLinkRunning) {
    // The ladder's thread still owns the hardware (a teardown that does not end): powering it down from here would
    // put WLAN_EN low and PERST# under its register writes. It powers the radio down itself once it is out (chipDown).
    note("%s: the radio is left to the ladder's thread, which powers it down when its teardown ends", why);
    __atomic_store_n(&gStopLeftToLadder, true, __ATOMIC_SEQ_CST);
    return;
  }
  if (gLink.ce) linkTeardown();
  if (gWin[kWinTlmm].va) {
    // The chip is given up for good, so the rails are given back once it is off: Bluetooth keeps them up if it is running. The
    // NoC vote goes inside the suspend.
    unsigned left = 0;
    const PcieSleepState pcieDown = pcieSuspendNow([&left] { left = wcnPutOwners(); }).down;
    note("%s: WLAN_EN is low and PERST# asserted; PCIe0 down %u (gdsc %08x/%08x clkref %08x); the rails are given back "
         "(owners left %#x) and the Wi-Fi path stays off until the next boot",
         why, pcieDown.ok(), pcieDown.gdscAfter, pcieDown.phyGdscAfter, pcieDown.clkrefAfter, left);
  }
}

// A system sleep with sm8750-wifi-sleepoff=2: the ladder's thread is asked to stop (every level's waits end, level 7 tears its
// join down with 300 ms per answer), powers the radio down and parks; this waits for that (3.5 s at most, inside the power
// hook's 4 s); should it not come, the radio is left to the ladder (which parks it when it runs again: nothing is written under
// its register writes). The join profile is kept: the wake's restart joins again from it.
volatile uint32_t gParked;
// The number of the last system sleep the ladder parked the radio for: it only ever grows, so the hook below cannot miss it the
// way it could miss gParked's short 1 (a park and a wake in the same turn of the ladder's loop).
volatile uint32_t gParkedFor;
void parkRadio()
{
  const uint32_t sleep = __atomic_load_n(&gSleeps, __ATOMIC_SEQ_CST);
  gStopWhy = "suspend";
  __atomic_store_n(&gStopRequested, 1u, __ATOMIC_SEQ_CST);
  workKick();
  const uint64_t started = nowMs(), deadline = started + 3500;
  while (__atomic_load_n(&gParkedFor, __ATOMIC_SEQ_CST) < sleep && nowMs() < deadline) IOSleep(10);
  if (__atomic_load_n(&gParkedFor, __ATOMIC_SEQ_CST) >= sleep) {
    IOLog("Sm8750Wifi: power: the radio is parked for system sleep %u (%llu ms after the sleep's stop)\n", sleep,
          (unsigned long long)(nowMs() - started));
    return;
  }
  // the wake of this sleep has come already (its pass may be running): nothing of the hardware is touched from here
  if (__atomic_load_n(&gWakes, __ATOMIC_SEQ_CST) >= sleep) {
    IOLog("Sm8750Wifi: power: system sleep %u has woken before the ladder parked: nothing done here\n", sleep);
    return;
  }
  // As in stopRadio: the ladder's thread still owns the hardware, and powering
  // it down from this thread would put WLAN_EN low and PERST# under its register writes. It parks the radio itself when it
  // runs again (after this sleep, if the sleep freezes it first: the radio then stays powered through that sleep).
  IOLog("Sm8750Wifi: power: the ladder's thread did not park the radio within 3.5 s: it is left to it (nothing done from "
        "here)\n");
}

// ------------------------------------------------------------------------------------------- level 7's join profile
// The network of the last SET20 (sm8750_wifi_net_menu_join_profile). No byte of the name, the address or the passphrase is ever
// logged or returned; the profile is wiped when the radio stops.
sm8750_wifi_profile gProfile;
uint32_t gProfileGeneration;   // under gProfileLock
bool gProfileSet;
WifiJoinRequest gJoinRequest;  // under gProfileLock
uint32_t gRestarts;

WifiJoinRequest joinRequest()
{
  if (!gProfileLock) return {};
  IOLockLock(gProfileLock);
  const auto request = gJoinRequest;
  IOLockUnlock(gProfileLock);
  return request;
}

void profileClear()
{
  if (!gProfileLock) return;
  IOLockLock(gProfileLock);
  sm8750_wifi_profile_wipe(&gProfile);
  gProfileSet = false;
  gJoinRequest.cancel();
  IOLockUnlock(gProfileLock);
  workKick();
}

// Filled in at run time rather than by SYSCTL_OID's static initializer: its parent and handler are signed pointers on arm64e
// (the same pattern as Sm8750Policy's).

// machdep.sm8750_wifi_apple80211 (read only): the kernel argument sm8750-wifi-apple80211 as the kexts read it (kern.bootargs
// does not show the arguments of the device tree's tail), for the airportd kick's gate.
int sysctlApple80211(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  int value = int(gArgs.apple80211);
  return SYSCTL_OUT(req, &value, sizeof value);
}
struct sysctl_oid gOidApple80211;

int sysctlNativeBoot(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  int value = gArgs.nativeBoot ? 1 : 0;
  return SYSCTL_OUT(req, &value, sizeof value);
}
struct sysctl_oid gOidNativeBoot;

}  // namespace

// The Apple80211 front end lives in Sm8750WifiEthernet.cpp.  SET 20 is parsed there
// under its own lock and calls this narrow C boundary after releasing that lock; the
// profile is copied into the level-7 store and the caller wipes its temporary bytes.
extern "C" int sm8750_wifi_net_menu_join_profile(const struct sm8750_wifi_profile *incoming)
{
  if (!incoming || !gProfileLock) return ENODEV;
  const char *problem = sm8750_wifi_profile_problem(incoming, sizeof *incoming);
  if (problem) {
    note("menu join profile refused: %s (nothing of it kept)", problem);
    return EINVAL;
  }
  // Release an idle worker only while holding the profile lock: its
  // profileBeforeJoin/profileToSta must observe this generation, never the
  // retained old profile in the gap between enabling joins and publishing it.
  IOLockLock(gProfileLock);
  if (!gUserControl.join()) { IOLockUnlock(gProfileLock); return EPWROFF; }
  gProfile = *incoming;
  gProfileSet = true;
  const uint32_t generation = ++gProfileGeneration;
  gJoinRequest.accept(generation, nowMs());
  IOLockUnlock(gProfileLock);
  workKick();
  note("Sm8750WifiMenuJoinProfile: menu join profile set (generation %u): a network name of %u byte(s), %s%s, the access point %s (none of it is logged)",
       generation, unsigned(incoming->ssid_len), sm8750_wifi_security_name(incoming->security),
       incoming->psk_len ? " with a passphrase" : "", (incoming->flags & Sm8750WifiProfileBssid) ? "given" : "not given");
  return 0;
}

extern "C" int sm8750_wifi_user_control(uint32_t operation)
{
  if (!gProfileLock) return ENOTSUP;
  if (operation > SM8750_WIFI_USER_LEAVE) return EINVAL;
  IOLockLock(gProfileLock);
  uint32_t w;
  if (operation == SM8750_WIFI_USER_LEAVE) {
    w = gUserControl.disconnect();
    gJoinRequest.cancel();
  } else {
    w = gUserControl.setPower(operation == SM8750_WIFI_USER_ON);
    if (operation == SM8750_WIFI_USER_OFF) gJoinRequest.cancel();
  }
  IOLockUnlock(gProfileLock);
  workKick();
  note("Sm8750WifiPowerLifecycleV1 request %s serial %u: power %u, join %u, cycle %u",
       operation == SM8750_WIFI_USER_LEAVE ? "leave" : operation == SM8750_WIFI_USER_ON ? "on" : "off",
       WifiUserControl::serial(w), WifiUserControl::power(w) ? 1u : 0u, (w & WifiUserControl::kJoin) ? 1u : 0u,
       (w & WifiUserControl::kCycle) ? 1u : 0u);
  if (operation == SM8750_WIFI_USER_OFF) {
    const uint64_t deadline = nowMs() + 4000;
    while (!gUserControl.radioOffConfirmed(w)) {
      if (nowMs() >= deadline) {
        note("Sm8750WifiPowerLifecycleV1 OFF unconfirmed serial %u: returning ETIMEDOUT", WifiUserControl::serial(w));
        return ETIMEDOUT;
      }
      IOSleep(10);
    }
  }
  return 0;
}

SYSCTL_DECL(_machdep);

namespace {
void registerPhySysctls()
{
  gOidApple80211.oid_parent = &sysctl__machdep_children;
  gOidApple80211.oid_number = OID_AUTO;
  gOidApple80211.oid_kind = int(CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2);
  gOidApple80211.oid_name = "sm8750_wifi_apple80211";
  gOidApple80211.oid_handler = sysctlApple80211;
  gOidApple80211.oid_fmt = "I";
  gOidApple80211.oid_descr = "the kernel argument sm8750-wifi-apple80211 as Sm8750Wifi read it";
  gOidApple80211.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&gOidApple80211);
  gOidNativeBoot.oid_parent = &sysctl__machdep_children;
  gOidNativeBoot.oid_number = OID_AUTO;
  gOidNativeBoot.oid_kind = int(CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2);
  gOidNativeBoot.oid_name = "sm8750_wifi_native_boot";
  gOidNativeBoot.oid_handler = sysctlNativeBoot;
  gOidNativeBoot.oid_fmt = "I";
  gOidNativeBoot.oid_descr = "airportd owns boot association and the native saved profile";
  gOidNativeBoot.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&gOidNativeBoot);
}

// ============================================================================================ level 7: the join (WifiSta.h)
// On level 6's virtual device and transport: the profile's network chosen from the scan list and joined in this chip's own
// order (docs/drivers/wifi.md §13.3). Polled from the ladder's thread like level 6; the log carries step names, status codes,
// counts and lengths, never the network's name, an address or a key.
Sta gSta;
StaDma gStaFrames[kAssocFrameBuffers];
// The reorder queues' pool (WifiBa.h): every join's 17 queues and every block-ack agreement's queue fresh memory while the chip
// stays powered.
StaDma gReoPoolMem;
ReoPool gReoPool;
bool gL7EndedOnRequest;
bool gStaPlanned;
uint32_t gRestartRun, gRestartsWake, gRestartsCrash, gRestartsFail;   // gRestartRun: in a row, without a port open
uint64_t gRestartBegan;
const char *gRestartWhy = "";

// The profile into the join once it is set. Only the name, the security and the preferred access point cross; the passphrase
// stays in the profile (the four-way handshake is user space's).
uint32_t gStaProfileGeneration;   // the profile generation the join machine holds (profileToSta)
bool profileToSta(Sta &s, uint32_t &generationSeen, uint64_t now)
{
  if (!gProfileLock) return false;
  bool handed = false;
  IOLockLock(gProfileLock);
  if (gProfileSet && gProfileGeneration != generationSeen && gJoinRequest.canStart(now)) {
    handed = staSetProfile(s, gProfile.ssid, gProfile.ssid_len, gProfile.security,
                           (gProfile.flags & Sm8750WifiProfileBssid) ? gProfile.bssid : nullptr);
    generationSeen = gProfileGeneration;
    if (handed) {
      gStaProfileGeneration = gProfileGeneration;
      gJoinRequest.consume(now);
    }
  }
  IOLockUnlock(gProfileLock);
  return handed;
}

void recordAppleJoin(uint32_t generation, uint32_t result, uint64_t now)
{
  if (!generation || !gProfileLock) return;
  IOLockLock(gProfileLock);
  const bool done = gJoinRequest.finish(generation, result, now);
  const uint32_t terminal = gJoinRequest.result(now);
  IOLockUnlock(gProfileLock);
  if (done) note("Sm8750WifiAppleJoinV1 terminal generation %u result %u", generation, terminal);
}

// The request this pass's join answers, again. An enterprise network's key is not kept, so its join needs a new request.
bool rearmJoin()
{
  if (!gProfileLock) return false;
  IOLockLock(gProfileLock);
  const uint64_t at = nowMs();
  const bool again = gProfileSet && !sm8750_wifi_security_is_enterprise(gProfile.security) &&
                     gUserControl.allowed(gUserControl.read()) && !gJoinRequest.canStart(at);
  if (again) gJoinRequest.rearm(at);
  IOLockUnlock(gProfileLock);
  return again;
}

bool level8Event(uint32_t id, const uint8_t *payload, uint32_t length);

// Level 7's background scan: one passive scan of every channel beside the association (the firmware leaves the channel between its
// beacons) or on the idle radio. Its frames fill the link's list as level 6's do.
enum : uint32_t { kBgScanNone = 0, kBgScanArmed, kBgScanSent, kBgScanOver };
uint32_t gBgScan, gBgScanIdNow, gBgScanSeed, gBgScanCount;
bool gBgScanDone, gBgScanRefused;
uint64_t gBgScanAt, gBgScanNext;
// 2026-11-23 (20261123-wifi-rejoin/ANALYSIS.md, Sm8750WifiScanExpireV1): an idle background scan (no station) ends its round
// with scanExpire; the access point of an association that ended by itself is its suspect, and until gBgScanQuickUntil the
// idle scans come every kBgScanQuickS s, so that a network back on the air is in the list (and airportd's next scan) soon.
constexpr uint32_t kBgScanIdleS = 120, kBgScanQuickS = 30, kBgScanQuickMs = 600000, kScanExpireRounds = 2;
bool gBgScanIdle, gBgSuspectSet;
uint8_t gBgSuspect[6];
uint64_t gBgScanQuickUntil;
bool bgScanEvent(uint32_t id, const uint8_t *payload, uint32_t length)
{
  if (id != uint32_t(kWmiEvtScan)) return false;
  WmiScanEvent ev;
  // both background ids are taken (a late event of a scan an earlier pass left behind ends nothing of this one: review #5)
  if (!wmiParseScanEvent(ev, payload, length) || (ev.scanId != kBgScanId && ev.scanId != kBgScanId + 1)) return false;
  if (gBgScan != kBgScanSent || ev.scanId != gBgScanIdNow) return true;
  if (ev.type & (kWmiScanEvCompleted | kWmiScanEvDequeued | kWmiScanEvStartFailed)) {
    gBgScanRefused = !scanCompleted(ev);
    gBgScanDone = true;
  }
  return true;
}

// The menu's live scans (WifiNameScan.h, Sm8750WifiLiveScanV1): Sm8750Wifi80211's asks (sm8750_wifi_scan) under gProfileLock;
// gNameScan, the scan for names, is the radio thread's.
LiveAsks gLive;
NameScan gNameScan;
uint32_t gNameServing;            // the ask gNameScan runs for
uint64_t gNameScanAt;
uint32_t gNameProbesBefore;       // the list's probe answers when it began (the log: how many its scans brought)

bool nameScanEventHook(uint32_t id, const uint8_t *payload, uint32_t length)
{
  WmiScanEvent ev;
  return id == uint32_t(kWmiEvtScan) && wmiParseScanEvent(ev, payload, length) && nameScanEvent(gNameScan, ev);
}

// The asks a scan's end (or a stop) ends, under gProfileLock; `end` is one of WifiNameScan.h's. Returns the serial ended (0:
// nothing new).
template <class End>
uint32_t liveEnd(End end)
{
  if (!gProfileLock) return 0;
  IOLockLock(gProfileLock);
  const uint32_t ended = end(gLive);
  IOLockUnlock(gProfileLock);
  return ended;
}

// The access point's block-ack action frames (category 3, WifiBa.h): an ADDBA request is kept for its TID here, and the ladder's
// turn (baTurn) sets up the TID's queue for the window and sends our response; a DELBA of the access point's sets the TID back to a
// window of one. The completions of our responses are taken here.
uint32_t gAddbaRequests, gBaOther;   // since the boot (the counters' line)
struct BaTidState {
  bool pending = false, delba = false, active = false, descTaken = false, queueSent = false;
  BaRequest req;
  BaAnswer ans;
  uint16_t delbaReason = 0;
  uint8_t *qva = nullptr;
  uint64_t qbus = 0;
  uint32_t descId = 0, window = 0;
  uint64_t sentAt = 0;
};
struct BaState {
  uint64_t join = 0;                    // the join (its machine's start time) these agreements belong to
  BaTidState tid[kBaTids];
  uint32_t requests = 0, accepted = 0, declined = 0, ended = 0, acked = 0, notAcked = 0, failed = 0, responses = 0;
  uint32_t noted = 0, next = 0;
  uint32_t total = 0, totalAccepted = 0, totalDeclined = 0, totalEnded = 0;   // since the boot
};
BaState gBa;

bool baEvent(uint32_t id, const uint8_t *payload, uint32_t length)
{
  if (id == uint32_t(kWmiEvtMgmtTxCompletion)) {
    MgmtTxComplete c;
    if (!assocParseMgmtTxComplete(c, payload, length) || (c.descId & 0xfff00000u) != kBaDescBase) return false;
    const bool ok = c.status == kWmiMgmtTxStatusOk;
    ok ? ++gBa.acked : ++gBa.notAcked;
    for (uint32_t t = 0; t < kBaTids; ++t)
      if (gBa.tid[t].descId == c.descId) {
        if (gBa.acked + gBa.notAcked <= 12 || !ok)
          note("level 8: our ADDBA response %u (TID %u): %s (completion status %u)", c.descId & 0xfffffu, t,
               ok ? "acknowledged" : "not acknowledged", c.status);
        gBa.tid[t].descId = 0;
      }
    return true;
  }
  if (id != uint32_t(kWmiEvtMgmtRx)) return false;
  WmiMgmtRx rx;
  if (!wmiParseMgmtRx(rx, payload, length) || (rx.status & kWmiRxStatusBad)) return false;
  if (rx.bytes < kDot11HeaderBytes + 2 || (rx.frame[0] & 0xfc) != kDot11Action) return false;
  const uint32_t bodyAt = kDot11HeaderBytes + ((rx.frame[1] & 0x40u) ? kCcmpHdrBytes : 0);
  if (rx.bytes < bodyAt + 2 || rx.frame[bodyAt] != kBaCategory) return false;
  const uint8_t action = rx.frame[bodyAt + 1];
  action == kBaAddbaRequest ? ++gAddbaRequests : ++gBaOther;
  if (!gSta.choice.found || !gSta.vdevUp || gSta.disconnect) return true;
  BaRequest r;
  BaDelbaInfo d;
  const uint8_t what = baParse(rx.frame, rx.bytes, gSta.env.ownMac, gSta.bssid, r, d, staPmfActive(gSta),
                               &gSta.pmf.rxMgmtPn, &gSta.pmf.rxMgmtPnSet);
  if (what == kBaAddbaRequest) {
    ++gBa.requests;
    const BaAnswer a = baDecide(r, gSta.phy.kind == kPhyHe);
    if (gBa.noted < 8) {
      ++gBa.noted;
      note("level 8: the access point asks for a block-ack agreement (request %u of this association): TID %u, window %u, "
           "A-MSDU %u, %s, timeout %u TU, starting sequence %u: %s%s%s%s",
           gBa.requests, r.tid, r.window, r.amsdu ? 1u : 0u, r.immediate ? "immediate" : "delayed", r.timeout, r.ssn,
           a.accept ? "accepted" : "declined", a.why[0] ? " (" : "", a.why, a.why[0] ? ")" : "");
    }
    if (r.tid >= kBaTids) {
      ++gBa.failed;
      return true;
    }
    BaTidState &t = gBa.tid[r.tid];
    t.pending = true;   // the latest request of the TID wins (a retry of the same one, or a new one; over a DELBA's reset too)
    t.delba = false;
    t.req = r;
    t.ans = a;
    t.descTaken = false;
    t.queueSent = false;
    return true;
  }
  if (what == kBaDelba && d.tid < kBaTids) {
    note("level 8: a DELBA of the access point's: TID %u, %s, reason %u", d.tid, d.initiator ? "its own agreement (it sends)"
                                                                                            : "the one where it receives", d.reason);
    if (d.initiator && (gBa.tid[d.tid].active || gBa.tid[d.tid].pending)) {
      gBa.tid[d.tid].pending = false;
      gBa.tid[d.tid].delba = true;
      gBa.tid[d.tid].delbaReason = d.reason;
      gBa.tid[d.tid].descTaken = false;
    }
  }
  return true;
}

void saeArmExchange();
void saePortRelayDrain();

bool awdlWmiEvent(uint32_t id, const uint8_t *payload, uint32_t length, uint64_t nowMs);

bool awdlInUse();

// Between joins, AWDL's events (and with them level 8's) still reach their owners; without AWDL this is no hook at all.
bool awdlOnlyHook(void *, uint32_t id, const uint8_t *payload, uint32_t length, uint64_t now)
{
  if (!awdlInUse()) return false;
  if (awdlWmiEvent(id, payload, length, now)) return true;
  if (level8Event(id, payload, length)) return true;
  return false;
}

bool staHook(void *, uint32_t id, const uint8_t *payload, uint32_t length, uint64_t now)
{
  if (awdlWmiEvent(id, payload, length, now)) return true;
  if (level8Event(id, payload, length)) return true;
  if (baEvent(id, payload, length)) return true;
  if (bgScanEvent(id, payload, length)) return true;
  if (nameScanEventHook(id, payload, length)) return true;
  if (staOnEvent(gSta, id, payload, length, now)) {
    saePortRelayDrain();
    return true;
  }
  return false;
}

void staNote(void *, int step, const char *what)
{
  sm8750_wifi_stage = step;
  note("step %d: %s", step, what);
  deferPhase();
}

void staReport(void *, uint32_t what, uint32_t a, uint32_t b)
{
  switch (what) {
  case kStaRepChosen: {
    const StaChoice &c = gSta.choice;
    note("level 7: the network: entry %u of the scan list (%u access point(s) carry the profile's name, %u tried in turn, %u "
         "on a channel outside the regulatory domain left out, %u nameless entries in the list): %u MHz, channel %u (%s GHz%s%s), "
         "signal %d dBm",
         a, b, gSta.candCount, c.excludedDomain, gSta.hiddenSeen, c.freq, c.channel, c.band5 ? "5" : "2.4",
         c.passive ? ", passive" : "", c.radar ? ", radar" : "", int(c.rssi));
    if (c.net.offChannel)
      note("level 7: its frames were heard while the radio was on %u MHz: the channel the network names (%u) is the one joined",
           c.net.heardFreq, c.channel);
    const ScanSecurity &sec = c.net.security;
    note("level 7: its elements: beacon interval %u TU, DTIM %u, %u rate(s)%s, capability %#x; %s (group %u, pairwise %#x, key "
         "management %#x, capabilities %#x%s%s)",
         c.net.beaconInterval, c.net.dtimPeriod, c.net.rateCount, c.net.ht ? ", HT" : "", c.net.capability,
         sec.rsn ? "RSN" : (c.net.capability & kDot11CapPrivacy) ? "privacy without RSN" : "open", sec.groupCipher,
         sec.pairwise, sec.akm, sec.rsnCaps, sec.wpa1 ? ", WPA1 too" : "", sec.truncated ? ", cut short" : "");
    return;
  }
  case kStaRepPeerMap:
    if (a == 0xffffffffu)
      note("level 7: the data interface did not name the peer within %u ms (the join goes on)", gSta.options.stepMs);
    else
      note("level 7: the data interface named the peer: peer %u, hardware peer %u", a, b);
    return;
  case kStaRepStartResp:
    note("level 7: the device's start response: status %u (%s) after %u ms", a, a ? "refused" : "started", b);
    return;
  case kStaRepAuthAnswer:
    note("level 7: the authentication answer: status %u (%s) after %u ms", a, dot11StatusName(uint16_t(a)), b);
    return;
  case kStaRepAssocAnswer:
    note("level 7: the association answer: status %u (%s), AID %u, after %u ms", a, dot11StatusName(uint16_t(a)), b,
         gSta.assocMs);
    return;
  case kStaRepTxStatus:
    note("level 7: frame %u: %s (completion status %u)", a, b == kWmiMgmtTxStatusOk ? "acknowledged" : "not acknowledged", b);
    return;
  case kStaRepPeerAssocConf:
    note(a ? "level 7: the peer's association confirmed after %u ms"
           : "level 7: the peer's association not confirmed within %u ms (the join goes on)", b);
    return;
  case kStaRepKickoutKept:
    note("level 7: Sm8750WifiKickoutKeptV1 the firmware's kickout (reason %u, %u in this association): reported, the association "
         "kept (ath12k reports it as low ack; a dead link ends by the beacon miss)", a, b);
    return;
  case kStaRepDisconnect:
    note("level 7: the association ended: %s, reason %u (%s), %u ms after the station came up", staDisconnectName(a), b,
         a == kStaDiscBeaconMiss ? "the firmware's code" : dot11ReasonName(uint16_t(b)),
         gSta.disconnectMs);
    return;
  case kStaRepPmfRefused:
    note("level 7: a deauthentication or disassociation refused (%s), %s %u; more of this kind are not logged",
         staPmfRefusalName(a), a == kStaRefusedUnread ? "receive status" : "reason", b);
    return;
  case kStaRepGroupMissed:
    note("level 7: a group frame of the access point does not decrypt; it names key index %u", a);
    return;
  case kStaRepGroupLost:
    note("level 7: %u group frames in %u ms and none decrypts: the access point changed the group key without us", a, b);
    return;
  case kStaRepSaQuery:
    if (a == kStaSaQueryAsked) note("level 7: SA Query: does the access point still know us (it said reason %u)?", b);
    else if (a == kStaSaQueryAnswered) note("level 7: SA Query: it does (the answer to request %u): the association stays", b);
    else if (a == kStaSaQueryUnanswered)
      note("level 7: SA Query: no answer to %u request(s), %u of them acknowledged on the air", b & 0xff, b >> 8);
    else note("level 7: SA Query: the access point asked, our answer %u goes out", b);
    return;
  case kStaRepTry:
    note("level 7: %s: try %u of %u", staStepName(int(a)), b, gSta.options.frameTries);
    return;
  case kStaRepScanDone:
    note("level 7: our scan %u is done: the list has %u network(s)", a, b);
    return;
  case kStaRepCandidate: {
    const StaChoice &c = gSta.choice;
    note("level 7: candidate %u of %u: %s, %u MHz channel %u%s, signal %d dBm, list entry %u", a, gSta.candCount,
         staClassName(b), c.freq, c.channel, c.passive ? " (passive)" : "", int(c.rssi), c.index);
    return;
  }
  case kStaRepCandidateEnd:
    note("level 7: candidate %u ended: %s (%s)%s", a, staErrorName(-int(b)),
         a <= kStaCandidatesMax ? staClassName(gSta.cand[a - 1].cls) : "?",
         a < gSta.candCount ? "; the next one follows its teardown" : "");
    return;
  case kStaRepFrameCheck:
    note("level 7: frame %u check %s (%#x): to the network %s, from us %s, the network %s, the type %s, no flags %s, the "
         "sequence %s; the command's device %s, frequency field 0 %s, no transmit parameters %s, the inline copy %s, the window "
         "address and length %s, our address usable %s",
         a, b == kStaFrameCheckAll ? "whole" : "NOT whole", b, (b & kStaChkAddr1) ? "yes" : "NO", (b & kStaChkAddr2) ? "yes" : "NO",
         (b & kStaChkAddr3) ? "yes" : "NO", (b & kStaChkType) ? "yes" : "NO", (b & kStaChkFlags) ? "yes" : "NO",
         (b & kStaChkSeq) ? "yes" : "NO", (b & kStaChkVdev) ? "yes" : "NO", (b & kStaChkFreq) ? "yes" : "NO",
         (b & kStaChkTxParams) ? "yes" : "NO", (b & kStaChkInline) ? "yes" : "NO", (b & kStaChkBus) ? "yes" : "NO",
         (b & kStaChkOwnUsable) ? "yes" : "NO");
    return;
  case kStaRepScanPlan:
    note("level 7: our scan %u: %s on %u channel(s)", a,
         (b & 0xff) == 1 ? "active, a probe naming the profile's network, 5 GHz (not radar)"
         : (b & 0xff) == 2 ? "active, a probe naming the profile's network, 2.4 GHz"
                           : "passive",
         b >> 8);
    return;
  case kStaRepTeardown:
    note("level 7: the teardown: %s%s",
         a == kStaTdDeauth ? "our deauthentication sent" : a == kStaTdDown ? "the station down" : a == kStaTdPeerDelete ? "the peer deleted" : "the device stopped",
         (a == kStaTdPeerDelete || a == kStaTdStop) ? (b ? " (answered)" : " (not answered in time)") : "");
    return;
  case kStaRepSaeArmed:
    note("level 7: WPA3-SAE authentication armed (%s)", a ? "H2E" : "H&P");
    saeArmExchange();
    return;
  case kStaRepSaeFrame:
    note("level 7: WPA3-SAE frame %u (%s), %u byte(s)", a, a == kDot11AuthTransactionCommit ? "commit" : "confirm", b);
    return;
  default:
    return;
  }
}

// ============================================================== level 8: the data path (WifiDp.h) and the network boundary
// On level 7's association: the rings level 6 programmed carry the station's frames; EAPOL frames go to the 802.1X port (a
// kernel control socket, Sm8750WifiNet.h) and every other frame to en0 (Sm8750WifiEthernet, through sm8750_wifi_net_*). The keys
// and the authorization come back through the port. Everything that touches the chip runs on the ladder's thread
// (level8Turn); the boundary's other threads (en0's output, the port's client) only fill queues under short locks.
// docs/drivers/wifi.md §13.6 (the data path) and §13.7 (the boundary). The log carries counts, lengths, states and the
// handshake's message numbers, never an address, a frame's bytes or a key.
IOLock *gNetLock;       // the client of en0 and the association's snapshot (gNetLink)
IOLock *gNetCallLock;    // held while a callback of en0's client runs: a detach waits on it
IOLock *gTxLock;         // the frame queue
IOLock *gPortLock;       // the 802.1X port: its client's unit, its requests, the keys
sm8750_wifi_net_client gNetClient;
sm8750_wifi_queue_handler gQueueHandler;
bool gNetAttached, gNetToldAny;
int gNetToldState = SM8750_WIFI_LINK_DOWN;
NetQueue gTxQueue;       // frames of en0 and EAPOL frames of the port, for the ladder's thread to send
uint32_t gNetSendDown, gNetSendFull, gNetSendSize, gNetSendOk;   // sm8750_wifi_net_send_mbuf's answers (atomics)

uint32_t netQueueAction(sm8750_wifi_queue_action action)
{
  if (!gNetCallLock) return 0;
  IOLockLock(gNetCallLock);
  const uint32_t result = gNetAttached && gQueueHandler ? gQueueHandler(gNetClient.ctx, action) : 0;
  IOLockUnlock(gNetCallLock);
  return result;
}

// Called under gTxLock, after a successful enqueue.
void wakeTx()
{
  if (netQueueWake(gTxQueue)) workKick();
}

// The two large lists live in allocations of their own, made once at the start and kept for the kext's life: the scan list's
// entries (WifiWmi.h ScanList) and the transmit queue's slots (WifiNet.h NetQueue). In the static data they were most of this
// kext's, and a native kext's static data has to fit into the gaps the kernel collection's own __DATA leaves, which every
// native kext shares. A refused allocation is tried again at half the size; the sizes taken are logged.
template <class T>
T *allocateHalving(uint32_t want, uint32_t minimum, uint32_t &got)
{
  for (got = want; got >= minimum; got /= 2) {
    T *items = static_cast<T *>(IOMallocZeroData(sizeof(T) * size_t(got)));
    if (!items) continue;
    for (uint32_t i = 0; i < got; ++i) ::new (static_cast<void *>(items + i)) T();
    return items;
  }
  got = 0;
  return nullptr;
}

void allocateLists()
{
  if (!gLink.scan.entries) gLink.scan.entries = allocateHalving<ScanEntry>(kScanEntriesMax, 1, gLink.scan.capacity);
  // A ring needs at least two slots (one frame and its empty sentinel).
  if (!gTxQueue.slot) gTxQueue.slot = allocateHalving<NetFrame>(kNetQueueSlots, 2, gTxQueue.slots);
  note("start: the scan list keeps up to %u network(s) (of %u), the transmit queue %u frame(s) (of %u)%s", gLink.scan.capacity,
       kScanEntriesMax, gTxQueue.slots, kNetQueueSlots,
       gLink.scan.capacity < kScanEntriesMax || gTxQueue.slots < kNetQueueSlots ? ": an allocation was refused" : "");
}
// The association as the other threads may read it (under gNetLock): what EAPOL_TX's frame needs,
// what a request must name, and the atomic BSSID/SSID/auth identity for sm8750_wifi_assoc_snapshot().
struct NetLink {
  uint32_t state = SM8750_WIFI_8021X_STATE_IDLE, generation = 0, joinGeneration = 0, rateMbps = 0;
  uint8_t own[6] = {}, bssid[6] = {};
  uint8_t ssidLength = 0;
  uint8_t ssid[SM8750_WIFI_ASSOC_SSID_MAX] = {};
  uint8_t authType = SM8750_WIFI_AUTH_OPEN;
  bool txEapol = false, txData = false;   // EAPOL frames may go out (associated); every frame may (authorized)
  bool enterprise = false, eapReady = false;
};
NetLink gNetLink;
IOService *gLevel7Owner;
// The port (under gPortLock).
kern_ctl_ref gCtlRef;
bool gCtlRegistered;
uint32_t gCtlUnit;                // the connected client's unit, 0 none
uint32_t gCtlConnects, gCtlRefused, gCtlBadMessages;
bool gPortLinkWanted;             // a LINK message is due (a connect, LINK_QUERY)
bool gPortAuthorizeWanted, gPortLeaveWanted;
uint32_t gPortAuthorizeSeq, gPortLeaveSeq;
uint16_t gPortLeaveReason;
SaePortAuthQueue gSaePortAuth;
uint32_t gSaeRelayDrained;
NetEnterprisePmk gEntPmk;
uint32_t gEntPmkPending;
NetKeys gKeys;
struct PortResult {
  uint32_t seq, request, detail, generation;
  int status;
};
constexpr unsigned kPortResults = 8;
PortResult gPortResult[kPortResults];
unsigned gPortResultHead, gPortResultTail;
// The ladder's own (no lock: only its thread).
struct Level8 {
  NetEarlyEap earlyEap;
  bool on = false, selectionSent = false, live = false, txUp = false, linkUpTold = false;
  uint32_t selectionTries = 0, selections = 0;
  uint64_t associatedAt = 0, authorizedAt = 0, disconnectGraceUntil = 0, firstRxAt = 0, firstEapolAt = 0, lastStatus = 0,
           nextPointers = 0, nextCounters = 0;
  bool disconnectGraceLogged = false;
  uint32_t eapolLogged = 0, eapolToPort = 0, eapolDropped = 0, eapolNotFromAp = 0, eapolMsg[7] = {};
  uint32_t toEn0 = 0, en0Dropped = 0, keyCommands = 0, keyComplete = 0, keyTimeouts = 0;
  uint32_t portSeq = 0, portOut = 0, portOutFailed = 0;
  uint32_t saeArmedGeneration = 0;
  uint32_t lastState = SM8750_WIFI_8021X_STATE_IDLE;
  uint16_t lastReason = 0;
  KeyComplete key;
  bool keyAnswered = false;
  BeaconSignal beacon;
};
Level8 gL8;
uint8_t gL8Out[kStaOutBytes + 64];   // a command of level 8's own (a key is 25 words and its bytes)

bool stationLinkLive()
{
  return gSta.assocAnswered && gSta.assocStatus == kDot11StatusSuccess && !gSta.disconnect &&
         (gSta.step == kStaPeerAssoc || gSta.step == kStaVdevUp || gSta.step == kStaAuthorize ||
          gSta.step == kStaAssociated);
}

// The apple80211 personality consumes the station's state through this fixed
// snapshot instead of reaching into the supplicant's mutable objects.  It is
// intentionally a read-only, best-effort view: the front end polls it and
// emits kev transitions when the association generation changes.
extern "C" int sm8750_wifi_assoc_radio_usable(void)
{
  return __atomic_load_n(&gRadioUsable, __ATOMIC_SEQ_CST) && WifiUserControl::power(gUserControl.read()) &&
         !gUserControl.radioStop() ? 1 : 0;
}

extern "C" int sm8750_wifi_assoc_snapshot(struct sm8750_wifi_assoc_snapshot *out)
{
  if (!out) return EINVAL;
  bzero(out, sizeof *out);
  out->version = SM8750_WIFI_ASSOC_SNAPSHOT_VERSION;
  uint32_t user;
  WifiJoinRequest request;
  uint32_t stationGeneration = 0;
  if (gProfileLock) {
    IOLockLock(gProfileLock);
    user = gUserControl.read();
    request = gJoinRequest;
    stationGeneration = gStaProfileGeneration;
    IOLockUnlock(gProfileLock);
  } else user = gUserControl.read();
  // Keep GET19 and the power event at ON until the worker confirms physical OFF.
  out->power = (gArgs.level && (WifiUserControl::power(user) || (user & WifiUserControl::kCycle))) ? 1 : 0;
  const bool nativeStation = request.consumed && request.generation == stationGeneration;
  const uint32_t nativeResult = request.result(nowMs());
  out->join_generation = request.generation;
  out->user_stop = !gUserControl.allowed(user) || (!nativeStation && nativeResult != 9);
  out->op_mode = 1;
  out->state = 0;
  out->noise_dbm = -95;
  const bool canceled = !WifiUserControl::power(user) || !(user & WifiUserControl::kJoin);
  out->associate_result = canceled ? 2u : nativeResult;
  if (out->user_stop || !nativeStation || nativeResult > 1) return 0;
  // ASSOCIATE_RESULT is a public progress/result code: 0 while the station or
  // its WPA2 port is still running, 1 only after authorization, 9 for a
  // timeout/no-answer, and 2 for every other completed failure.
  const bool live = gUserControl.allowed(gUserControl.read()) && stationLinkLive();
  NetLink linkSnap;
  if (gNetLock) {
    IOLockLock(gNetLock);
    linkSnap = gNetLink;
    IOLockUnlock(gNetLock);
  }
  const bool staEnt = staEnterpriseActive(gSta);
  const bool entReady = !staEnt || (linkSnap.state != SM8750_WIFI_8021X_STATE_IDLE && linkSnap.generation != 0 &&
                                    linkSnap.enterprise && linkSnap.eapReady &&
                                    linkSnap.joinGeneration == stationGeneration);
  out->associated = live && gSta.vdevUp && entReady;
  out->authorized = out->associated && gSta.authorized && nativeResult == 1;
  if (out->associate_result == 1 && !out->authorized) out->associate_result = 2;
  out->state = out->associated ? (out->authorized ? 4 : 3) : 0;
  if (!out->associated) return 0;
  const bool linkSnapLive = linkSnap.state != SM8750_WIFI_8021X_STATE_IDLE && linkSnap.generation != 0;
  out->link_generation = linkSnapLive ? linkSnap.generation : 0u;
  if (linkSnapLive) {
    out->ssid_length = linkSnap.ssidLength <= SM8750_WIFI_ASSOC_SSID_MAX ? linkSnap.ssidLength : SM8750_WIFI_ASSOC_SSID_MAX;
    for (uint32_t i = 0; i < out->ssid_length; ++i) out->ssid[i] = linkSnap.ssid[i];
    for (unsigned i = 0; i < 6; ++i) out->bssid[i] = linkSnap.bssid[i];
    out->auth_type = linkSnap.authType;
  } else {
    out->ssid_length = gSta.choice.net.ssidLength <= SM8750_WIFI_ASSOC_SSID_MAX ? gSta.choice.net.ssidLength : SM8750_WIFI_ASSOC_SSID_MAX;
    for (uint32_t i = 0; i < out->ssid_length; ++i) out->ssid[i] = gSta.choice.net.ssidRaw[i];
    for (unsigned i = 0; i < 6; ++i) out->bssid[i] = gSta.bssid[i];
    out->auth_type = gSta.saeActive ? SM8750_WIFI_AUTH_WPA3_SAE
                     : gSta.akm == kRsnAkm8021xSha256 ? SM8750_WIFI_AUTH_WPA2_ENTERPRISE_SHA256
                     : gSta.akm == kRsnAkm8021x ? SM8750_WIFI_AUTH_WPA2_ENTERPRISE
                     : gSta.akm == kRsnAkmPskSha256 ? SM8750_WIFI_AUTH_WPA2_PSK_SHA256
                     : gSta.rsn ? SM8750_WIFI_AUTH_WPA2_PSK
                                : SM8750_WIFI_AUTH_OPEN;
  }
  out->channel = uint16_t(gSta.choice.channel ? gSta.choice.channel : gSta.choice.net.channel);
  out->frequency_mhz = gSta.choice.freq ? gSta.choice.freq : gSta.choice.net.freq;
  const int32_t beacons = gL8.beacon.read();
  out->rssi_dbm = beacons ? beacons : gSta.choice.rssi ? gSta.choice.rssi : gSta.choice.net.rssi;
  const PhyMetrics metrics = phyMetrics(gSta.phy, gSta.choice.net);
  out->rate_mbps = metrics.rateMbps;
  out->phy_kind = uint8_t(gSta.phy.kind);
  out->bandwidth_mhz = metrics.bandwidthMhz;
  out->ht40_above = gSta.phy.ht40Above ? 1 : 0;
  out->nss = metrics.nss;
  out->mcs = metrics.mcs;
  out->guard_interval_ns = metrics.guardIntervalNs;
  out->cipher = gSta.rsn ? (gSta.pairwise ? uint8_t(gSta.pairwise) : 4) : 0;
  return 0;
}
// The country of the domain the firmware set, and the generation of that country (it moves with every change of it).
extern "C" int sm8750_wifi_country(char *alpha2, uint32_t *generation)
{
  const uint32_t now = __atomic_load_n(&gCountryNow, __ATOMIC_ACQUIRE);
  if (!alpha2 || !(now & 0xffffu)) return ENOENT;   // no regulatory event yet
  alpha2[0] = char(now >> 8);
  alpha2[1] = char(now);
  alpha2[2] = 0;
  if (generation) *generation = now >> 16;
  return 0;
}

extern "C" int sm8750_wifi_reg_channels(struct sm8750_wifi_reg_channels *out)
{
  if (!out) return EINVAL;
  bzero(out, sizeof *out);
  out->version = SM8750_WIFI_REG_CHANNELS_VERSION;
  if (!gProfileLock) return ENOENT;
  IOLockLock(gProfileLock);
  const struct sm8750_wifi_reg_channels copy = gRegChannels;
  IOLockUnlock(gProfileLock);
  if (!copy.count) return ENOENT;
  *out = copy;
  return 0;
}

// A SET 51 of the front end's, in its own thread. The radio's thread asks the firmware for the country and answers once
// its regulatory event confirmed the domain and that domain's channel list went out (0), or the firmware refused (EINVAL), or
// did not answer in time (ETIMEDOUT); ENXIO when the radio is not up, EBUSY while another change runs. A request the radio's
// thread has not taken by the end of the wait is withdrawn; one it has taken still ends by the link's own deadline, and a
// domain the firmware sets after that is published like any other (the front end follows sm8750_wifi_country's generation).
extern "C" int sm8750_wifi_set_country(const char *alpha2)
{
  if (!countryValid(alpha2) || alpha2[2]) return EINVAL;
  if (!sm8750_wifi_assoc_radio_usable()) return ENXIO;
  uint32_t old = __atomic_load_n(&gCountryAsk, __ATOMIC_ACQUIRE), next = 0;
  do {
    uint32_t serial = ((old >> 16) + 1) & 0xffffu;
    if (!serial) serial = 1;
    next = serial << 16 | uint32_t(uint8_t(alpha2[0])) << 8 | uint8_t(alpha2[1]);
  } while (!__atomic_compare_exchange_n(&gCountryAsk, &old, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
  workKick();
  const uint32_t serial = next >> 16;
  for (uint32_t waited = 0; waited < kCountryAskWaitMs; waited += 20) {
    IOSleep(20);
    const uint32_t answer = __atomic_load_n(&gCountryAnswer, __ATOMIC_ACQUIRE);
    if ((answer >> 16) == serial) return int(answer & 0xffffu);
    if ((__atomic_load_n(&gCountryAsk, __ATOMIC_ACQUIRE) >> 16) != serial) return ECANCELED;   // a newer request replaced it
  }
  uint32_t mine = next;
  (void)__atomic_compare_exchange_n(&gCountryAsk, &mine, serial << 16, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  return ETIMEDOUT;
}

// The front end's live scans (WifiAssocSnapshot.h): asked here and returned at once; the radio's thread runs them (liveScanTurn)
// and the front end, polling sm8750_wifi_scan_done, reports each scan's end to airportd.
extern "C" int sm8750_wifi_scan(const uint8_t (*names)[32], const uint8_t *lengths, uint32_t count, uint32_t *serial)
{
  if (!serial || count > kScanNamesMax || (count && (!names || !lengths))) return EINVAL;
  for (uint32_t k = 0; k < count; ++k)
    if (!lengths[k] || lengths[k] > kSsidMax) return EINVAL;
  if (!gProfileLock || !sm8750_wifi_assoc_radio_usable()) return ENXIO;
  IOLockLock(gProfileLock);
  *serial = liveAskAdd(gLive, names, lengths, count);
  IOLockUnlock(gProfileLock);
  workKick();
  return 0;
}

extern "C" uint32_t sm8750_wifi_scan_done(int *result, uint32_t *published)
{
  if (published) *published = __atomic_load_n(&gScanPublished, __ATOMIC_ACQUIRE);
  if (!gProfileLock) return 0;
  IOLockLock(gProfileLock);
  const uint32_t serial = gLive.answered;
  if (result) *result = gLive.result;
  IOLockUnlock(gProfileLock);
  return serial;
}

// The station's power save (applied: what the firmware was told for the association of `generation`), the firmware's device
// counters (the last answer) and the rates over a status interval.
constexpr uint32_t kPsIdleMs = 200;   // of silence before the station dozes between beacons; our choice (mac80211 mlme.c: 100)
struct PsState {
  uint32_t applied = 0, generation = 0, step = 0, changes = 0;
};
PsState gPs;
struct VdevCounters {
  bool seen = false;
  uint32_t recordBytes = 0, answers = 0, asked = 0;
  uint32_t beaconSnr = 0, dataSnr = 0, txFrames = 0, rxFrames = 0, retries = 0, failures = 0, rxErrors = 0, rxDiscards = 0,
           notAcked = 0, rtsFail = 0, rtsOk = 0, txRate = 0;
  int32_t beaconRssi = 0;
};
VdevCounters gVdevCounters;
// How often the firmware's device counters are asked for while associated: the station's signal comes from them, as in
// ath12k_mac_op_sta_statistics.
constexpr uint64_t kCountersMs = 5000;
struct RateWindow {
  uint64_t at = 0, rxBytes = 0, txBytes = 0;
  uint32_t rxFrames = 0, txFrames = 0, txAcked = 0, txNotAcked = 0;
};
RateWindow gRates;

bool portEnqueue(const uint8_t *message, uint32_t length)
{
  IOLockLock(gPortLock);
  const uint32_t unit = gCtlUnit;
  IOLockUnlock(gPortLock);
  if (!unit || !gCtlRegistered) return false;
  // outside the lock: the socket's own lock is taken inside, and a disconnect may be waiting for ours
  if (ctl_enqueuedata(gCtlRef, unit, const_cast<uint8_t *>(message), length, CTL_DATA_EOR) == 0) {
    ++gL8.portOut;
    return true;
  }
  ++gL8.portOutFailed;
  return false;
}

void portResult(uint32_t seq, uint32_t request, int status, uint32_t detail, uint32_t generation)
{
  // called with gPortLock held or not: it takes its own turn on it
  IOLockLock(gPortLock);
  if ((gPortResultHead + 1) % kPortResults != gPortResultTail) {
    gPortResult[gPortResultHead] = PortResult{seq, request, detail, generation, status};
    gPortResultHead = (gPortResultHead + 1) % kPortResults;
  }
  IOLockUnlock(gPortLock);
}

// ---- the port's callbacks (the client's threads) ----
errno_t portConnect(kern_ctl_ref, struct sockaddr_ctl *sac, void **unitinfo)
{
  IOLockLock(gPortLock);
  if (gCtlUnit) {
    ++gCtlRefused;
    IOLockUnlock(gPortLock);
    return EBUSY;
  }
  gCtlUnit = sac ? sac->sc_unit : 0;
  ++gCtlConnects;
  gPortLinkWanted = true;
  if (gEntPmk.pending) {
    __atomic_store_n(&gEntPmkPending, 1u, __ATOMIC_RELEASE);
  }
  IOLockUnlock(gPortLock);
  workKick();
  if (unitinfo) *unitinfo = nullptr;
  return 0;
}

errno_t portDisconnect(kern_ctl_ref, u_int32_t unit, void *)
{
  IOLockLock(gPortLock);
  if (gCtlUnit == unit) {
    gCtlUnit = 0;
    // Wipe unsent keys and SAE auth payloads and orphan in-flight client seq while preserving association key state.
    netKeysClientDisconnect(gKeys);
    netSaeAuthReset(gSaePortAuth);
    __atomic_store_n(&gEntPmkPending, 0u, __ATOMIC_RELEASE);
    gPortAuthorizeWanted = gPortLeaveWanted = false;
    gPortResultHead = gPortResultTail = 0;
  }
  IOLockUnlock(gPortLock);
  return 0;
}

errno_t portSend(kern_ctl_ref, u_int32_t unit, void *, mbuf_t m, int)
{
  static uint8_t buffer[SM8750_WIFI_8021X_MSG_MAX];   // one client at a time, and its sends come one at a time (gPortLock)
  size_t total = 0;
  for (mbuf_t at = m; at; at = mbuf_next(at)) total += mbuf_len(at);
  IOLockLock(gPortLock);
  if (unit != gCtlUnit || total > sizeof buffer || mbuf_copydata(m, 0, total, buffer) != 0) {
    ++gCtlBadMessages;
    IOLockUnlock(gPortLock);
    mbuf_freem(m);
    return EINVAL;
  }
  mbuf_freem(m);
  NetRequest r = netParseRequest(buffer, uint32_t(total));
  IOLockLock(gNetLock);
  const NetLink link = gNetLink;
  IOLockUnlock(gNetLock);
  const bool live = gUserControl.allowed(gUserControl.read()) && link.state != SM8750_WIFI_8021X_STATE_IDLE;
  const bool stale = r.kind != kNetReqLinkQuery && r.generation != link.generation;
  int status = 0;
  bool answerNow = true;
  switch (r.kind) {
  case kNetReqEapol: {
    if (!live || !link.txEapol) status = ENOTCONN;
    else if (stale) status = ESTALE;
    else {
      static uint8_t frame[14 + SM8750_WIFI_8021X_EAPOL_MAX];   // under gPortLock, as the message buffer
      const uint32_t length = netEapolFrame(frame, sizeof frame, link.own, link.bssid, r.pdu, r.pduLength);
      IOLockLock(gTxLock);
      const bool queued = length && netQueuePut(gTxQueue, frame, length, true);
      if (queued) wakeTx();
      IOLockUnlock(gTxLock);
      status = queued ? 0 : ENOBUFS;
    }
    break;
  }
  case kNetReqKey:
    if (!live) status = ENOTCONN;
    else if (stale) status = ESTALE;
    else if (gKeys.completionUncertain) status = EIO;
    else if (!netKeysOffer(gKeys, r.key, r.seq)) status = EBUSY;
    else answerNow = false;   // the firmware's completion answers it
    break;
  case kNetReqAuthorize:
    if (!live) status = ENOTCONN;
    else if (stale) status = ESTALE;
    else if (gKeys.completionUncertain) status = EIO;
    else if (gPortAuthorizeWanted) status = EBUSY;
    else {
      gPortAuthorizeWanted = true;
      gPortAuthorizeSeq = r.seq;
      answerNow = false;
    }
    break;
  case kNetReqLeave:
    if (!live) status = ENOTCONN;
    else if (stale) status = ESTALE;
    else {
      gPortLeaveWanted = true;
      gPortLeaveSeq = r.seq;
      gPortLeaveReason = r.reason;
      answerNow = false;
    }
    break;
  case kNetReqAuth:
    if (!live || link.txEapol) status = ENOTCONN;
    else if (stale) status = ESTALE;
    else if (!netSaeAuthOffer(gSaePortAuth, r.auth, r.seq)) status = EBUSY;
    else answerNow = false;
    break;
  case kNetReqLinkQuery:
    gPortLinkWanted = true;
    answerNow = false;
    break;
  default:
    ++gCtlBadMessages;
    status = r.error ? r.error : EINVAL;
    break;
  }
  netWipeRequest(r);
  netdetail::wipe(buffer, sizeof buffer);   // a key's bytes do not stay in it
  IOLockUnlock(gPortLock);
  // EAPOL_TX is answered only when it was refused (a client sends four of them per handshake)
  if (answerNow && !(r.kind == kNetReqEapol && status == 0)) portResult(r.seq, r.type, status, 0, link.generation);
  workKick();
  return 0;
}

void portRegister()
{
  gPortLock = IOLockAlloc();
  if (!gPortLock) return;
  kern_ctl_reg reg;
  bzero(&reg, sizeof reg);
  strlcpy(reg.ctl_name, SM8750_WIFI_8021X_CONTROL, sizeof reg.ctl_name);
  reg.ctl_flags = CTL_FLAG_PRIVILEGED;
  reg.ctl_recvsize = 64 * 1024;   // a burst of EAPOL frames and LINK messages waits there for the client
  reg.ctl_sendsize = 8 * 1024;
  reg.ctl_connect = portConnect;
  reg.ctl_disconnect = portDisconnect;
  reg.ctl_send = portSend;
  const errno_t rc = ctl_register(&reg, &gCtlRef);
  gCtlRegistered = rc == 0;
  note("level 8: the 802.1X port (the kernel control %s, root only, one client): %s", SM8750_WIFI_8021X_CONTROL,
       gCtlRegistered ? "registered" : "NOT registered");
  if (!gCtlRegistered) note("level 8: ctl_register refused it (%d): the WPA2 handshake has no way in", rc);
}

// ---- en0's side (Sm8750WifiEthernet's threads) ----
void netLinkSnapshot(uint32_t state, bool txEapol, bool txData, uint32_t rateMbps = 0)
{
  IOLockLock(gNetLock);
  gNetLink.state = state;
  gNetLink.txEapol = txEapol;
  gNetLink.txData = txData;
  gNetLink.rateMbps = rateMbps;
  IOLockUnlock(gNetLock);
}

// en0's link, told on the ladder's thread (and once by the attach itself).
void netTellLink(int state)
{
  if (!gNetCallLock) return;
  IOLockLock(gNetCallLock);
  IOLockLock(gNetLock);
  const bool attached = gNetAttached;
  const sm8750_wifi_net_client client = gNetClient;
  const uint32_t rateMbps = state == SM8750_WIFI_LINK_DATA ? gNetLink.rateMbps : 0;
  uint8_t mac[6];
  for (unsigned i = 0; i < 6; ++i) mac[i] = gNetLink.own[i];
  IOLockUnlock(gNetLock);
  if (attached && client.link) client.link(client.ctx, state, mac, rateMbps);
  __atomic_store_n(&gNetToldState, state, __ATOMIC_RELEASE);
  gNetToldAny = true;
  IOLockUnlock(gNetCallLock);
}

}  // namespace

extern "C" int sm8750_wifi_net_attach_queue(const struct sm8750_wifi_net_client *client, sm8750_wifi_queue_handler handler)
{
  if (!client || client->version != SM8750_WIFI_NET_VERSION || !client->input || !client->flush || !client->link) return EINVAL;
  if (!gTxLock || !gNetLock || !gNetCallLock) return ENODEV;
  IOLockLock(gNetCallLock);
  IOLockLock(gNetLock);
  if (gNetAttached) {
    IOLockUnlock(gNetLock);
    IOLockUnlock(gNetCallLock);
    return EBUSY;
  }
  gQueueHandler = handler;
  gNetClient = *client;
  gNetAttached = true;
  const int state = gNetLink.txData ? SM8750_WIFI_LINK_DATA
                    : (gNetLink.enterprise && gNetLink.eapReady && gNetLink.txEapol) ? SM8750_WIFI_LINK_EAP
                                                                                     : SM8750_WIFI_LINK_DOWN;
  const uint32_t rateMbps = state == SM8750_WIFI_LINK_DATA ? gNetLink.rateMbps : 0;
  uint8_t mac[6];
  for (unsigned i = 0; i < 6; ++i) mac[i] = gNetLink.own[i];
  IOLockUnlock(gNetLock);
  client->link(client->ctx, state, mac, rateMbps);
  __atomic_store_n(&gNetToldState, state, __ATOMIC_RELEASE);
  IOLockUnlock(gNetCallLock);
  return 0;
}

extern "C" void sm8750_wifi_net_detach(void *ctx)
{
  if (!gNetLock || !gNetCallLock) return;
  IOLockLock(gNetCallLock);   // no callback runs once this is held
  IOLockLock(gNetLock);
  if (gNetAttached && gNetClient.ctx == ctx) {
    gQueueHandler = nullptr;
    gNetAttached = false;
    gNetClient = sm8750_wifi_net_client{};
  }
  IOLockUnlock(gNetLock);
  IOLockUnlock(gNetCallLock);
}

extern "C" int sm8750_wifi_net_send_mbuf(void *ctx, mbuf_t packet, uint32_t length, int can_retry, uint32_t csum_flags)
{
  if (!ctx || !packet) return EINVAL;
  uint8_t header[kNativeEapolHeaderBytes] = {};
  const uint32_t headerBytes = length < sizeof header ? length : uint32_t(sizeof header);
  if (length < 14 || length > SM8750_WIFI_NET_FRAME_MAX || mbuf_copydata(packet, 0, headerBytes, header) != 0) {
    __atomic_add_fetch(&gNetSendSize, 1u, __ATOMIC_RELAXED);
    return EMSGSIZE;
  }
  if (!gNetLock || !gTxLock) return ENETDOWN;
  IOLockLock(gTxLock);
  IOLockLock(gNetLock);
  const bool allowed = gUserControl.allowed(gUserControl.read()) && gNetAttached && gNetClient.ctx == ctx;
  const NetInterfaceTx tx = allowed ? netInterfaceTx(gNetLink.enterprise, gNetLink.txData, gNetLink.txEapol, header,
                                                     headerBytes, length, gNetLink.own, gNetLink.bssid)
                                    : NetInterfaceTx{};
  IOLockUnlock(gNetLock);
  const NetOffer result = netOffer(gTxQueue, tx.open, tx.traffic, can_retry != 0, length, [&](NetFrame &f) {
    return mbuf_copydata(packet, 0, length, f.bytes) == 0;
  }, csum_flags);
  if (result == NetOffer::queued) wakeTx();
  IOLockUnlock(gTxLock);
  switch (result) {
  case NetOffer::queued: __atomic_add_fetch(&gNetSendOk, 1u, __ATOMIC_RELAXED); return 0;
  case NetOffer::down: __atomic_add_fetch(&gNetSendDown, 1u, __ATOMIC_RELAXED); return ENETDOWN;
  case NetOffer::full: __atomic_add_fetch(&gNetSendFull, 1u, __ATOMIC_RELAXED); return ENOBUFS;
  case NetOffer::retry: return EAGAIN;
  case NetOffer::badFrame: __atomic_add_fetch(&gNetSendSize, 1u, __ATOMIC_RELAXED); return EMSGSIZE;
  }
  return EINVAL;
}

extern "C" void sm8750_wifi_enterprise_observe(uint32_t link_generation, uint64_t owner_id)
{
  if (!gPortLock || !link_generation || !owner_id) return;
  IOLockLock(gPortLock);
  if (netEnterprisePmkObserve(gEntPmk, link_generation, owner_id) && !gEntPmk.pending)
    __atomic_store_n(&gEntPmkPending, 0u, __ATOMIC_RELEASE);
  IOLockUnlock(gPortLock);
}

extern "C" int sm8750_wifi_enterprise_set_pmk(uint32_t link_generation, uint64_t owner_id,
                                              const uint8_t *pmk, uint32_t pmk_len)
{
  if (!gPortLock || !gNetLock || !gTxLock) return ENODEV;
  if (!owner_id || (pmk && pmk_len != SM8750_WIFI_8021X_PMK_BYTES) || (!pmk && pmk_len != 0)) return EINVAL;
  uint32_t armJoinGen = 0;
  bool wake = false;
  int err = 0;
  IOLockLock(gPortLock);
  IOLockLock(gNetLock);
  const NetLink link = gNetLink;
  IOLockUnlock(gNetLock);
  const bool live = gUserControl.allowed(gUserControl.read()) &&
                    link.state != SM8750_WIFI_8021X_STATE_IDLE && link.enterprise;
  if (!pmk) {
    if (!live) {
      if (gEntPmk.generation && gEntPmk.boundOwner == owner_id) {
        netdetail::wipe(reinterpret_cast<volatile uint8_t *>(gEntPmk.pmk), sizeof gEntPmk.pmk);
        gEntPmk.pending = false;
        ++gEntPmk.rev;
        __atomic_store_n(&gEntPmkPending, 0u, __ATOMIC_RELEASE);
      }
      err = 0;
    } else {
      const NetPmkResult r = netEnterprisePmkClear(gEntPmk, link_generation, owner_id);
      if (r == NetPmkResult::ok) __atomic_store_n(&gEntPmkPending, 0u, __ATOMIC_RELEASE);
      err = r == NetPmkResult::ok ? 0 : r == NetPmkResult::stale ? ESTALE : EINVAL;
    }
  } else if (!live) {
    err = ENOTCONN;
  } else if (gKeys.completionUncertain) {
    err = EIO;
  } else {
    const NetPmkResult r = netEnterprisePmkSet(gEntPmk, link_generation, owner_id, pmk, pmk_len);
    if (r == NetPmkResult::ok) {
      if (gCtlUnit != 0) {
        __atomic_store_n(&gEntPmkPending, 1u, __ATOMIC_RELEASE);
        wake = true;
      }
      if (link.state == SM8750_WIFI_8021X_STATE_ASSOCIATED) armJoinGen = link.joinGeneration;
    } else {
      err = r == NetPmkResult::notConnected ? ENOTCONN : r == NetPmkResult::stale ? ESTALE : EINVAL;
    }
  }
  IOLockUnlock(gPortLock);
  if (wake) workKick();
  if (armJoinGen && gProfileLock) {
    IOLockLock(gProfileLock);
    gJoinRequest.armFourWay(armJoinGen, nowMs());
    IOLockUnlock(gProfileLock);
  }
  return err;
}

namespace {

void netRegister()
{
  gNetLock = IOLockAlloc();
  gNetCallLock = IOLockAlloc();
  gTxLock = IOLockAlloc();
}

// ============================================================== AWDL radio bridge (Sm8750WifiRadio.h)
// All WMI/HTT/TCL hardware operations stay on Sm8750Wifi's ladder thread. External callers (Sm8750Wifi80211
// and Sm8750AirLink) enqueue bounded mailbox items under leaf lock gAwdlTxLock and kick the thread.
// Lock order: gAwdlCallLock (callback serialization) -> {gAwdlTxLock, gTxLock} (disjoint leaf locks).
constexpr uint32_t kAwdlInboxDataCap = 16;

struct AwdlInbox {
  bool configPending = false;
  sm8750_wifi_awdl_config config{};
  bool tmplPending = false;
  uint8_t tmpl[SM8750_WIFI_AWDL_MAX_TEMPLATE] = {};
  uint32_t tmplLen = 0;
  uint32_t tmplIntervalMs = kAwdlDefaultSyncIntervalMs;
  bool mifPending = false;
  uint8_t mif[SM8750_WIFI_AWDL_MAX_TEMPLATE] = {};
  uint32_t mifLen = 0;
  uint32_t mifIntervalMs = kAwdlDefaultSyncIntervalMs;
  AwdlPeerCmd peerQ[kAwdlPeerCmdQueueCap];
  uint32_t peerHead = 0, peerCount = 0;
  AwdlActionItem actionQ[kAwdlActionQueueCap];
  uint32_t actionHead = 0, actionCount = 0;
  AwdlDataItem dataQ[kAwdlInboxDataCap];
  uint32_t dataHead = 0, dataCount = 0;
  uint32_t inboxDataDrop = 0;
  bool radioReadySnap = false;
  uint8_t staMacSnap[6] = {};
};

IOLock *gAirLinkCreateLock;
sm8750_wifi_airlink_create_fn gAirLinkCreateFn;
void *gAirLinkCreateCtx;

IOLock *gAwdlCallLock;
IOLock *gAwdlTxLock;
bool gAwdlAttached;
sm8750_wifi_awdl_ops gAwdlOps;
void *gAwdlCtx;
WifiAwdlBridge *gAwdlBridge;
AwdlInbox *gAwdlInbox;
bool gAwdlDmaFailed;   // this radio pass could not give AWDL its DMA
uint64_t gAwdlLastPropMs;
uint32_t gAwdlLastPropState = 0xffffffffu;

void awdlRegister()
{
  if (!gAirLinkCreateLock) gAirLinkCreateLock = IOLockAlloc();
  if (!gAwdlCallLock) gAwdlCallLock = IOLockAlloc();
  if (!gAwdlTxLock) gAwdlTxLock = IOLockAlloc();
  if (!gAwdlBridge) {
    void *mem = IOMallocZeroData(sizeof(WifiAwdlBridge));
    if (mem) gAwdlBridge = ::new (mem) WifiAwdlBridge();
  }
  if (!gAwdlInbox) {
    void *mem = IOMallocZeroData(sizeof(AwdlInbox));
    if (mem) gAwdlInbox = ::new (mem) AwdlInbox();
  }
}

int awdlIoSendWmi(void *, const uint8_t *buf, uint32_t len)
{
  // Never starve STA (en0) control WMI when only 1 HTC credit remains and STA has a command queued.
  if (gSta.outLength && gLink.endpoint > 0 && gLink.endpoint < int(kHtcEndpoints) &&
      gLink.htc.ep[gLink.endpoint].credits <= 1) {
    return 0;
  }
  return linkSendWmi(gLink, buf, len);
}

void awdlIoChannelChanged(void *, uint32_t freqMhz, uint8_t ch, uint8_t bwMhz)
{
  if (!gAwdlCallLock) return;
  IOLockLock(gAwdlCallLock);
  if (gAwdlAttached && gAwdlOps.channel_changed) gAwdlOps.channel_changed(gAwdlCtx, freqMhz, ch, bwMhz);
  IOLockUnlock(gAwdlCallLock);
}

void awdlIoPeerState(void *, const uint8_t mac[6], bool active)
{
  if (!gAwdlCallLock) return;
  IOLockLock(gAwdlCallLock);
  if (gAwdlAttached && gAwdlOps.peer_state) gAwdlOps.peer_state(gAwdlCtx, mac, active ? 1 : 0);
  IOLockUnlock(gAwdlCallLock);
}

void awdlIoRxAction(void *, const sm8750_wifi_awdl_rx_action *meta, const uint8_t *frame, uint32_t len)
{
  if (!gAwdlCallLock) return;
  IOLockLock(gAwdlCallLock);
  if (gAwdlAttached && gAwdlOps.rx_action) gAwdlOps.rx_action(gAwdlCtx, meta, frame, len);
  IOLockUnlock(gAwdlCallLock);
}

void awdlIoRxData(void *, const sm8750_wifi_awdl_rx_data *meta, const uint8_t *payload, uint32_t len)
{
  if (!gAwdlCallLock) return;
  IOLockLock(gAwdlCallLock);
  if (gAwdlAttached && gAwdlOps.rx_data) gAwdlOps.rx_data(gAwdlCtx, meta, payload, len);
  IOLockUnlock(gAwdlCallLock);
}

bool awdlIoSetRxFilter(void *, uint32_t radio, bool awdlRx)
{
  if (!gL8.on || !gL8.selectionSent || radio >= kRxRadios) return false;
  uint8_t m[kHttRxSelectionWords * 4];
  const uint32_t n = httBuildRxSelection(m, sizeof m, radio, awdlRx);
  return n && linkSendHtt(gLink, m, n) == 1;
}

AwdlBridgeIo awdlBridgeIo()
{
  AwdlBridgeIo io;
  io.sendWmi = awdlIoSendWmi;
  io.onChannelChanged = awdlIoChannelChanged;
  io.onPeerState = awdlIoPeerState;
  io.onRxAction = awdlIoRxAction;
  io.onRxData = awdlIoRxData;
  io.setRxFilter = awdlIoSetRxFilter;
  return io;
}

__attribute__((noinline)) bool awdlWmiEvent(uint32_t id, const uint8_t *payload, uint32_t length, uint64_t now)
{
  if (!gAwdlBridge) return false;
  const AwdlBridgeIo io = awdlBridgeIo();
  return gAwdlBridge->onWmiEvent(id, payload, length, nowUs(), &io, now);
}

__attribute__((noinline)) void awdlDrainInbox()
{
  if (!gAwdlBridge || !gAwdlInbox || !gAwdlTxLock) return;
  IOLockLock(gAwdlTxLock);
  if (gAwdlInbox->configPending) {
    gAwdlBridge->setDesiredConfig(gAwdlInbox->config);
    gAwdlInbox->configPending = false;
  }
  if (gAwdlInbox->tmplPending) {
    gAwdlBridge->setSyncTemplate(gAwdlInbox->tmpl, gAwdlInbox->tmplLen, gAwdlInbox->tmplIntervalMs);
    gAwdlInbox->tmplPending = false;
  }
  if (gAwdlInbox->mifPending) {
    gAwdlBridge->setMifTemplate(gAwdlInbox->mif, gAwdlInbox->mifLen, gAwdlInbox->mifIntervalMs);
    gAwdlInbox->mifPending = false;
  }
  while (gAwdlInbox->peerCount > 0) {
    const AwdlPeerCmd &c = gAwdlInbox->peerQ[gAwdlInbox->peerHead];
    if (!gAwdlBridge->enqueuePeerCmd(c.add, c.mac, c.flags)) break;
    gAwdlInbox->peerHead = (gAwdlInbox->peerHead + 1) % kAwdlPeerCmdQueueCap;
    --gAwdlInbox->peerCount;
  }
  while (gAwdlInbox->actionCount > 0) {
    const AwdlActionItem &a = gAwdlInbox->actionQ[gAwdlInbox->actionHead];
    if (!gAwdlBridge->enqueueAction(a.frame, a.length)) break;
    gAwdlInbox->actionHead = (gAwdlInbox->actionHead + 1) % kAwdlActionQueueCap;
    --gAwdlInbox->actionCount;
  }
  while (gAwdlInbox->dataCount > 0) {
    const AwdlDataItem &d = gAwdlInbox->dataQ[gAwdlInbox->dataHead];
    if (!gAwdlBridge->enqueueData(d.dstMac, d.etherType, d.payload, d.length)) break;
    gAwdlInbox->dataHead = (gAwdlInbox->dataHead + 1) % kAwdlInboxDataCap;
    --gAwdlInbox->dataCount;
  }
  if (gAwdlInbox->inboxDataDrop) {
    gAwdlBridge->stats.tx_data_drop += gAwdlInbox->inboxDataDrop;
    gAwdlInbox->inboxDataDrop = 0;
  }
  IOLockUnlock(gAwdlTxLock);
}

__attribute__((noinline)) void awdlPublishProperty(IOService *owner, uint64_t now, bool force)
{
  if (!owner || !gAwdlBridge) return;
  const uint32_t st = uint32_t(gAwdlBridge->state);
  if (gAwdlLastPropState == 0xffffffffu && !awdlInUse()) return;   // no property until AWDL is first used
  const bool stateChanged = (st != gAwdlLastPropState);
  // Throttle periodic IORegistry telemetry updates to 2 s (state transitions always publish immediately).
  if (!force && !stateChanged && now < gAwdlLastPropMs + 2000u) return;
  gAwdlLastPropState = st;
  gAwdlLastPropMs = now;
  const sm8750_wifi_awdl_stats &s = gAwdlBridge->stats;
  char line[448];
  snprintf(line, sizeof line,
           "state=%u.%u up=%u type=%u freq=%u st=%u peers=%u tsf=%u rx_act=%u tx_act=%u/%u(to=%u,st=%u) rx_data=%u(snap=%u,amsdu=%u) tx_data=%u/%u(ok=%u,er=%u,rt=%u,fw=%u,r=%#x) td=%u rxf=%#x dp=rxd:%u/reo:%u/err:%u/rxe:%u ed=%u/%u/%u(c=%u/%u,p=%u,e=%u,d=%u,l=%u,i13=%#x,fc=%#x) lr=%u/%u reo_rx=%u",
           st, unsigned(gAwdlBridge->subStep), s.vdev_up, s.vdev_type, s.freq_mhz, s.last_start_status, s.peers_active,
           s.hw_tsf_seen, s.rx_action, s.tx_action_ok, s.tx_action_err, s.tx_action_timeout, s.last_tx_act_status,
           s.rx_data, s.rx_rfc1042_stripped, gAwdlBridge->rxAmsduSubframes, s.tx_data_ok, s.tx_data_drop,
           s.tx_data_tqm_ok, s.tx_data_tqm_err, gAwdlBridge->txDataRetries, s.tx_data_fw_rel, s.last_tx_data_reason,
           s.teardowns, unsigned(gAwdlBridge->rxFilterMask),
           gDp.st.relBySource[kDpRelSrcRxdma], gDp.st.relBySource[kDpRelSrcReo],
           gHttPlanned ? gHtt.errorsSeen : 0u, gDp.st.rxErrors, gDp.st.errDstDelivered, gDp.st.errDstLinks,
           gDp.st.errDstBufRecycled, gDp.st.errDstCoalesced, gDp.st.errDstCoalesceDrop, gDp.st.lastErrDstPush,
           gDp.st.lastErrDstCode, gDp.st.lastErrDstDecap, gDp.st.lastErrDstLen, gDp.st.lastErrDstInfo13,
           gDp.st.lastErrDstFc, gDp.st.excLinksReturned, gDp.st.excLinkReturnFull, gDp.st.rxEntries);
  owner->setProperty("sm8750-awdl", line);
  // One line for a link that came up or went away; the steps between are in the property.
  if (stateChanged && (gAwdlBridge->state == AwdlState::Running || gAwdlBridge->state == AwdlState::Off)) note("level 8: AWDL %s", line);
}

__attribute__((noinline)) void awdlTurn(IOService *owner, uint64_t now)
{
  if (!gAwdlBridge || !gAwdlInbox || !gAwdlTxLock) return;
  awdlDrainInbox();
  gAwdlBridge->setStationFreq(!stationLinkLive() || !gSta.vdevUp ? 0 : gSta.choice.freq ? gSta.choice.freq : gSta.choice.net.freq);
  // AWDL's DMA comes out of this radio pass's window only once awdl0 asks for the radio: a pass without AirDrop takes none.
  if (gAwdlBridge->desiredEnabled && !gAwdlBridge->dmaReady && !gAwdlDmaFailed && !gAwdlBridge->initDma(gArena)) {
    gAwdlDmaFailed = true;
    note("level 8: AWDL DMA allocation failed (arena %u/%u)", gArena.used, gArena.bytes);
  }
  const AwdlBridgeIo io = awdlBridgeIo();
  gAwdlBridge->step(io, now, nowUs(), gHttPlanned ? &gHtt : nullptr);
  awdlPublishProperty(owner, now, false);
}

__attribute__((noinline)) void awdlRadioUp(IOService *owner, uint32_t chains)
{
  if (!gAwdlBridge || !gAwdlInbox || !gAwdlCallLock || !gAwdlTxLock) return;
  gAwdlDmaFailed = false;
  gAwdlBridge->setRadioReady(true, chains, kWmiPdevIdSoc);
  IOLockLock(gAwdlCallLock);
  IOLockLock(gAwdlTxLock);
  gAwdlInbox->radioReadySnap = true;
  for (unsigned i = 0; i < 6; ++i) gAwdlInbox->staMacSnap[i] = gLink.vdevMac[i];
  const uint8_t mac[6] = {gLink.vdevMac[0], gLink.vdevMac[1], gLink.vdevMac[2],
                          gLink.vdevMac[3], gLink.vdevMac[4], gLink.vdevMac[5]};
  IOLockUnlock(gAwdlTxLock);
  if (gAwdlAttached && gAwdlOps.radio_state) gAwdlOps.radio_state(gAwdlCtx, 1, mac);
  IOLockUnlock(gAwdlCallLock);
  awdlPublishProperty(owner, nowMs(), true);
}

__attribute__((noinline)) void awdlShutdownBounded(IOService *owner, uint32_t maxMs,
                                                    uint32_t stepTimeoutMs = kAwdlStepTimeoutMs)
{
  if (!gAwdlBridge || !gAwdlInbox || !gAwdlCallLock || !gAwdlTxLock) return;
  if (gAwdlBridge->state != AwdlState::Off) {
    // Keep AWDL WMI event delivery active across bounded teardown without touching finished STA state.
    gLink.hook = awdlOnlyHook;
    const uint64_t deadline = nowMs() + maxMs;
    gAwdlBridge->beginShutdown(nowMs(), stepTimeoutMs);
    while (gAwdlBridge->state != AwdlState::Off && nowMs() < deadline) {
      if (gLink.step == kLinkStopped || mhiHealth(gMhiIo, gBoot.bhi).dead()) break;
      const uint32_t seen = gWork.now();
      const uint64_t now = nowMs();
      linkRun(gLink, now);
      if (gDpPlanned && gDp.programmed) {
        dpAwdlRx(gDp, true);
        dpPollEx(gDp, gChipIo, [](DpRxKind, const DpRxMeta &, const uint8_t *, uint32_t) {}, false);
      }
      awdlTurn(owner, now);
      if (gAwdlBridge->state == AwdlState::Off) break;
      linkSleep(seen);
    }
  }
  gAwdlBridge->setRadioReady(false, 0, 0);
  IOLockLock(gAwdlCallLock);
  IOLockLock(gAwdlTxLock);
  gAwdlInbox->radioReadySnap = false;
  IOLockUnlock(gAwdlTxLock);
  static const uint8_t kZeroMac[6] = {};
  if (gAwdlAttached && gAwdlOps.radio_state) gAwdlOps.radio_state(gAwdlCtx, 0, kZeroMac);
  IOLockUnlock(gAwdlCallLock);
  awdlPublishProperty(owner, nowMs(), true);
}

bool awdlInUse()
{
  return gAwdlBridge && (gAwdlBridge->state != AwdlState::Off || gAwdlBridge->desiredEnabled);
}

bool awdlNeedsFastWake()
{
  if (!gAwdlBridge) return false;
  if (gAwdlBridge->needsFastWake()) return true;
  if (gAwdlInbox && gAwdlTxLock) {
    IOLockLock(gAwdlTxLock);
    const bool pending = gAwdlInbox->configPending || gAwdlInbox->tmplPending || gAwdlInbox->mifPending ||
                         gAwdlInbox->peerCount > 0 || gAwdlInbox->actionCount > 0 || gAwdlInbox->dataCount > 0;
    IOLockUnlock(gAwdlTxLock);
    if (pending) return true;
  }
  return false;
}

}  // namespace

extern "C" int sm8750_wifi_airlink_register_create(sm8750_wifi_airlink_create_fn fn, void *ctx)
{
  if (!gAirLinkCreateLock || !fn) return EINVAL;
  IOLockLock(gAirLinkCreateLock);
  if (gAirLinkCreateFn) {
    IOLockUnlock(gAirLinkCreateLock);
    return EBUSY;
  }
  gAirLinkCreateFn = fn;
  gAirLinkCreateCtx = ctx;
  IOLockUnlock(gAirLinkCreateLock);
  return 0;
}

extern "C" void sm8750_wifi_airlink_unregister_create(void *ctx)
{
  if (!gAirLinkCreateLock) return;
  IOLockLock(gAirLinkCreateLock);
  if (gAirLinkCreateCtx == ctx) {
    gAirLinkCreateFn = nullptr;
    gAirLinkCreateCtx = nullptr;
  }
  IOLockUnlock(gAirLinkCreateLock);
}

extern "C" int sm8750_wifi_airlink_available(void)
{
  if (!gAirLinkCreateLock) return 0;
  IOLockLock(gAirLinkCreateLock);
  const int avail = gAirLinkCreateFn != nullptr ? 1 : 0;
  IOLockUnlock(gAirLinkCreateLock);
  return avail;
}

extern "C" int sm8750_wifi_airlink_request_create(const char *parent, const uint8_t mac[6], uint32_t role)
{
  if (!gAirLinkCreateLock || !parent || !mac) return ENODEV;
  IOLockLock(gAirLinkCreateLock);
  const int rc = gAirLinkCreateFn ? gAirLinkCreateFn(gAirLinkCreateCtx, parent, mac, role) : ENODEV;
  IOLockUnlock(gAirLinkCreateLock);
  return rc;
}

extern "C" int sm8750_wifi_awdl_attach(const struct sm8750_wifi_awdl_ops *ops, void *ctx)
{
  if (!gAwdlCallLock || !gAwdlTxLock || !gAwdlInbox || !ops || ops->version != SM8750_WIFI_AWDL_VERSION) return EINVAL;
  IOLockLock(gAwdlCallLock);
  if (gAwdlAttached) {
    IOLockUnlock(gAwdlCallLock);
    return EBUSY;
  }
  gAwdlOps = *ops;
  gAwdlCtx = ctx;
  gAwdlAttached = true;
  IOLockLock(gAwdlTxLock);
  const bool ready = gAwdlInbox->radioReadySnap;
  uint8_t mac[6];
  for (unsigned i = 0; i < 6; ++i) mac[i] = gAwdlInbox->staMacSnap[i];
  IOLockUnlock(gAwdlTxLock);
  if (gAwdlOps.radio_state) gAwdlOps.radio_state(gAwdlCtx, ready ? 1 : 0, mac);
  IOLockUnlock(gAwdlCallLock);
  return 0;
}

extern "C" void sm8750_wifi_awdl_detach(void *ctx)
{
  if (!gAwdlCallLock) return;
  IOLockLock(gAwdlCallLock);
  const bool owned = gAwdlAttached && gAwdlCtx == ctx;
  if (owned) {
    gAwdlAttached = false;
    bzero(&gAwdlOps, sizeof gAwdlOps);
    gAwdlCtx = nullptr;
  }
  IOLockUnlock(gAwdlCallLock);
  if (!owned) return;
  if (gAwdlTxLock && gAwdlInbox) {
    IOLockLock(gAwdlTxLock);
    bzero(&gAwdlInbox->config, sizeof gAwdlInbox->config);
    gAwdlInbox->config.enabled = 0;
    gAwdlInbox->configPending = true;
    IOLockUnlock(gAwdlTxLock);
    workKick();
  }
}

extern "C" int sm8750_wifi_awdl_configure(const struct sm8750_wifi_awdl_config *cfg)
{
  if (!gAwdlTxLock || !gAwdlInbox || !cfg) return EINVAL;
  IOLockLock(gAwdlTxLock);
  gAwdlInbox->config = *cfg;
  gAwdlInbox->configPending = true;
  IOLockUnlock(gAwdlTxLock);
  workKick();
  return 0;
}

extern "C" int sm8750_wifi_awdl_set_sync_template(const uint8_t *frame, uint32_t length, uint32_t interval_ms)
{
  if (!gAwdlTxLock || !gAwdlInbox) return ENODEV;
  if (length && (!frame || length > SM8750_WIFI_AWDL_MAX_TEMPLATE)) return EINVAL;
  IOLockLock(gAwdlTxLock);
  if (length) __builtin_memcpy(gAwdlInbox->tmpl, frame, length);
  gAwdlInbox->tmplLen = length;
  gAwdlInbox->tmplIntervalMs = interval_ms;
  gAwdlInbox->tmplPending = true;
  IOLockUnlock(gAwdlTxLock);
  workKick();
  return 0;
}

extern "C" int sm8750_wifi_awdl_set_mif_template(const uint8_t *frame, uint32_t length, uint32_t interval_ms)
{
  if (!gAwdlTxLock || !gAwdlInbox) return ENODEV;
  if (length && (!frame || length > SM8750_WIFI_AWDL_MAX_TEMPLATE)) return EINVAL;
  IOLockLock(gAwdlTxLock);
  if (length) __builtin_memcpy(gAwdlInbox->mif, frame, length);
  gAwdlInbox->mifLen = length;
  gAwdlInbox->mifIntervalMs = interval_ms;
  gAwdlInbox->mifPending = true;
  IOLockUnlock(gAwdlTxLock);
  workKick();
  return 0;
}

extern "C" int sm8750_wifi_awdl_add_peer(const uint8_t mac[6], uint32_t flags)
{
  if (!gAwdlTxLock || !gAwdlInbox || !mac) return EINVAL;
  IOLockLock(gAwdlTxLock);
  if (gAwdlInbox->peerCount >= kAwdlPeerCmdQueueCap) {
    IOLockUnlock(gAwdlTxLock);
    return ENOBUFS;
  }
  AwdlPeerCmd &c = gAwdlInbox->peerQ[(gAwdlInbox->peerHead + gAwdlInbox->peerCount) % kAwdlPeerCmdQueueCap];
  c.add = true;
  for (unsigned i = 0; i < 6; ++i) c.mac[i] = mac[i];
  c.flags = flags;
  ++gAwdlInbox->peerCount;
  IOLockUnlock(gAwdlTxLock);
  workKick();
  return 0;
}

extern "C" int sm8750_wifi_awdl_send_action(const uint8_t *frame, uint32_t length)
{
  if (!gAwdlTxLock || !gAwdlInbox || !frame || length < 24 || length > SM8750_WIFI_AWDL_MAX_ACTION) return EINVAL;
  IOLockLock(gAwdlTxLock);
  if (gAwdlInbox->actionCount >= kAwdlActionQueueCap) {
    IOLockUnlock(gAwdlTxLock);
    return ENOBUFS;
  }
  AwdlActionItem &a = gAwdlInbox->actionQ[(gAwdlInbox->actionHead + gAwdlInbox->actionCount) % kAwdlActionQueueCap];
  a.length = uint16_t(length);
  __builtin_memcpy(a.frame, frame, length);
  ++gAwdlInbox->actionCount;
  IOLockUnlock(gAwdlTxLock);
  workKick();
  return 0;
}

extern "C" int sm8750_wifi_awdl_send_data(const uint8_t dst_mac[6], uint16_t ether_type, const uint8_t *payload, uint32_t length)
{
  if (!gAwdlTxLock || !gAwdlInbox || !dst_mac || length > SM8750_WIFI_AWDL_MAX_PAYLOAD || (length && !payload)) return EINVAL;
  IOLockLock(gAwdlTxLock);
  if (gAwdlInbox->dataCount >= kAwdlInboxDataCap) {
    ++gAwdlInbox->inboxDataDrop;
    IOLockUnlock(gAwdlTxLock);
    return ENOBUFS;
  }
  AwdlDataItem &d = gAwdlInbox->dataQ[(gAwdlInbox->dataHead + gAwdlInbox->dataCount) % kAwdlInboxDataCap];
  for (unsigned i = 0; i < 6; ++i) d.dstMac[i] = dst_mac[i];
  d.etherType = ether_type;
  d.length = uint16_t(length);
  if (length) __builtin_memcpy(d.payload, payload, length);
  ++gAwdlInbox->dataCount;
  IOLockUnlock(gAwdlTxLock);
  workKick();
  return 0;
}

extern "C" void sm8750_wifi_awdl_get_country(char cc[4])
{
  if (!cc) return;
  char alpha2[3] = {};
  if (sm8750_wifi_country(alpha2, nullptr) == 0 && alpha2[0] && alpha2[1]) {
    cc[0] = alpha2[0];
    cc[1] = alpha2[1];
    cc[2] = '\0';
    cc[3] = '\0';
    return;
  }
  cc[0] = 'X';
  cc[1] = '0';
  cc[2] = '\0';
  cc[3] = '\0';
}

extern "C" int sm8750_wifi_awdl_get_sta_state(struct sm8750_wifi_sta_state *out)
{
  if (!out) return EINVAL;
  bzero(out, sizeof *out);
  struct sm8750_wifi_assoc_snapshot snap{};
  if (sm8750_wifi_assoc_snapshot(&snap) != 0 || !snap.associated) return 0;
  out->associated = 1u;
  out->channel = uint8_t(snap.channel <= 255u ? snap.channel : 0u);
  out->bw_mhz = uint8_t(snap.bandwidth_mhz <= 255u ? snap.bandwidth_mhz : 20u);
  out->ht40_above = snap.ht40_above ? 1u : 0u;
  __builtin_memcpy(out->bssid, snap.bssid, sizeof out->bssid);
  return 0;
}

namespace {

// ---- the ladder's side ----
// The LINK message of the moment.
void portSendProfile(uint32_t generation)
{
  if (!gProfileLock) return;
  sm8750_wifi_8021x_profile p;
  bzero(&p, sizeof p);
  IOLockLock(gProfileLock);
  if (!gProfileSet) {
    IOLockUnlock(gProfileLock);
    return;
  }
  p.version = SM8750_WIFI_8021X_PROFILE_VERSION;
  p.generation = generation;
  p.security = gProfile.security;
  p.ssid_len = gProfile.ssid_len;
  p.psk_len = gProfile.psk_len;
  for (unsigned i = 0; i < sizeof p.ssid; ++i) p.ssid[i] = gProfile.ssid[i];
  for (unsigned i = 0; i < sizeof p.psk; ++i) p.psk[i] = gProfile.psk[i];
  IOLockUnlock(gProfileLock);
  uint8_t m[kNetHdrBytes + sizeof p];
  const uint32_t n = netBuildProfile(m, sizeof m, ++gL8.portSeq, p);
  if (n) portEnqueue(m, n);
  netdetail::wipe(reinterpret_cast<volatile uint8_t *>(&p), sizeof p);
  netdetail::wipe(m, sizeof m);
}

void portSendLink(uint32_t state)
{
  sm8750_wifi_8021x_link l;
  bzero(&l, sizeof l);
  l.version = SM8750_WIFI_8021X_VERSION;
  l.state = state;
  IOLockLock(gNetLock);
  l.generation = gNetLink.generation;
  for (unsigned i = 0; i < 6; ++i) {
    l.own[i] = gNetLink.own[i];
    l.bssid[i] = gNetLink.bssid[i];
  }
  IOLockUnlock(gNetLock);
  l.aid = gSta.aid;
  l.freq = uint16_t(gSta.choice.freq);
  l.security = gSta.saeActive ? Sm8750WifiSecSae
               : gSta.akm == kRsnAkm8021xSha256 ? Sm8750WifiSecWpa2EnterpriseSha256
               : gSta.akm == kRsnAkm8021x ? Sm8750WifiSecWpa2Enterprise
               : gSta.rsn ? Sm8750WifiSecWpa2Psk
                          : Sm8750WifiSecOpen;
  l.pairwise = gSta.rsn ? gSta.pairwise : 0;
  l.group = gSta.rsn ? gSta.groupCipher : 0;
  l.akm = gSta.rsn ? gSta.akm : 0;
  l.reason = gL8.lastReason;
  if (gSta.rsn) {
    const ScanEntry &net = gSta.choice.net;
    l.ap_rsn_len = net.rsnElementLength <= sizeof l.ap_rsn ? net.rsnElementLength : 0;
    for (uint32_t i = 0; i < l.ap_rsn_len; ++i) l.ap_rsn[i] = net.rsnElement[i];
    if (gSta.saeActive && gSta.saeH2e && !net.rsnxeMalformed && net.rsnxeLength &&
        uint32_t(l.ap_rsn_len) + net.rsnxeLength <= sizeof l.ap_rsn) {
      for (uint32_t i = 0; i < net.rsnxeLength; ++i) l.ap_rsn[l.ap_rsn_len + i] = net.rsnxe[i];
      l.ap_rsn_len = uint8_t(l.ap_rsn_len + net.rsnxeLength);
    }
    const uint8_t *pmkid = (gSta.saeActive && gSta.sae.pmkidSet) ? gSta.sae.pmkid : nullptr;
    l.own_rsn_len = uint8_t(netRsnElement(l.own_rsn, sizeof l.own_rsn, gSta.groupCipher, gSta.pairwise, gSta.akm,
                                          staOwnRsnCaps(gSta), pmkid, gSta.saeActive && gSta.saeH2e));
  }
  if (state == SM8750_WIFI_8021X_STATE_ASSOCIATED && !sm8750_wifi_security_is_enterprise(l.security))
    portSendProfile(l.generation);
  uint8_t m[kNetHdrBytes + sizeof l];
  const uint32_t n = netBuildLink(m, sizeof m, ++gL8.portSeq, l);
  if (n) portEnqueue(m, n);
}

void saeArmExchange()
{
  if (!gL8.on || !gNetLock || !gPortLock || !gUserControl.allowed(gUserControl.read())) return;
  gSaeRelayDrained = 0;
  IOLockLock(gNetLock);
  ++gNetLink.generation;
  gL8.saeArmedGeneration = gNetLink.generation;
  for (unsigned i = 0; i < 6; ++i) {
    gNetLink.own[i] = gLink.vdevMac[i];
    gNetLink.bssid[i] = gSta.bssid[i];
  }
  const uint32_t generation = gNetLink.generation;
  IOLockUnlock(gNetLock);
  IOLockLock(gPortLock);
  netSaeAuthReset(gSaePortAuth);
  gPortAuthorizeWanted = gPortLeaveWanted = false;
  IOLockUnlock(gPortLock);
  netLinkSnapshot(SM8750_WIFI_8021X_STATE_ASSOCIATED, false, false);
  gL8.lastState = SM8750_WIFI_8021X_STATE_ASSOCIATED;
  portSendLink(SM8750_WIFI_8021X_STATE_ASSOCIATED);
  note("level 8: WPA3-SAE exchange armed (generation %u, %s)", generation, gSta.saeH2e ? "H2E" : "H&P");
}

void saePortRelayDrain()
{
  if (!gL8.on || !gNetLock || !gPortLock) return;
  if (!gSta.sae.relayId || gSta.sae.relayId == gSaeRelayDrained) return;
  gSaeRelayDrained = gSta.sae.relayId;
  IOLockLock(gPortLock);
  const bool client = gCtlUnit != 0;
  IOLockUnlock(gPortLock);
  if (!client || !gSta.sae.relayBytes) return;
  IOLockLock(gNetLock);
  const uint32_t generation = gNetLink.generation;
  IOLockUnlock(gNetLock);
  static uint8_t m[kNetHdrBytes + sizeof(sm8750_wifi_8021x_auth)];
  const uint32_t n = netBuildAuthRx(m, sizeof m, ++gL8.portSeq, generation, gSta.sae.relayTransaction,
                                    gSta.sae.relayStatus, gSta.sae.relayPayload, gSta.sae.relayBytes);
  if (n) portEnqueue(m, n);
  netdetail::wipe(m, sizeof m);
}

// Why receive buffers came back on the release ring (after boot 10f-c: 1891 after the keys, no frame delivered): by source,
// the receive DMA's and the reorder unit's error codes, group or unicast; and, once, the first releases one by one.
bool gRelRecordsLogged;
void level8Releases(const char *why, bool records)
{
  const DpStats &st = gDp.st;
  char rx[120] = {}, reo[120] = {};
  uint32_t at = 0;
  for (uint32_t c = 0; c < 32 && at + 12 < sizeof rx; ++c)
    if (st.relRxdmaError[c]) at += uint32_t(snprintf(rx + at, sizeof rx - at, "%s%u:%u", at ? " " : "", c, st.relRxdmaError[c]));
  at = 0;
  for (uint32_t c = 0; c < 32 && at + 12 < sizeof reo; ++c)
    if (st.relReoError[c]) at += uint32_t(snprintf(reo + at, sizeof reo - at, "%s%u:%u", at ? " " : "", c, st.relReoError[c]));
  note("level 8 %s: released by TQM %u, RXDMA %u (errors %s), REO %u (errors %s), firmware %u, other %u; group %u unicast %u",
       why, st.relBySource[0], st.relBySource[1], rx[0] ? rx : "none", st.relBySource[2], reo[0] ? reo : "none",
       st.relBySource[3], st.relBySource[4] + st.relBySource[5] + st.relBySource[6] + st.relBySource[7], st.relGroup,
       st.relUnicast);
  if (!records || gRelRecordsLogged || !st.relRecorded) return;
  gRelRecordsLogged = true;
  for (uint32_t i = 0; i < st.relRecorded; ++i) {
    const DpRelRecord &r = st.rel[i];
    note("level 8: release %u: source %u, RXDMA push %u error %u, REO push %u error %u; desc %s errors %#x, %u bytes, type "
         "%#06x, %s",
         i + 1, r.source, r.rxdmaPush, r.rxdmaError, r.reoPush, r.reoError, r.descRead ? "read," : "not read,",
         r.info13 & (kRxDescErrors | kRxDescMcbc | kRxDescNullData), r.length, r.etherType,
         r.groupAddressed ? "group" : "unicast");
  }
}

// Boot 10q: the rates over the interval since the last status (this host's own counts of the data path) and the firmware's device
// counters of its last answer, with the power save's state. Not inlined into level8Status.
__attribute__((noinline)) void level8Rates(uint64_t now, const char *why)
{
  const DpStats &st = gDp.st;
  // (a counter below its last value: the data path began again, a new association or a restart's pass: the window too)
  const bool reset = st.rxBytes < gRates.rxBytes || st.txBytes < gRates.txBytes || st.rxFrames < gRates.rxFrames;
  const uint64_t ms = !reset && gRates.at && now > gRates.at ? now - gRates.at : 0;
  auto kbps = [ms](uint64_t bytes) -> uint32_t { return ms ? uint32_t(bytes * 8 / ms) : 0; };
  if (ms)
    note("level 8 %s: over the last %llu ms: in %u kbit/s (%u frames), out %u kbit/s (%u frames, %u acked, %u not); power "
         "save %s (%u change(s))",
         why, (unsigned long long)ms, kbps(st.rxBytes - gRates.rxBytes), st.rxFrames - gRates.rxFrames,
         kbps(st.txBytes - gRates.txBytes), st.txFrames - gRates.txFrames, st.txAcked - gRates.txAcked,
         st.txNotAcked - gRates.txNotAcked, gPs.applied ? "on" : "off", gPs.changes);
  gRates.at = now;
  gRates.rxBytes = st.rxBytes;
  gRates.txBytes = st.txBytes;
  gRates.rxFrames = st.rxFrames;
  gRates.txFrames = st.txFrames;
  gRates.txAcked = st.txAcked;
  gRates.txNotAcked = st.txNotAcked;
  const VdevCounters &v = gVdevCounters;
  if (v.seen) {
    // (boot 10q: the SNR words are signed, "4294967257" was -39; the firmware answers each request with two events)
    note("level 8 %s: the firmware's device counters (%u event(s) for %u request(s), records of %u bytes): beacons %d dB, data "
         "%d dB, out %u (retries %u, failures %u, not acked %u), in %u (errors %u, discarded %u)",
         why, v.answers, v.asked, v.recordBytes, int32_t(v.beaconSnr), int32_t(v.dataSnr), v.txFrames, v.retries, v.failures,
         v.notAcked, v.rxFrames, v.rxErrors, v.rxDiscards);
    note("level 8 %s: the firmware's device counters: RTS %u failed of %u, the last transmit rate %u, the last beacon %d; "
         "block-ack requests from the access point %u (other block-ack frames %u); the PHY %s",
         why, v.rtsFail, v.rtsFail + v.rtsOk, v.txRate, int(v.beaconRssi), gAddbaRequests, gBaOther, phyKindName(gSta.phy.kind));
    note("level 8 %s: block-ack agreements: this association %u request(s), %u accepted, %u declined, %u "
         "ended by the access point, %u response(s) acknowledged, %u not, %u failed; since the boot %u accepted of %u; the "
         "queue pool %u take(s), %u wrap(s)",
         why, gBa.requests, gBa.accepted, gBa.declined, gBa.ended, gBa.acked,
         gBa.notAcked, gBa.failed, gBa.totalAccepted, gBa.total, gReoPool.takes, gReoPool.wraps);
  } else
    note("level 8 %s: the firmware's device counters: no answer yet (%u asked for)", why, v.asked);
}

// The firmware's device counters asked for (WMI_REQUEST_STATS, the device's kind) on the transport level 8 shares.
__attribute__((noinline)) void level8AskCounters()
{
  WmiWriter w;
  wmiBegin(w, gL8Out, sizeof gL8Out, kWmiCmdRequestStats);
  uint8_t *cmd = wmiStruct(w, kWmiTagRequestStatsCmd, 5);
  if (cmd) {
    wmiPut(cmd, 0, kWmiStatsVdev);
    wmiPut(cmd, 1, gLink.options.vdevId);
    wmiPut(cmd, 4, kWmiPdevIdSoc);
  }
  const uint32_t n = wmiEnd(w);
  if (n && linkSendWmi(gLink, gL8Out, n) == 1) ++gVdevCounters.asked;
}

// Their answer: the fixed structure's counts, then the byte array's records (the radio's first, then the devices'); ours by its
// identifier. The record's size is measured (the bytes after the radio's records over their count) and printed, so that a
// layout other than the 41 words this host reads shows in the log.
bool level8Counters(uint32_t id, const uint8_t *payload, uint32_t length)
{
  if (id != uint32_t(kWmiEvtUpdateStats)) return false;
  uint32_t size = 0, dataSize = 0;
  const uint8_t *fixed = wmiFind(payload, length, kWmiTagStatsEvent, &size);
  const uint8_t *data = wmiFind(payload, length, kWmiTagArrayByte, &dataSize);
  if (!fixed || size < 9 * 4 || !data) return false;
  const uint32_t pdevs = wmiGet(fixed, 1), vdevs = wmiGet(fixed, 2);
  if (!vdevs) return false;   // a radio-only answer is level 6's
  const uint32_t skip = pdevs * kWmiPdevStatsWords * 4;
  if (dataSize < skip) return true;
  VdevCounters &v = gVdevCounters;
  ++v.answers;
  v.recordBytes = (dataSize - skip) / vdevs;
  if (v.recordBytes < kWmiVdevStatsWords * 4) return true;
  for (uint32_t i = 0; i < vdevs; ++i) {
    const uint8_t *r = data + skip + i * v.recordBytes;
    if (wmiGet(r, 0) != gLink.options.vdevId) continue;
    v.seen = true;
    v.beaconSnr = wmiGet(r, 1);
    const int32_t snr = int32_t(v.beaconSnr);
    if (gL8.live && snr && (gLink.caps.db2dbm || snr > 0)) {
      const int32_t dbm = gLink.caps.db2dbm ? snr : snr + kNoiseFloorDbm;
      if (gL8.beacon.update(dbm, gL8.linkUpTold && gSta.authorized) && gArgs.apple80211 && gBgScan == kBgScanOver)
        gBgScan = kBgScanArmed;
    }
    v.dataSnr = wmiGet(r, 2);
    v.txFrames = wmiGet(r, 3) + wmiGet(r, 4) + wmiGet(r, 5) + wmiGet(r, 6);
    v.rxFrames = wmiGet(r, 7);
    v.retries = wmiGet(r, 8) + wmiGet(r, 9) + wmiGet(r, 10) + wmiGet(r, 11);
    v.failures = wmiGet(r, 12) + wmiGet(r, 13) + wmiGet(r, 14) + wmiGet(r, 15);
    v.rtsFail = wmiGet(r, 16);
    v.rtsOk = wmiGet(r, 17);
    v.rxErrors = wmiGet(r, 18);
    v.rxDiscards = wmiGet(r, 19);
    v.notAcked = wmiGet(r, 20);
    v.txRate = wmiGet(r, 21);
    v.beaconRssi = int32_t(wmiGet(r, 31));
  }
  return true;
}

// The station's power save: on once the port is open, off while AWDL shares the radio; level 7 turns it off at every join, so a
// new association starts from off. One command per turn.
__attribute__((noinline)) void psTurn()
{
  if (gPs.generation != gNetLink.generation) {
    gPs.generation = gNetLink.generation;
    gPs.applied = 0;
    gPs.step = 0;
  }
  const bool awdlActive = gAwdlBridge && gAwdlBridge->state != AwdlState::Off;
  const uint32_t want = awdlActive ? 0u : 1u;
  if (want == gPs.applied) {
    if (!want) gPs.step = 0;
    if (gPs.step == 0) return;
  }
  WmiWriter w;
  uint32_t n = 0;
  if (want && gPs.step == 0)
    n = assocBuildVdevSetParam(w, gL8Out, sizeof gL8Out, gLink.options.vdevId, kWmiVdevParamDtimPolicy, kWmiDtimPolicyStick);
  else if (want && gPs.step == 1)
    n = assocBuildStaPsParam(w, gL8Out, sizeof gL8Out, gLink.options.vdevId, kWmiStaPsParamInactivityTime, kPsIdleMs);
  else
    n = assocBuildPowersaveMode(w, gL8Out, sizeof gL8Out, gLink.options.vdevId, want ? kWmiStaPsOn : kWmiStaPsOff);
  const int rc = n ? linkSendWmi(gLink, gL8Out, n) : -1;
  if (rc == 0) return;   // the transport is busy: the next turn
  if (rc < 0) {
    note("level 8: power save %s: the command could not be sent (it stays %s)", want ? "on" : "off", gPs.applied ? "on" : "off");
    gPs.step = 0;
    gPs.applied = want;   // not tried again until the next change
    return;
  }
  if (want && gPs.step < 2) {
    ++gPs.step;   // the DTIM policy and the inactivity time first, then the mode
    return;
  }
  gPs.step = 0;
  gPs.applied = want;
  ++gPs.changes;
  note("level 8: power save %s (the station's mode %u%s), association generation %u, change %u (%s)",
       want ? "on" : "off", want, want ? ", dozing after the inactivity time" : "", gPs.generation, gPs.changes,
       awdlActive ? "AWDL active" : "AWDL off");
}

// The counters, in lines short enough for the console (boot 10e: the console and the kernel log cut a line at about 250
// bytes, and the release, exception and refill counts of the old two-line form never came out).
void level8Status(uint64_t now, const char *why)
{
  const DpStats &st = gDp.st;
  uint32_t queued = 0, full = 0, sent = 0, dropped = 0;
  IOLockLock(gTxLock);
  queued = netQueueCount(gTxQueue);
  full = gTxQueue.full;
  sent = gTxQueue.sent;
  dropped = gTxQueue.dropped;
  IOLockUnlock(gTxLock);
  IOLockLock(gPortLock);
  const uint32_t unit = gCtlUnit, connects = gCtlConnects, bad = gCtlBadMessages;
  IOLockUnlock(gPortLock);
  note("level 8 %s (%llu ms after the association): received %u entries, %u frames (%llu bytes), %u EAPOL (to the port %u, "
       "no client %u), to en0 %u (%u dropped, link down)",
       why, (unsigned long long)(gL8.associatedAt ? now - gL8.associatedAt : 0), st.rxEntries, st.rxFrames,
       (unsigned long long)st.rxBytes, st.rxEapol, gL8.eapolToPort, gL8.eapolDropped, gL8.toEn0, gL8.en0Dropped);
  note("level 8 %s: not delivered: not done %u, errors %u (last %#x), null data %u, multi-buffer %u, not Ethernet %u, "
       "bad cookie %u, link descriptors %u",
       why, st.rxNotDone, st.rxErrors, st.lastErrors, st.rxNullData, st.rxMulti, st.rxNotEthernet, st.rxBadCookie, st.rxLinkDesc);
  note("level 8 %s: posted again %u (%u no room); released %u (%u delivered: no queue; %u posted again, %u not ours); "
       "exceptions %u (push %u, error %u); refill tail %u",
       why, st.rxRecycled, st.rxRecycleFull, st.relEntries, st.relDelivered, st.relRecycled, st.relOther, st.excEntries,
       st.lastPushReason, st.lastErrorCode, gHtt.refillTaken);
  note("level 8 %s: Sm8750WifiRxRecycleV1 exceptions %u: link descriptors %u (returned %u, full %u, foreign %u), "
       "buffers posted again %u, not ours %u",
       why, st.excEntries, st.excLinks, st.excLinksReturned, st.excLinkReturnFull, st.excLinkForeign, st.excBufRecycled,
       st.excBufOther);
  note("level 8 %s: sent %u frames (%llu bytes, %u EAPOL); completions %u (acked %u, not %u, last reason %u, firmware %u, "
       "other %u, bad cookie %u)",
       why, st.txFrames, (unsigned long long)st.txBytes, st.txEapol, st.txCompletions, st.txAcked, st.txNotAcked,
       st.lastTxReason, st.txFwReleased, st.txOtherRelease, st.txBadCookie);
  note("level 8 %s: held back: not ready %u, no buffer %u, ring full %u; queue %u waiting, %u sent, %u dropped, %u full",
       why, st.txNotReady, st.txNoBuffer, st.txRingFull, queued, sent, dropped, full);
  note("level 8 %s: en0's sends: %u queued, refused %u (link down), %u (queue full), %u (size)", why,
       __atomic_load_n(&gNetSendOk, __ATOMIC_RELAXED), __atomic_load_n(&gNetSendDown, __ATOMIC_RELAXED),
       __atomic_load_n(&gNetSendFull, __ATOMIC_RELAXED), __atomic_load_n(&gNetSendSize, __ATOMIC_RELAXED));
  level8Releases(why, false);
  note("level 8 %s: the port: %s (%u connect(s), %u bad), %u message(s) out (%u failed); keys: %u sent, %u installed, %u "
       "refused, %u unanswered",
       why, unit ? "a client" : "no client", connects, bad, gL8.portOut, gL8.portOutFailed, gL8.keyCommands, gKeys.installed,
       gKeys.refused, gL8.keyTimeouts);
  level8Rates(now, why);
}

// Where every ring's two sides stand (after boot 10e, whose firmware died 236 ms after the association with nothing in our
// rings): the hardware's pointer (in host memory) against ours, in entries, for the data path's rings and the data interface's.
void level8Pointers(uint64_t now, const char *why)
{
  auto at = [](const CeRing &r) -> uint32_t {
    const uint32_t size = r.entries * r.words;
    return (r.theirs && size) ? (*r.theirs % size) / r.words : 0xffffu;
  };
  auto hat = [](const HttRing &r, bool head) -> uint32_t {
    const volatile uint32_t *p = head ? r.head : r.tail;
    return (p && r.entryWords && r.entries) ? (*p / r.entryWords) % r.entries : 0xffffu;
  };
  note("level 8 rings %s (+%llu ms): REO2SW1 %u/%u, REO2SW0 %u/%u, WBM2SW3 %u/%u, WBM2SW0 %u/%u, TCL %u/%u (hardware/ours)",
       why, (unsigned long long)(gL8.associatedAt ? now - gL8.associatedAt : 0), at(gDp.reo), gDp.reo.ours, at(gDp.reoExc),
       gDp.reoExc.ours, at(gDp.rel3), gDp.rel3.ours, at(gDp.txComp), gDp.txComp.ours, at(gDp.tcl), gDp.tcl.ours);
  note("level 8 rings %s: refill head %u tail %u; radio rings head %u, %u; errors head %u tail %u; status tails %u, %u",
       why, hat(gHtt.ring[kHttRefill], true), hat(gHtt.ring[kHttRefill], false), hat(gHtt.ring[kHttMacBuf0], true),
       hat(gHtt.ring[kHttMacBuf1], true), hat(gHtt.ring[kHttErrDst], true), hat(gHtt.ring[kHttErrDst], false),
       hat(gHtt.ring[kHttStatus0], false), hat(gHtt.ring[kHttStatus1], false));
}

// Before the join: the receive ring selection for both radio buffer rings (the TLVs where WifiHw.h has them, data frames to
// the host). Sent on the data interface's endpoint; a turn without a transport buffer tries again.
void level8Begin(uint64_t now)
{
  renew(gL8);
  gL8.on = gDpPlanned && gDp.programmed;
  gL8.lastStatus = now;
  if (!gL8.on) {
    note("level 8: not run: the window had no room for the data path's rings");
    return;
  }
  note("level 8: the rings: transmit %u, its completions %u, received %u, exceptions %u, released %u, idle link %u (%u link "
       "descriptors), %u transmit buffers; %u register writes; cookie conversion %s (%#x, %#x)",
       kDpTclEntries, kDpTxCompEntries, kDpReoEntries, kDpReoExcEntries, kDpRelEntries, kDpIdleEntries, gDp.linkDescs, kDpTxBuffers,
       gDp.writes, dpCookieConversionOn(gDp) ? "ON (something set it up)" : "off", gDp.reoCookieCfg, gDp.wbmCookieConvert);
}

void level8Selection()
{
  if (gL8.selectionSent || gL8.selectionTries > 200) return;
  ++gL8.selectionTries;
  while (gL8.selections < kRxRadios) {
    uint8_t m[kHttRxSelectionWords * 4];
    const uint32_t n = httBuildRxSelection(m, sizeof m, gL8.selections);
    const int rc = n ? linkSendHtt(gLink, m, n) : -1;
    if (rc != 1) {
      if (rc < 0) {
        note("level 8: the receive ring selection for radio ring %u was refused by the transport: data frames may not reach "
             "the host", gL8.selections);
        gL8.selectionSent = true;
      }
      return;
    }
    ++gL8.selections;
  }
  gL8.selectionSent = true;
  note("level 8: the receive ring selection sent for both radio buffer rings (data frames to the host, the descriptor's "
       "TLVs at 0, 140 and 264, the frame at %u)", kRxDescBytes);
}

template <class Batch>
void level8NativeInput(Batch &batch, const uint8_t *frame, uint32_t length)
{
  if (batch.deliver(frame, length, 0)) ++gL8.toEn0;
  else ++gL8.en0Dropped;
  batch.flush();
}

// EAPOLController can pass an already bound NDRV socket to eapolclient. Its first wireless GET
// may follow reception (EAPOLSocket.c:1217-1223). Only key submission requires the verified GET.
template <class Batch>
void level8EarlyInput(Batch &batch)
{
  auto &early = gL8.earlyEap;
  if (!early.length) return;
  if (!gL8.live || !stationLinkLive() || !staEnterpriseActive(gSta) || gSta.authorized || !gProfileLock) {
    early.clear();
    return;
  }
  if (!gL8.txUp || !gDp.txReady || __atomic_load_n(&gNetToldState, __ATOMIC_ACQUIRE) != SM8750_WIFI_LINK_EAP) return;
  const bool listening = netQueueAction(SM8750_WIFI_RX_EAP_LISTENER) != 0;
  // A new SET20 can leave the old station live until the next turn. Commit the handoff against
  // the same selection and client observation, releasing both locks before en0 takes its call lock.
  IOLockLock(gPortLock);
  IOLockLock(gProfileLock);
  uint32_t length = 0;
  const bool observed = gEntPmk.boundOwner != 0;
  if (gUserControl.allowed(gUserControl.read()) && gJoinRequest.consumed && !gJoinRequest.terminal &&
      gJoinRequest.generation == gStaProfileGeneration)
    length = early.take(gEntPmk, gStaProfileGeneration, gSta.bssid, gLink.vdevMac, listening);
  else
    early.clear();
  IOLockUnlock(gProfileLock);
  IOLockUnlock(gPortLock);
  if (!length) {
    if (!early.length) note("Sm8750WifiEapRxV2: early Request invalidated (listener %u, owner %u)",
                            unsigned(listening), unsigned(observed));
    return;
  }
  const uint32_t before = gL8.toEn0;
  level8NativeInput(batch, early.bytes, length);
  netdetail::wipe(early.bytes, length);
  note("Sm8750WifiEapRxV2: NDRV registered, early Request to en0 %u (owner %u)",
       unsigned(gL8.toEn0 != before), unsigned(observed));
}

// One received frame: EAPOL to the port, everything else batched to en0 (while its link is up).
template <class Batch>
void level8Deliver(uint32_t kind, const uint8_t *frame, uint32_t length, uint32_t csumValid, uint64_t now, Batch &batch)
{
  stackMark();
  if (!gL8.firstRxAt) {
    gL8.firstRxAt = now;
    note("level 8: the first frame of the data path: %u bytes, %s, %llu ms after the association", length,
         kind == kDpRxEapol ? "EAPOL" : "Ethernet", (unsigned long long)(gL8.associatedAt ? now - gL8.associatedAt : 0));
  }
  if (kind == kDpRxEapol) {
    // Flush queued Ethernet frames and release gNetCallLock before taking gPortLock or enqueueing to the 802.1X socket.
    batch.flush();
    bool fromAp = true;
    for (unsigned i = 0; i < 6; ++i) fromAp = fromAp && frame[6 + i] == gSta.bssid[i];
    if (!fromAp) ++gL8.eapolNotFromAp;
    const uint8_t *pdu = frame + 14;
    const uint32_t pduLength = length - 14;
    const EapolKind k = netEapolKind(pdu, pduLength);
    const bool enterprise = staEnterpriseActive(gSta);
    const int toldState = __atomic_load_n(&gNetToldState, __ATOMIC_ACQUIRE);
    const bool privateHandshake = !enterprise || (gL8.live && fromAp && pduLength >= 4 && k.type == kEapolTypeKey);
    if (k.message < 7) ++gL8.eapolMsg[k.message];
    if (!gL8.firstEapolAt) gL8.firstEapolAt = now;
    IOLockLock(gPortLock);
    const bool client = gCtlUnit != 0;
    const auto native = enterprise && gL8.live && gUserControl.allowed(gUserControl.read())
        ? gL8.earlyEap.receive(frame, length, toldState, gEntPmk, gStaProfileGeneration, gSta.bssid, gLink.vdevMac)
        : NetEapRx::ignore;
    IOLockUnlock(gPortLock);
    const bool toPort = client && privateHandshake && pduLength <= SM8750_WIFI_8021X_EAPOL_MAX;
    if (gL8.eapolLogged < 24 || k.message == 5) {   // a group key's first message always: whether it came is the question
      ++gL8.eapolLogged;
      note("level 8: EAPOL frame %u %s: %u bytes (PDU %u), %s (descriptor %u, key information %#x, key data %u bytes), "
           "%llu ms after the association; %s",
           gDp.st.rxEapol, fromAp ? "from the access point" : "NOT from the access point", length, pduLength,
           netEapolMessageName(k.message), k.descriptor, k.keyInfo, k.keyDataLength,
           (unsigned long long)(gL8.associatedAt ? now - gL8.associatedAt : 0),
           native == NetEapRx::direct ? "handed to en0 for native 802.1X"
                     : native == NetEapRx::held ? "held for native 802.1X"
                     : toPort ? "handed to the 802.1X port"
                     : !privateHandshake ? "ignored"
                                         : "no 802.1X client is connected: counted only");
      deferPhase();
    }
    if (native != NetEapRx::ignore) {
      if (native == NetEapRx::direct) level8NativeInput(batch, frame, length);
      return;
    }
    if (toPort) {
      static uint8_t m[kNetHdrBytes + sizeof(sm8750_wifi_8021x_eapol) + SM8750_WIFI_8021X_EAPOL_MAX];
      IOLockLock(gNetLock);
      const uint32_t generation = gNetLink.generation;
      IOLockUnlock(gNetLock);
      const uint32_t n = netBuildEapolRx(m, sizeof m, ++gL8.portSeq, generation, frame + 6, pdu, pduLength);
      if (n) {
        portEnqueue(m, n);
        ++gL8.eapolToPort;
      }
    } else if (privateHandshake) {
      ++gL8.eapolDropped;
    }
    return;
  }
  if (__atomic_load_n(&gNetToldState, __ATOMIC_ACQUIRE) != SM8750_WIFI_LINK_DATA) {
    ++gL8.en0Dropped;
    return;
  }
  if (batch.deliver(frame, length, csumValid)) ++gL8.toEn0;
  else ++gL8.en0Dropped;
}

// The association's state, as the join machine has it, into the data path, en0 and the port.
void level8Follow(uint64_t now)
{
  const auto request = joinRequest();
  const uint32_t result = request.result(now);
  const bool matchesRequest = request.generation == gStaProfileGeneration && request.consumed && result <= 1;
  // Live from the association's answer on: the access point sends message 1 of the handshake right after it, before the
  // peer's association and the station's up have gone out, and the port must have the association's generation by then. The
  // transmit side waits for the station's up (a frame before it is the firmware's to drop): EAPOL_TX frames wait in the queue.
  const bool live = matchesRequest && gUserControl.allowed(gUserControl.read()) && stationLinkLive();
  const bool up = live && gSta.vdevUp;
  if (live && !gL8.live) {
    gL8.earlyEap.clear();
    gL8.beacon.reset();
    gL8.live = true;
    gL8.associatedAt = now;
    const bool enterprise = staEnterpriseActive(gSta);
    const uint8_t authType = gSta.saeActive ? SM8750_WIFI_AUTH_WPA3_SAE
                             : gSta.akm == kRsnAkm8021xSha256 ? SM8750_WIFI_AUTH_WPA2_ENTERPRISE_SHA256
                             : gSta.akm == kRsnAkm8021x ? SM8750_WIFI_AUTH_WPA2_ENTERPRISE
                             : gSta.akm == kRsnAkmPskSha256 ? SM8750_WIFI_AUTH_WPA2_PSK_SHA256
                             : gSta.rsn ? SM8750_WIFI_AUTH_WPA2_PSK
                                        : SM8750_WIFI_AUTH_OPEN;
    const uint8_t ssidLen = gSta.choice.net.ssidLength <= SM8750_WIFI_ASSOC_SSID_MAX
                                ? uint8_t(gSta.choice.net.ssidLength)
                                : uint8_t(SM8750_WIFI_ASSOC_SSID_MAX);
    IOLockLock(gNetLock);
    gNetLink.generation = staAssociationGeneration(gL8.saeArmedGeneration, gNetLink.generation);
    gNetLink.joinGeneration = gStaProfileGeneration;
    gNetLink.enterprise = enterprise;
    gNetLink.eapReady = false;
    gNetLink.authType = authType;
    gNetLink.ssidLength = ssidLen;
    for (unsigned i = 0; i < SM8750_WIFI_ASSOC_SSID_MAX; ++i)
      gNetLink.ssid[i] = i < ssidLen ? gSta.choice.net.ssidRaw[i] : 0;
    gL8.saeArmedGeneration = 0;
    for (unsigned i = 0; i < 6; ++i) {
      gNetLink.own[i] = gLink.vdevMac[i];
      gNetLink.bssid[i] = gDp.bssid[i] = gSta.bssid[i];
    }
    const uint32_t generation = gNetLink.generation;
    IOLockUnlock(gNetLock);
    IOLockLock(gPortLock);
    netKeysReset(gKeys);
    netSaeAuthReset(gSaePortAuth);
    netEnterprisePmkReset(gEntPmk, enterprise ? generation : 0u);
    __atomic_store_n(&gEntPmkPending, 0u, __ATOMIC_RELEASE);
    gPortAuthorizeWanted = gPortLeaveWanted = false;
    IOLockUnlock(gPortLock);
    netLinkSnapshot(SM8750_WIFI_8021X_STATE_ASSOCIATED, true, false);
    note("level 8: the association is live for the data path (generation %u, AID %u): %s", generation, gSta.aid,
         enterprise ? "enterprise 802.1X: EAPOL-EAP on en0 until eapolclient supplies PMK and four-way authorizes"
         : gSta.rsn ? "the port is closed until the 802.1X client authorizes it (the four-way handshake)"
                    : "an open network: the port opens once the station is up");
    gL8.lastState = SM8750_WIFI_8021X_STATE_ASSOCIATED;
    portSendLink(SM8750_WIFI_8021X_STATE_ASSOCIATED);
    level8Pointers(now, "at the association");
    gL8.nextPointers = now + 50;
    deferPhase();
  }
  if (up && !gL8.txUp) {
    gL8.txUp = true;
    const HttPeerMap *peer = httPeerMapOf(gHtt, gLink.options.vdevId, gSta.bssid);
    dpTxSetupPeer(gDp, gChipIo, gLink.options.vdevId, kDpPdevSingle, peer);
    if (staEnterpriseActive(gSta) && !gSta.authorized) {
      if (gProfileLock) {
        IOLockLock(gProfileLock);
        gJoinRequest.enterEnterpriseEap(gStaProfileGeneration);
        IOLockUnlock(gProfileLock);
      }
      netTellLink(SM8750_WIFI_LINK_EAP);
      IOLockLock(gNetLock);
      gNetLink.eapReady = true;
      IOLockUnlock(gNetLock);
    }
    note("level 8: the station is up %llu ms after the association: the transmit side %s (bank %#x, search index %s)",
         (unsigned long long)(now - gL8.associatedAt), gDp.txReady ? "ready" : "NOT ready", kDpBankStation,
         peer && peer->hasSearch ? "from the peer map" : "0: the peer map carried none");
    deferPhase();
  }
  if (up && gSta.authorized && result == 1 && !gL8.linkUpTold) {
    gL8.earlyEap.clear();
    gL8.linkUpTold = true;
    gL8.authorizedAt = now;
    gL8.disconnectGraceUntil = 0;
    gL8.disconnectGraceLogged = false;
    netLinkSnapshot(SM8750_WIFI_8021X_STATE_AUTHORIZED, true, gDp.txReady, phyMetrics(gSta.phy, gSta.choice.net).rateMbps);
    netTellLink(SM8750_WIFI_LINK_DATA);
    gL8.lastState = SM8750_WIFI_8021X_STATE_AUTHORIZED;
    portSendLink(SM8750_WIFI_8021X_STATE_AUTHORIZED);
    if (staEnterpriseActive(gSta) && gLevel7Owner) gLevel7Owner->messageClients(kIOMessageServicePropertyChange);
    note("level 8: the port is open: en0's link is up%s", gNetAttached ? "" : " (en0 is not attached yet: it is told when it is)");
    deferPhase();
  }
  if (gL8.live && !live) {
    // A just-authorized port can receive the AP's teardown indication in the
    // same scheduler turn as the final key completion.  Keep the public link
    // stable for a short, bounded grace window so airportd/configd do not
    // cancel DHCP on that transient edge; data TX is stopped immediately.
    if (gUserControl.allowed(gUserControl.read()) && gL8.linkUpTold && !staEnterpriseActive(gSta) &&
        !gL8.disconnectGraceUntil && sm8750_wifi_post_join_disconnect_grace(now, gL8.authorizedAt)) {
      gL8.disconnectGraceUntil = now + SM8750_WIFI_POST_JOIN_DISCONNECT_GRACE_MS;
      if (!gL8.disconnectGraceLogged) {
        gL8.disconnectGraceLogged = true;
        note("level 8: post-join disconnect grace %u ms (the port was authorized %llu ms ago); data TX stopped, link teardown deferred",
             SM8750_WIFI_POST_JOIN_DISCONNECT_GRACE_MS,
             (unsigned long long)(now - gL8.authorizedAt));
      }
      dpTxStop(gDp);
      gL8.txUp = false;
      IOLockLock(gTxLock);
      const bool resume = gTxQueue.stalled;
      netQueueClear(gTxQueue);
      IOLockUnlock(gTxLock);
      if (resume) netQueueAction(SM8750_WIFI_TX_RESUME);
      return;
    }
    if (gUserControl.allowed(gUserControl.read()) && gL8.disconnectGraceUntil && now < gL8.disconnectGraceUntil) return;
    if (gL8.earlyEap.length) note("Sm8750WifiEapRxV2: association ended with early Request pending");
    gL8.earlyEap.clear();
    gL8.live = false;
    gL8.txUp = false;
    gL8.linkUpTold = false;
    gL8.lastReason = uint16_t(gSta.disconnectReason);
    dpTxStop(gDp);
    IOLockLock(gNetLock);
    gNetLink.state = SM8750_WIFI_8021X_STATE_IDLE;
    gNetLink.txEapol = false;
    gNetLink.txData = false;
    gNetLink.enterprise = false;
    gNetLink.eapReady = false;
    gNetLink.authType = SM8750_WIFI_AUTH_OPEN;
    gNetLink.ssidLength = 0;
    for (unsigned i = 0; i < SM8750_WIFI_ASSOC_SSID_MAX; ++i) gNetLink.ssid[i] = 0;
    gNetLink.joinGeneration = 0;
    gNetLink.rateMbps = 0;
    IOLockUnlock(gNetLock);
    if (__atomic_load_n(&gNetToldState, __ATOMIC_ACQUIRE) != SM8750_WIFI_LINK_DOWN) netTellLink(SM8750_WIFI_LINK_DOWN);
    IOLockLock(gTxLock);
    netQueueClear(gTxQueue);
    IOLockUnlock(gTxLock);
    IOLockLock(gPortLock);
    netKeysReset(gKeys);
    netSaeAuthReset(gSaePortAuth);
    netEnterprisePmkReset(gEntPmk, 0u);
    __atomic_store_n(&gEntPmkPending, 0u, __ATOMIC_RELEASE);
    gPortAuthorizeWanted = gPortLeaveWanted = false;
    IOLockUnlock(gPortLock);
    gL8.lastState = SM8750_WIFI_8021X_STATE_IDLE;
    portSendLink(SM8750_WIFI_8021X_STATE_IDLE);
    level8Status(now, "at the association's end");
  }
  const bool saePreAssoc = gUserControl.allowed(gUserControl.read()) && gSta.saeActive &&
                           (gSta.step == kStaAuth || gSta.step == kStaAssoc);
  if (!live && !gL8.live && gL8.saeArmedGeneration && !saePreAssoc) {
    gL8.saeArmedGeneration = 0;
    gSaeRelayDrained = 0;
    gL8.lastReason = uint16_t(gSta.disconnectReason);
    netLinkSnapshot(SM8750_WIFI_8021X_STATE_IDLE, false, false);
    IOLockLock(gPortLock);
    netSaeAuthReset(gSaePortAuth);
    gPortAuthorizeWanted = gPortLeaveWanted = false;
    IOLockUnlock(gPortLock);
    gL8.lastState = SM8750_WIFI_8021X_STATE_IDLE;
    portSendLink(SM8750_WIFI_8021X_STATE_IDLE);
  }
}

// Push any pending native 802.1X PMK over the privileged control socket before dpPoll()
// delivers EAPOL-Key M1 on the same turn. Always flushes a pending LINK first so the
// supplicant observes LINK(ASSOCIATED) before PMK.
void level8PushEnterprisePmk()
{
  if (!gPortLock || !gNetLock) return;
  if (!gL8.live || !staEnterpriseActive(gSta)) {
    if (__atomic_load_n(&gEntPmkPending, __ATOMIC_ACQUIRE))
      __atomic_store_n(&gEntPmkPending, 0u, __ATOMIC_RELEASE);
    return;
  }
  IOLockLock(gPortLock);
  const bool connected = gCtlUnit != 0;
  const bool pending = gEntPmk.pending;
  const bool linkWanted = connected && pending && gPortLinkWanted;
  if (linkWanted) gPortLinkWanted = false;
  if (!connected || !pending) __atomic_store_n(&gEntPmkPending, 0u, __ATOMIC_RELEASE);
  IOLockUnlock(gPortLock);
  if (!connected || !pending) return;
  if (linkWanted) portSendLink(gL8.lastState);
  IOLockLock(gNetLock);
  const uint32_t generation = gNetLink.generation;
  IOLockUnlock(gNetLock);
  uint8_t pmk[SM8750_WIFI_8021X_PMK_BYTES] = {};
  uint32_t rev = 0;
  bool taken = false;
  IOLockLock(gPortLock);
  if (gCtlUnit != 0 && !gPortLinkWanted) {
    taken = netEnterprisePmkTake(gEntPmk, generation, pmk);
    rev = gEntPmk.rev;
  }
  __atomic_store_n(&gEntPmkPending, (gCtlUnit != 0 && gEntPmk.pending) ? 1u : 0u, __ATOMIC_RELEASE);
  IOLockUnlock(gPortLock);
  if (!taken) {
    netdetail::wipe(pmk, sizeof pmk);
    return;
  }
  uint8_t m[kNetHdrBytes + sizeof(sm8750_wifi_8021x_pmk)];
  const uint32_t n = netBuildPmk(m, sizeof m, ++gL8.portSeq, generation, pmk);
  const bool sent = n && portEnqueue(m, n);
  netdetail::wipe(m, sizeof m);
  if (sent) {
    netdetail::wipe(pmk, sizeof pmk);
    note("level 8: enterprise PMK handed to 802.1X port (generation %u, rev %u)", generation, rev);
    return;
  }
  IOLockLock(gPortLock);
  if (gL8.live && gEntPmk.generation == generation && gEntPmk.rev == rev && !gEntPmk.pending) {
    netdetail::copy(gEntPmk.pmk, pmk, SM8750_WIFI_8021X_PMK_BYTES);
    gEntPmk.pending = true;
    gEntPmk.delivered = false;
  }
  __atomic_store_n(&gEntPmkPending, gEntPmk.pending ? 1u : 0u, __ATOMIC_RELEASE);   // again at the next step (turnMoves)
  IOLockUnlock(gPortLock);
  netdetail::wipe(pmk, sizeof pmk);
  note("level 8: enterprise PMK enqueue deferred (generation %u, rev %u)", generation, rev);
}

// The port's requests: a key (one at a time, the pairwise one first), the authorization, the leave; and its answers out.
void level8Requests(uint64_t now)
{
  // the answers queued by the client's thread or by this one
  for (;;) {
    IOLockLock(gPortLock);
    if (gPortResultTail == gPortResultHead) {
      IOLockUnlock(gPortLock);
      break;
    }
    const PortResult r = gPortResult[gPortResultTail];
    gPortResultTail = (gPortResultTail + 1) % kPortResults;
    IOLockUnlock(gPortLock);
    uint8_t m[kNetHdrBytes + sizeof(sm8750_wifi_8021x_result)];
    const uint32_t n = netBuildResult(m, sizeof m, r.seq, r.request, r.status, r.detail, r.generation);
    if (n) portEnqueue(m, n);
  }
  IOLockLock(gPortLock);
  const bool linkWanted = gPortLinkWanted;
  gPortLinkWanted = false;
  IOLockUnlock(gPortLock);
  if (linkWanted) portSendLink(gL8.lastState);
  if (!gUserControl.allowed(gUserControl.read())) return;
  IOLockLock(gNetLock);
  const uint32_t generation = gNetLink.generation;
  IOLockUnlock(gNetLock);
  // Pre-association WPA3-SAE AUTH_TX and LEAVE must be drained before gL8.txUp becomes true.
  if (!gSta.outLength) {
    sm8750_wifi_8021x_auth auth = {};
    uint32_t authSeq = 0;
    IOLockLock(gPortLock);
    const bool haveAuth = netSaeAuthTake(gSaePortAuth, auth, authSeq);
    IOLockUnlock(gPortLock);
    if (haveAuth) {
      int status = 0;
      if (!gSta.saeActive || gSta.step != kStaAuth) status = ENOTCONN;
      else if (auth.generation != generation) status = ESTALE;
      else {
        const uint32_t d = stadetail::staSaePortAuth(
            gSta, auth.transaction, auth.status, auth.payload, auth.payload_len,
            auth.pmkid_len ? auth.pmkid : nullptr, now);
        status = (d == uint32_t(kSaePortSend) || d == uint32_t(kSaePortVerdict)) ? 0
                 : d == uint32_t(kSaePortBusy) ? EBUSY : EINVAL;
      }
      netdetail::wipe(reinterpret_cast<volatile uint8_t *>(&auth), sizeof auth);
      portResult(authSeq, SM8750_WIFI_8021X_AUTH_TX, status, 0, generation);
      if (gSta.outLength) return;
    }
  }
  if (!gL8.txUp && gL8.saeArmedGeneration) {
    IOLockLock(gPortLock);
    const bool saeLeave = gPortLeaveWanted;
    const uint32_t saeLeaveSeq = gPortLeaveSeq;
    const uint16_t saeLeaveReason = gPortLeaveReason;
    if (saeLeave) gPortLeaveWanted = false;
    IOLockUnlock(gPortLock);
    if (saeLeave) {
      note("level 8: the 802.1X client aborted SAE (reason %u): the join is taken down", saeLeaveReason);
      staStop(gSta, now);
      portResult(saeLeaveSeq, SM8750_WIFI_8021X_LEAVE, 0, 0, generation);
    }
  }
  if (!gL8.txUp || gSta.outLength) return;   // keys and the authorization once the station is up; the join's own command first
  // a key's completion, or its time running out
  bool keyInFlight = false;
  uint64_t keyInFlightAt = 0;
  IOLockLock(gPortLock);
  keyInFlight = gKeys.inFlight;
  keyInFlightAt = gKeys.inFlightAt;
  IOLockUnlock(gPortLock);
  if (keyInFlight && (gL8.keyAnswered || now > keyInFlightAt + 2000)) {
    const bool answered = gL8.keyAnswered;
    const bool ok = answered && gL8.key.status == 0;
    gL8.keyAnswered = false;
    IOLockLock(gPortLock);
    const bool group = gKeys.inFlightGroup;
    const uint32_t seq = netKeysDone(gKeys, ok, !answered);
    const bool uncertain = gKeys.completionUncertain;
    IOLockUnlock(gPortLock);
    if (!answered) ++gL8.keyTimeouts;
    if (ok) staKeyInstalled(gSta, group);
    note("level 8: the %s key: %s", group ? "group" : "pairwise",
         ok ? "installed"
            : answered ? "refused by the firmware"
                       : "not answered within 2 s (firmware key state uncertain; restarting radio after teardown)");
    if (seq)
      portResult(seq, SM8750_WIFI_8021X_KEY, ok ? 0 : answered ? EIO : ETIMEDOUT, answered ? gL8.key.status : 0, generation);
    if (uncertain) {
      staStop(gSta, now);
      return;
    }
  }
  // host-software IGTK (ath12k/mac.c:6258-6260: keyidx 4/5 are never sent to WCN7860 firmware)
  {
    sm8750_wifi_8021x_key igtk = {};
    uint32_t igtkSeq = 0;
    bool igtkReject = false, igtkTake = false;
    IOLockLock(gPortLock);
    if (gKeys.igtkWaiting) {
      if (!staPmfActive(gSta)) igtkReject = netKeysRejectIgtk(gKeys, igtkSeq);
      else if (gKeys.pairwiseDone) igtkTake = netKeysTakeIgtk(gKeys, igtk, igtkSeq);
    }
    IOLockUnlock(gPortLock);
    if (igtkReject) {
      note("level 8: the IGTK was refused (association has no PMF)");
      if (igtkSeq) portResult(igtkSeq, SM8750_WIFI_8021X_KEY, EINVAL, 0, generation);
    } else if (igtkTake) {
      const uint8_t igtkIndex = igtk.index;
      const bool armed = staPmfArm(gSta, igtkIndex, igtk.key, igtk.rsc);
      netdetail::wipe(reinterpret_cast<volatile uint8_t *>(&igtk), sizeof igtk);
      IOLockLock(gPortLock);
      netKeysIgtkDone(gKeys, armed);
      IOLockUnlock(gPortLock);
      note("level 8: the IGTK (index %u, BIP-CMAC-128): %s (host software)", igtkIndex, armed ? "installed" : "refused");
      if (igtkSeq) portResult(igtkSeq, SM8750_WIFI_8021X_KEY, armed ? 0 : EINVAL, 0, generation);
    }
  }
  // the next firmware key
  IOLockLock(gPortLock);
  uint32_t sameSeq = 0;
  if (netKeysConsumeSamePairwise(gKeys, sameSeq)) {
    IOLockUnlock(gPortLock);
    if (sameSeq) portResult(sameSeq, SM8750_WIFI_8021X_KEY, 0, 0, generation);
    return;
  }
  uint32_t seq = 0;
  const sm8750_wifi_8021x_key *next = netKeysNext(gKeys, &seq);
  if (next) {
    KeyInstall k;
    k.vdevId = gLink.options.vdevId;
    k.index = next->index;
    k.group = next->group != 0;
    k.cipher = next->cipher == kRsnCipherTkip ? kWmiCipherTkip : kWmiCipherCcmp;
    for (unsigned i = 0; i < 6; ++i) k.peer[i] = gSta.bssid[i];
    // A TKIP group key comes as the GTK KDE carries it: the key, the authenticator's transmit Michael key, its receive one.
    // The firmware takes the station's view (its transmit Michael key, then its receive one), so the two halves change
    // places, as a station's supplicant does before it hands a TKIP group key to its driver (boot 10f-c: group frames all
    // released after an unswapped TKIP group key).
    static uint8_t keyBytes[32];
    for (unsigned i = 0; i < sizeof keyBytes; ++i) keyBytes[i] = i < next->key_len ? next->key[i] : 0;
    if (k.cipher == kWmiCipherTkip && next->key_len == 32)
      for (unsigned i = 0; i < 8; ++i) {
        keyBytes[16 + i] = next->key[24 + i];
        keyBytes[24 + i] = next->key[16 + i];
      }
    k.key = keyBytes;
    k.keyBytes = next->key_len;
    k.rsc = next->rsc & 0xffffffffffffull;
    WmiWriter w;
    const uint32_t n = assocBuildInstallKey(w, gL8Out, sizeof gL8Out, k);
    const int rc = n ? linkSendWmi(gLink, gL8Out, n) : -1;
    netdetail::wipe(gL8Out, sizeof gL8Out);   // the key's bytes do not stay in our buffers
    netdetail::wipe(keyBytes, sizeof keyBytes);
    if (rc == 1) {
      const bool group = k.group;
      netKeysSent(gKeys, group, now, k.vdevId, k.peer);
      IOLockUnlock(gPortLock);
      ++gL8.keyCommands;
      gL8.keyAnswered = false;
      note("level 8: the %s key sent to the firmware (index %u, %u bytes, %s)", group ? "group" : "pairwise", k.index,
           k.keyBytes, k.cipher == kWmiCipherTkip ? "TKIP" : "CCMP-128");
      return;
    }
    IOLockUnlock(gPortLock);
    if (rc < 0) note("level 8: the key's command could not be built or sent");
    return;
  }
  const bool needIgtk = staPmfActive(gSta);
  const bool keysReady = netKeysReady(gKeys, needIgtk);
  const bool keysBusy = !gKeys.completionUncertain &&
                        (gKeys.inFlight || gKeys.pairwiseWaiting || (gKeys.groupWaiting && gKeys.pairwiseDone) ||
                         (gKeys.igtkWaiting && (!needIgtk || gKeys.pairwiseDone)));
  const bool authorize = gPortAuthorizeWanted && keysReady;
  const bool authorizeFail = gPortAuthorizeWanted && !keysReady && !keysBusy;
  const int authorizeErr = (gKeys.keyFailed || gKeys.completionUncertain) ? EIO : EINVAL;
  const uint32_t authorizeSeq = gPortAuthorizeSeq;
  if (authorizeFail) gPortAuthorizeWanted = false;
  const bool leave = gPortLeaveWanted;
  const uint32_t leaveSeq = gPortLeaveSeq;
  const uint16_t leaveReason = gPortLeaveReason;
  IOLockUnlock(gPortLock);
  if (authorizeFail) {
    note("level 8: the 802.1X client authorization was refused (%s)",
         authorizeErr == EIO ? "a key failed to install" : "required keys are not installed");
    portResult(authorizeSeq, SM8750_WIFI_8021X_AUTHORIZE, authorizeErr, 0, generation);
    return;
  }
  if (authorize) {
    if (gSta.authorized) {
      IOLockLock(gPortLock);
      gPortAuthorizeWanted = false;
      IOLockUnlock(gPortLock);
      if (staEnterpriseActive(gSta) && gLevel7Owner) gLevel7Owner->messageClients(kIOMessageServicePropertyChange);
      portResult(authorizeSeq, SM8750_WIFI_8021X_AUTHORIZE, 0, 0, generation);
    } else {
      WmiWriter w;
      const uint8_t *peer = gSta.bssid;
      const uint32_t n = assocBuildPeerSetParam(w, gL8Out, sizeof gL8Out, gLink.options.vdevId, peer, kWmiPeerParamAuthorize, 1);
      const int rc = n ? linkSendWmi(gLink, gL8Out, n) : -1;
      if (rc != 0) {
        IOLockLock(gPortLock);
        gPortAuthorizeWanted = false;
        IOLockUnlock(gPortLock);
        if (rc == 1) gSta.authorized = true;
        note("level 8: the 802.1X client authorized the port: %s", rc == 1 ? "the peer is authorized" : "the command failed");
        portResult(authorizeSeq, SM8750_WIFI_8021X_AUTHORIZE, rc == 1 ? 0 : EIO, 0, generation);
      }
    }
    return;
  }
  if (leave) {
    IOLockLock(gPortLock);
    gPortLeaveWanted = false;
    IOLockUnlock(gPortLock);
    note("level 8: the 802.1X client gave up (reason %u): the association is taken down", leaveReason);
    staStop(gSta, now);
    portResult(leaveSeq, SM8750_WIFI_8021X_LEAVE, 0, 0, generation);
  }
}

// The frames waiting to go out: EAPOL ones once associated, the rest once the port is open. Frames the hardware has no room for
// stay queued: the completions that make room come with an interrupt.
void level8Transmit()
{
  // Reap completed TX cookies before taking gTxLock so PCIe MMIO never runs under gTxLock.
  if (gDp.freeTx == kDpTxBuffers) dpReapTx(gDp, gChipIo);
  // Stage frames into the TCL ring in memory under one gTxLock hold, then ring the doorbell once outside gTxLock.
  // One slice can fill up to kDpTxBuffers; re-enter the worker loop between slices so RX and WMI control get a turn.
  bool staged = false;
  IOLockLock(gTxLock);
  netDrain(kDpTxBuffers, [&] {
    const NetFrame *f = netQueuePeek(gTxQueue);
    if (!f) return TxStep::empty;
    if (f->traffic == NetTraffic::handshake && !gDp.txReady && gL8.live) return TxStep::blocked;
    const bool allowNativeEap = f->traffic == NetTraffic::nativeEap && gL8.live && staEnterpriseActive(gSta);
    const bool allowFrame = f->traffic == NetTraffic::handshake || allowNativeEap || gSta.authorized;
    if (!gDp.txReady || !allowFrame) {
      netQueuePop(gTxQueue, false);
      return TxStep::advanced;
    }
    if (dpStageTx(gDp, f->bytes, f->length, f->csumFlags)) {
      staged = true;
      netQueuePop(gTxQueue, true);
      return TxStep::advanced;
    }
    return TxStep::blocked;
  });
  const bool resume = netQueueResume(gTxQueue);
  IOLockUnlock(gTxLock);
  if (staged) dpFlushTx(gDp, gChipIo);
  if (resume) netQueueAction(SM8750_WIFI_TX_RESUME);
}

// What a turn of level 7's loops can move. The machines read each other's state in the loop's order, so a turn that moved any of
// it is followed by another before the thread sleeps.
uint64_t turnMark()
{
  const DpStats &dp = gDp.st;
  const uint32_t state[] = {
      gCe.sent, gCe.received, gCe.completions,
      dp.rxEntries, dp.excEntries, dp.relEntries, dp.errDstEntries, dp.txCompletions, dp.txFrames,
      uint32_t(gSta.step), gSta.outLength, uint32_t(gSta.disconnect), gSta.vdevUp, gSta.authorized,
      uint32_t(gLink.step), uint32_t(gLink.countryState), uint32_t(gLink.countryResult), gLink.regAccepted, gLink.regApplied, gRegPublished,
      gCountryServing, uint32_t(gBgScan), gNameScan.kind, gNameScan.sent, gUserControl.applied, gPs.applied, gPs.step,
      gL8.live, gL8.txUp, gL8.linkUpTold, gPortResultHead,
      gAwdlBridge ? uint32_t(gAwdlBridge->state) : 0u, gAwdlBridge ? uint32_t(gAwdlBridge->subStep) : 0u};
  uint64_t mark = 14695981039346656037ull;   // FNV-1a over the words
  for (const uint32_t v : state) mark = (mark ^ v) * 1099511628211ull;
  return mark;
}

// A machine between two steps of its own: the join and its teardown, a country on its way through the firmware, a key for the
// 802.1X client that its socket had no room for, an EAP request kept until eapolclient listens. And AWDL while it is on: its
// frames come over a ring ath12k gives no interrupt (WifiHtt.h kHttErrDst), and its windows follow the clock.
bool turnMoves()
{
  const bool joining = gSta.step != kStaIdle && gSta.step != kStaProfileWait && gSta.step != kStaAssociated && !staFinished(gSta);
  return joining || gSta.outLength || gSta.saQuery.active || gLink.countryState != kCountryIdle || __atomic_load_n(&gEntPmkPending, __ATOMIC_ACQUIRE) ||
         gL8.earlyEap.length || dpWaitsForRoom(gDp) || awdlNeedsFastWake();
}

// The end of a turn of level 7's loops; `seen` and `mark` are from its beginning, `until` is the caller's own deadline.
void turnSleep(uint32_t seen, uint64_t mark, uint64_t until = 0)
{
  if (turnMark() != mark) return;
  uint32_t ms = turnMoves() ? kStepMs : kSleepMaxMs;
  const uint64_t now = nowMs();
  const uint64_t dues[] = {until, gL8.disconnectGraceUntil};
  for (const uint64_t due : dues)
    if (due > now && due - now < ms) ms = uint32_t(due - now);
  workSleep(seen, ms, [] { return cePending(gCe) || (gL8.on && dpTrafficPending(gDp)); });
}

// One turn of level 8 on the ladder's thread.
void level8Turn(uint64_t now)
{
  if (!gL8.on) return;
  stackMark();
  level8Selection();
  level8Follow(now);   // the association's answer of this turn first: message 1 may be in the same turn's frames
  level8PushEnterprisePmk();   // flush pending native 802.1X PMK before dpPoll() delivers EAPOL-Key M1
  const uint32_t groupRead = gDp.st.groupRead, groupMissed = gDp.st.groupMissed;
  {
    bool attached = false;
    sm8750_wifi_net_client client = {};
    NetRxBatch batch(
        [&] {
          if (!gNetCallLock) return false;
          IOLockLock(gNetCallLock);
          IOLockLock(gNetLock);
          attached = gNetAttached;
          client = gNetClient;
          IOLockUnlock(gNetLock);
          return true;
        },
        [&](const uint8_t *frame, uint32_t length, uint32_t csumValid) {
          if (!attached || !client.input) return false;
          client.input(client.ctx, frame, length, csumValid);
          return true;
        },
        [&](bool hadFrames) {
          if (hadFrames && attached && client.flush) client.flush(client.ctx);
          attached = false;
          client = sm8750_wifi_net_client{};
          IOLockUnlock(gNetCallLock);
        });
    level8EarlyInput(batch);
    // AWDL's receive (the MD/MO selection on or being taken back) puts en0 behind dpAllowEn0Frame; otherwise the station's
    // data path alone.
    const bool awdlRx = gAwdlBridge && gAwdlBridge->rxActive();
    const bool strictEn0 = awdlRx || (gAwdlBridge && gAwdlBridge->rxFilterDirty());
    dpAwdlRx(gDp, strictEn0);
    if (strictEn0) {
      const AwdlBridgeIo aio = awdlBridgeIo();
      dpPollEx(
          gDp, gChipIo,
          [&](DpRxKind kind, const DpRxMeta &meta, const uint8_t *frame, uint32_t length) {
            if (gAwdlBridge->onRxData(aio, meta, frame, length)) return;
            if (dpAllowEn0Frame(kind, meta, gL8.live, gSta.rsn, gSta.bssid, gLink.vdevMac, true))
              level8Deliver(kind, frame, length, meta.csumValid, now, batch);
          },
          awdlRx);
    } else {
      dpPoll(gDp, gChipIo, [&](uint32_t kind, const uint8_t *frame, uint32_t length, uint32_t csumValid) {
        level8Deliver(kind, frame, length, csumValid, now, batch);
      });
    }
  }
  staGroupFrames(gSta, gDp.st.groupRead - groupRead, gDp.st.groupMissed - groupMissed, gDp.st.groupMissedKey, now);
  level8Follow(now);
  level8Requests(now);
  awdlTurn(gLevel7Owner, now);
  level8Transmit();
  if (gL8.live && gL8.nextPointers && now >= gL8.nextPointers) {
    level8Pointers(now, "after the association");
    gL8.nextPointers = now - gL8.associatedAt < 1000 ? now + 50 : now - gL8.associatedAt < 10000 ? now + 1000 : 0;
  }
  if (gL8.live && !gRelRecordsLogged && gDp.st.relRecorded >= kDpRelRecords) level8Releases("after 16 releases", true);
  if (gL8.live && gSta.authorized) psTurn();
  if (gArgs.l8status && gL8.live && now >= gL8.lastStatus + gArgs.l8status) {
    gL8.lastStatus = now;
    level8Status(now, "while associated");
  }
  if (gL8.live && now >= gL8.nextCounters) {
    gL8.nextCounters = now + kCountersMs;
    level8AskCounters();
  }
}

void level8End(IOService *owner, uint64_t now)
{
  if (!gL8.on) return;
  reportStack("level 8 ends");
  if (gL8.live || gL8.saeArmedGeneration) {
    if (gL8.earlyEap.length) note("Sm8750WifiEapRxV2: association ended with early Request pending");
    gL8.earlyEap.clear();
    gL8.live = false;
    gL8.txUp = false;
    gL8.saeArmedGeneration = 0;
    gSaeRelayDrained = 0;
    dpTxStop(gDp);
    IOLockLock(gNetLock);
    gNetLink.state = SM8750_WIFI_8021X_STATE_IDLE;
    gNetLink.txEapol = false;
    gNetLink.txData = false;
    gNetLink.enterprise = false;
    gNetLink.eapReady = false;
    gNetLink.authType = SM8750_WIFI_AUTH_OPEN;
    gNetLink.ssidLength = 0;
    for (unsigned i = 0; i < SM8750_WIFI_ASSOC_SSID_MAX; ++i) gNetLink.ssid[i] = 0;
    gNetLink.joinGeneration = 0;
    gNetLink.rateMbps = 0;
    IOLockUnlock(gNetLock);
    if (__atomic_load_n(&gNetToldState, __ATOMIC_ACQUIRE) != SM8750_WIFI_LINK_DOWN) netTellLink(SM8750_WIFI_LINK_DOWN);
    gL8.lastState = SM8750_WIFI_8021X_STATE_IDLE;
    portSendLink(SM8750_WIFI_8021X_STATE_IDLE);
  }
  IOLockLock(gTxLock);
  netQueueClear(gTxQueue);
  IOLockUnlock(gTxLock);
  IOLockLock(gPortLock);
  netKeysReset(gKeys);
  netSaeAuthReset(gSaePortAuth);
  netEnterprisePmkReset(gEntPmk, 0u);
  __atomic_store_n(&gEntPmkPending, 0u, __ATOMIC_RELEASE);
  IOLockUnlock(gPortLock);
  level8Pointers(now, "at its end");
  level8Status(now, "at its end");
  level8Releases("at its end", true);
  note("level 8: EAPOL by message: four-way 1 %u, 2 %u, 3 %u, 4 %u; group 1 %u, 2 %u; other %u; not from the access point %u; "
       "the first frame %llu ms and the first EAPOL frame %llu ms after the association",
       gL8.eapolMsg[1], gL8.eapolMsg[2], gL8.eapolMsg[3], gL8.eapolMsg[4], gL8.eapolMsg[5], gL8.eapolMsg[6], gL8.eapolMsg[0],
       gL8.eapolNotFromAp,
       (unsigned long long)(gL8.firstRxAt && gL8.associatedAt ? gL8.firstRxAt - gL8.associatedAt : 0),
       (unsigned long long)(gL8.firstEapolAt && gL8.associatedAt ? gL8.firstEapolAt - gL8.associatedAt : 0));
  char state[200];
  snprintf(state, sizeof state, "rx %u eapol %u (m1 %u m3 %u) tx %u acked %u keys %u authorized %u", gDp.st.rxFrames,
           gDp.st.rxEapol, gL8.eapolMsg[1], gL8.eapolMsg[3], gDp.st.txFrames, gDp.st.txAcked, gKeys.installed,
           gSta.authorized ? 1u : 0u);
  if (owner) owner->setProperty("sm8750-wifi-level8", state);
}

// The firmware's answer to a key (the only event level 8 reads itself).
bool level8Event(uint32_t id, const uint8_t *payload, uint32_t length)
{
  if (gL8.on && level8Counters(id, payload, length)) return true;
  if (!gL8.on || id != uint32_t(kWmiEvtVdevInstallKeyComplete)) return false;
  KeyComplete k;
  if (!assocParseKeyComplete(k, payload, length)) return false;
  ++gL8.keyComplete;
  bool match = false;
  if (gPortLock) {
    IOLockLock(gPortLock);
    match = !gL8.keyAnswered && netKeysMatches(gKeys, k.vdevId, k.index, k.flags, k.peer, k.hasStatus);
    IOLockUnlock(gPortLock);
  }
  if (match) {
    gL8.key = k;
    gL8.keyAnswered = true;
  } else {
    static uint32_t unmatchedKeyEvents = 0;
    if (++unmatchedKeyEvents <= 8)
      note("level 8: ignored unmatched key completion (vdev %u, index %u, flags %#x, hasStatus %u, status %u)",
           k.vdevId, k.index, k.flags, k.hasStatus ? 1u : 0u, k.status);
  }
  return true;
}

// The join machine's two entries, not inlined into level7: their own temporaries (a choice, a frame's parts) stay out of
// level7's frame (the ladder's 16 KiB stack).
__attribute__((noinline)) void staBeginOnce(const StaOptions &o, const StaEnv &env, uint64_t now) { staBegin(gSta, o, env, now); }
__attribute__((noinline)) void staRunOnce(uint64_t now)
{
  gSta.scanning = gBgScan == kBgScanSent || nameScanActive(gNameScan);
  staRun(gSta, now);
}

// The wait for the 802.1X client: true while a WPA2 profile is ready for the join but no
// client is connected to the port and the wait has time left; the join's profile deadline moves along meanwhile. waitFrom is
// the join's own (0 until a wait begins). 30 s is this driver's own choice. Not inlined into level7 (the ladder's 16 KiB stack).
constexpr uint32_t kClientWaitMs = 30000;
__attribute__((noinline)) bool clientWaitHold(uint64_t now, uint64_t &waitFrom, uint32_t generationSeen)
{
  // no port (ctl_register refused it): no client can come, so nothing is waited for
  if (gSta.profileSet || gSta.step != kStaProfileWait || !gProfileLock || !gPortLock ||
      !gCtlRegistered)
    return false;
  IOLockLock(gProfileLock);
  const bool wpa2 = gProfileSet && gProfileGeneration != generationSeen && gProfile.security != Sm8750WifiSecOpen;
  IOLockUnlock(gProfileLock);
  if (!wpa2) return false;
  IOLockLock(gPortLock);
  const bool client = gCtlUnit != 0;
  const uint32_t connects = gCtlConnects;
  IOLockUnlock(gPortLock);
  if (client) {
    if (waitFrom)
      note("level 7: the 802.1X client connected after %llu ms of the wait (connect %u): the join goes ahead",
           (unsigned long long)(now - waitFrom), connects);
    waitFrom = 0;
    return false;
  }
  if (!waitFrom) {
    waitFrom = now ? now : 1;
    note("level 7: waiting for the 802.1X client (a WPA2 profile, no client on the port, %u connect(s) so far): up to %u s "
         "before the join goes ahead",
         connects, kClientWaitMs / 1000);
  }
  if (now >= waitFrom + kClientWaitMs) {
    note("level 7: no 802.1X client after %u s of waiting: the join goes ahead without one (its handshake will be missed; the "
         "rejoin tries again)",
         kClientWaitMs / 1000);
    waitFrom = 0;
    return false;
  }
  if (gSta.deadline < now + 1000) gSta.deadline = now + 1000;   // the profile is there: the wait is not the profile's
  return true;
}

// The port opened on this pass: once, the line that says Wi-Fi is back after a restart (and the registry's line).
__attribute__((noinline)) void restartTurn(IOService *owner, uint64_t now)
{
  PassEnd &e = gPass;
  if (!e.opened) {
    e.opened = true;
    if (e.pass > 1) {
      // (10p said "came only 1890 ms after it began" of a profile that was there at once: levels 2 to 6 took that long; the
      // wait is counted from level 7's start)
      const uint64_t profileWait = e.level7At && e.profileAt > e.level7At + 1000 ? e.profileAt - e.level7At : 0;
      char waited[96] = "";
      if (profileWait)
        snprintf(waited, sizeof waited, "; level 7 waited %llu ms for the join profile", (unsigned long long)profileWait);
      note("restart %u (%s): Wi-Fi is back: the port opened %llu ms after the restart began (pass %u%s)", gRestarts, gRestartWhy,
           (unsigned long long)(now - gRestartBegan), e.pass, waited);
      char line[200];
      snprintf(line, sizeof line, "restart %u (%s): the port opened %llu ms after it began", gRestarts, gRestartWhy,
               (unsigned long long)(now - gRestartBegan));
      owner->setProperty("sm8750-wifi-restart-last", line);
    }
  }
}

// The background scan's end: the menu's live scans riding it end with it (WifiNameScan.h liveAskBgEnded).
void liveBgEnded(bool ran)
{
  const uint32_t ended = liveEnd([&](LiveAsks &a) { return liveAskBgEnded(a, ran); });
  if (ended) note("level 7: Sm8750WifiLiveScanV1 asks up to %u end with the background scan (%s)", ended, ran ? "ran" : "did not run");
}

__attribute__((noinline)) void bgScanTurn(IOService *owner, uint64_t now, bool mayScan, bool stopping, bool idle = false)
{
  if (gUserControl.radioStop() || (!idle && !gUserControl.allowed(gUserControl.read()))) return;
  // The timer is for the idle radio. Beside an association a scan takes the radio off the channel, so only the system's ask
  // (liveScanTurn) and a weakening signal (gL8.beacon) arm one.
  if (idle && gBgScan == kBgScanOver && gBgScanNext && now >= gBgScanNext && !stopping) gBgScan = kBgScanArmed;
  // (one scan at a time: the menu's scan for a name first)
  if (gBgScan == kBgScanArmed && !stopping && !nameScanActive(gNameScan) && mayScan) {
    static WmiScanRequest request;   // a few hundred bytes: not on the ladder's stack
    request = gLink.request;         // level 6's channels (the regulatory list's), its dwell times
    gBgScanIdNow = kBgScanId + (gBgScanCount & 1u);   // the two ids in turn: a late event of the last one ends nothing
    request.scanId = gBgScanIdNow;
    request.vdevId = gLink.options.vdevId;
    request.passive = true;
    request.ssids = nullptr;
    request.ssidCount = 0;
    request.extraIe = nullptr;
    request.extraIeLength = 0;
    if (!request.channelCount) wmiScanChannels(request);
    WmiWriter w;
    const uint32_t n = wmiBuildStartScan(w, gL8Out, sizeof gL8Out, request);
    const int rc = n ? linkSendWmi(gLink, gL8Out, n) : -1;
    if (rc == 0) return;   // the transport is busy: the next turn
    gBgScanDone = gBgScanRefused = false;
    gBgScanAt = now;
    gBgScanSeed = gLink.scan.count;
    ++gBgScanCount;
    gBgScan = rc == 1 ? kBgScanSent : kBgScanOver;
    // an idle scan is a round of the list (scanExpire); soon after an association ended by itself the idle ones come quicker
    // T-18 (office): a full scan while associated is a round too (wpa_supplicant counts every full scan), so that a long
    // association keeps the list's signals current and forgets what went away; the network the station is on stays
    gBgScanIdle = rc == 1;
    gLink.scan.keepSet = gSta.vdevUp && !gSta.disconnect;
    for (unsigned k = 0; k < 6; ++k) gLink.scan.keepBssid[k] = gLink.scan.keepSet ? gSta.bssid[k] : 0;
    if (gBgScanIdle) scanRoundBegin(gLink.scan);
    gBgScanNext = now + uint64_t(now < gBgScanQuickUntil ? kBgScanQuickS : kBgScanIdleS) * 1000;
    note("level 7: background scan: %u channel(s), %s",
         request.channelCount, rc == 1 ? "asked for" : "NOT sent (the command could not be built or was refused)");
    if (rc != 1) liveBgEnded(false);
    return;
  }
  if (gBgScan == kBgScanSent && (gBgScanDone || now > gBgScanAt + kScanWaitMsDefault + 3000 || stopping)) {
    gBgScan = kBgScanOver;
    // 2026-11-23 (Sm8750WifiScanExpireV1): an idle scan that ran to its end forgets the networks it and the one before did not
    // hear, and the suspect already when it did not hear it; an idle scan that did not end is no round at all
    uint32_t expired = 0;
    if (gBgScanIdle) {
      gBgScanIdle = false;
      if (gBgScanDone && !gBgScanRefused) {
        const bool onNetwork = gSta.vdevUp && !gSta.disconnect;
        const bool looked = gLink.scan.roundFrames != 0;
        expired = scanExpire(gLink.scan, kScanExpireRounds, gBgSuspectSet ? gBgSuspect : nullptr, onNetwork ? gSta.bssid : nullptr);
        if (expired || gBgSuspectSet)
          note("level 7: Sm8750WifiScanExpireV1 round %u: %u frame(s), %u network(s) forgotten (not heard in %u rounds%s), %u kept",
               gLink.scan.round, gLink.scan.roundFrames, expired, kScanExpireRounds,
               gBgSuspectSet ? (looked ? "; the lost access point looked for" : "; the lost access point kept: nothing heard") : "",
               gLink.scan.count);
        if (looked) gBgSuspectSet = false;
      } else {
        scanRoundAbort(gLink.scan);
      }
    }
    // A scan that was refused, cut short or ran out of time heard only a part: the list published before stays.
    const bool publish = gBgScanDone && !gBgScanRefused;
    note("level 7: the background scan %s after %llu ms: %u network(s) in the list (%u before it), %s",
         gBgScanRefused ? "did not complete" : gBgScanDone ? "ended" : stopping ? "was cut short by the stop" : "ran out of time",
         (unsigned long long)(now - gBgScanAt), gLink.scan.count, gBgScanSeed,
         publish ? "published" : "not published: the list published before stays");
    if (publish) publishScan(owner, gLink.scan);
    liveBgEnded(publish);
  }
}

// Each turn of level 7's loops: the menu's live scans (WifiNameScan.h liveAskTake). `mayScan`: the loop may take the channel
// away now — no station, or one whose port has been open as long as a background scan waits. An ask for every network is the
// background scan (armed now, or the one running) or rides the scan for names that runs; an ask with names is the scan for
// names, whose end publishes the list. An ask the loop may not take now (a join under way, between joins) ends at once, and
// airportd reads the list as it is rather than wait for a scan that cannot run.
__attribute__((noinline)) void liveScanTurn(IOService *owner, uint64_t now, bool mayScan)
{
  if (!gProfileLock) return;
  uint8_t names[kScanNamesMax][kSsidMax] = {}, lengths[kScanNamesMax] = {};
  uint32_t count = 0, serial = 0;
  IOLockLock(gProfileLock);
  const uint32_t asked = gLive.serial;
  const LiveStep step =
      liveAskTake(gLive, mayScan, gBgScan == kBgScanSent, nameScanActive(gNameScan), names, lengths, count, serial);
  IOLockUnlock(gProfileLock);
  const char *where = gSta.step == kStaAssociated ? "beside the association" : "no station";
  switch (step) {
  case kLiveBusy:
    note("level 7: Sm8750WifiLiveScanV1 asks up to %u: the station is %s: no scan, ended at once (-> %d)", asked,
         gSta.step == kStaIdle || staFinished(gSta) ? "between joins" : "joining", kLiveBusyError);
    break;
  case kLiveRideBg:
  case kLiveRideScan:
    note("level 7: Sm8750WifiLiveScanV1 ask %u: every network: ends with the %s that runs", asked,
         step == kLiveRideBg ? "background scan" : "scan for names");
    break;
  case kLiveArmBg:
    gBgScan = kBgScanArmed;   // bgScanTurn sends it (its channels, its list) and its end ends the ask
    note("level 7: Sm8750WifiLiveScanV1 ask %u: every network: a background scan now, %s", asked, where);
    break;
  case kLiveNames:
    nameScanBegin(gNameScan, names, lengths, count);
    gNameServing = serial;
    gNameScanAt = now;
    gNameProbesBefore = gLink.scan.probes;
    note("level 7: Sm8750WifiLiveScanV1 ask %u: %u network name(s) the list does not name: probes that name them, %s", serial,
         gNameScan.nameCount, where);
    break;
  default:
    break;
  }
  for (uint32_t k = 0; k < kScanNamesMax; ++k)
    for (uint32_t i = 0; i < kSsidMax; ++i) names[k][i] = 0;
  static WmiScanRequest request;   // a few hundred bytes: not on the ladder's stack
  switch (nameScanRun(gNameScan, &gLink.chanList, gLink.options.vdevId, kScanWaitMsDefault, now, request)) {
  case kNameScanSend: {
    const uint32_t kind = gNameScan.kind;
    WmiWriter w;
    const uint32_t n = wmiBuildStartScan(w, gL8Out, sizeof gL8Out, request);
    const int rc = n ? linkSendWmi(gLink, gL8Out, n) : -1;
    if (rc == 0) return;   // the transport is busy: the next turn
    if (rc == 1) nameScanSent(gNameScan, request, now);
    else nameScanNotSent(gNameScan);
    note("level 7: Sm8750WifiLiveScanV1 ask %u scan %s: active, probes naming %u network(s), %u channel(s): %s", gNameServing,
         kind == 1 ? "5 GHz" : "2.4 GHz", request.ssidCount, request.channelCount, rc == 1 ? "asked for" : "NOT sent");
    return;
  }
  case kNameScanOver: {
    const uint32_t ran = gNameScan.ran, refused = gNameScan.refused, late = gNameScan.late, serving = gNameServing;
    if (ran) publishScan(owner, gLink.scan);
    const uint32_t ended = liveEnd([&](LiveAsks &a) { return liveAskScanEnded(a, serving, ran != 0); });
    note("level 7: Sm8750WifiLiveScanV1 ask %u done after %llu ms: %u scan(s) ended, %u refused, %u out of time; %u probe "
         "answer(s), %u network(s) in the list, %s; asks up to %u end", serving,
         (unsigned long long)(now - gNameScanAt), ran, refused, late, gLink.scan.probes - gNameProbesBefore, gLink.scan.count,
         ran ? "published" : "not published", ended);
    gNameServing = 0;
    return;
  }
  default:
    return;
  }
}

// The join's PHY choice, logged once its device is started.
uint64_t gPhyNotedJoin;   // the join (its machine's start time) whose choice was logged
__attribute__((noinline)) void phyTurn()
{
  if (gSta.vdevStartSent && gPhyNotedJoin != gSta.began) {
    gPhyNotedJoin = gSta.began;
    const PhyChoice &c = gSta.phy;
    note("level 7: the PHY: %s (wanted %s%s%s), mode %u, %s (centre %u MHz), %u stream(s), %u HT rate(s), peer flags %#x, rate "
         "caps %#x",
         phyKindName(c.kind), phyKindName(gSta.options.phy), c.why[0] ? ": " : "", c.why, c.phyMode,
         c.bw160 ? "160 MHz" : c.bw80 ? "80 MHz" : c.bw40 ? (c.ht40Above ? "40 MHz above" : "40 MHz below") : "20 MHz",
         c.bw160 && c.centerFreq2 ? c.centerFreq2 : (c.centerFreq ? c.centerFreq : gSta.choice.freq),
         c.nss, c.htRateCount, c.peerFlags, c.rateCaps);
    if (c.kind != kPhyLegacy)
      note("level 7: the PHY's peer: HT caps %#x, VHT caps %#x (own %#x), A-MPDU up to %u bytes, spacing %u us, VHT maps rx %#x tx %#x",
           c.htCaps, c.vhtCaps, c.ownVhtCap, c.maxMpdu, c.mpduDensity, c.vhtRxMcs, c.vhtTxMcs);
    if (c.kind == kPhyHe)
      note("level 7: the PHY's HE: ops %#x, mu_mode %#x, bw_nss_ovr %#x, mcs_cnt %u (rx0 %#x tx0 %#x)",
           c.heOpParams, c.heMuMode, c.heBwRxNssOverride, c.peerHeMcsCount, c.peerHe.rx[0], c.peerHe.tx[0]);
    const PhyMetrics m = phyMetrics(c, gSta.choice.net);
    note("level 7: the PHY link: %u Mbit/s, MCS %u, %u MHz, %u stream(s), GI %u ns",
         m.rateMbps, m.mcs, m.bandwidthMhz, m.nss, m.guardIntervalNs);
  }
}

// Boot 10s: one block-ack step per turn while associated and the join's own outbox is empty (WifiBa.h). A request accepted: a
// fresh queue descriptor of the pool with the window and the request's starting sequence, the firmware's reorder-queue command
// with the window, then our ADDBA response (in the fourth frame buffer, one 128-byte slot per TID). Declined: the response alone.
// A DELBA of the access point's: a fresh descriptor with the window of one and the command. A command the transport cannot take
// now is tried at the next turn.
__attribute__((noinline)) void baTurn(uint64_t now, bool stopping)
{
  if (gBa.join != gSta.began) {
    const uint32_t total = gBa.total, acc = gBa.totalAccepted, dec = gBa.totalDeclined, end = gBa.totalEnded;
    renew(gBa);
    gBa.join = gSta.began;
    gBa.total = total;
    gBa.totalAccepted = acc;
    gBa.totalDeclined = dec;
    gBa.totalEnded = end;
    return;
  }
  if (stopping || gSta.step != kStaAssociated || !gSta.vdevUp || gSta.disconnect || gSta.outLength) return;
  const StaDma &slots = gStaFrames[kAssocFrameBuffers - 1];
  for (uint32_t k = 0; k < kBaTids; ++k) {
    const uint32_t tid = (gBa.next + k) % kBaTids;
    BaTidState &t = gBa.tid[tid];
    if (!t.pending && !t.delba) continue;
    gBa.next = (tid + 1) % kBaTids;
    const bool accept = t.pending && t.ans.accept;
    if ((accept || t.delba) && !t.queueSent) {
      if (!t.descTaken) {
        bool wrapped = false;
        if (!reoPoolTake(gReoPool, kReoQueueQosBytes, &t.qva, &t.qbus, &wrapped)) {
          note("level 8: block ack, TID %u: no queue memory (the pool is not set up): %s", tid,
               t.delba ? "the window stays" : "the request is not answered");
          ++gBa.failed;
          t.pending = t.delba = false;
          return;
        }
        if (wrapped) note("level 8: the reorder queues' pool started again from its beginning (wrap %u)", gReoPool.wraps);
        t.descTaken = true;
        reoQueueInit(t.qva, tid, t.delba ? 1u : t.ans.window, t.delba ? 0u : t.req.ssn);
      }
      const uint32_t window = t.delba ? 1u : t.ans.window;
      WmiWriter w;
      const uint32_t n = assocBuildReorderQueueSetup(w, gL8Out, sizeof gL8Out, gSta.options.vdevId, gSta.bssid, tid, t.qbus,
                                                     window);
      const int rc = n ? linkSendWmi(gLink, gL8Out, n) : -1;
      if (rc == 0) return;
      if (rc < 0) {
        note("level 8: block ack, TID %u: the reorder-queue command could not be sent", tid);
        ++gBa.failed;
        t.pending = t.delba = false;
        return;
      }
      t.queueSent = true;
      if (t.delba) {
        t.delba = false;
        t.active = false;
        t.window = 1;
        ++gBa.ended;
        ++gBa.totalEnded;
        note("level 8: block ack, TID %u: the access point ended its agreement (reason %u): the queue is back to a window of one",
             tid, t.delbaReason);
        t.queueSent = false;
        t.descTaken = false;
      }
      return;   // the response at the next turn
    }
    if (!t.pending) continue;
    // Under PMF, hold ADDBA Response until PTK is installed so the frame is CCMP-protected.
    if (staPmfActive(gSta) && !gSta.pmf.txProtected) continue;
    // the response (a response of this TID still in flight for less than 500 ms keeps the slot: the firmware reads it by DMA)
    if (t.descId && now < t.sentAt + 500) return;
    if (!slots.va || slots.bytes < kBaTids * kBaFrameSlot) {
      t.pending = false;
      ++gBa.failed;
      return;
    }
    uint8_t *f = slots.va + tid * kBaFrameSlot;
    const bool protect = staPmfActive(gSta) && gSta.pmf.txProtected;
    uint64_t nextPn = gSta.pmf.txMgmtPn;
    const uint32_t length = baBuildResponse(f, kBaFrameSlot, gSta.env.ownMac, gSta.bssid, ++gSta.seq, t.req, t.ans,
                                            protect, protect ? &nextPn : nullptr);
    MgmtTx tx;
    tx.vdevId = gSta.options.vdevId;
    tx.descId = kBaDescBase | ((++gBa.responses & 0xfffffu));
    tx.freq = 0;
    tx.bus = slots.bus + tid * kBaFrameSlot;
    tx.frame = f;
    tx.bytes = length;
    WmiWriter w;
    const uint32_t n = length ? assocBuildMgmtTx(w, gL8Out, sizeof gL8Out, tx) : 0;
    const int rc = n ? linkSendWmi(gLink, gL8Out, n) : -1;
    if (rc == 0) {
      --gBa.responses;
      --gSta.seq;
      return;
    }
    t.pending = false;
    t.queueSent = false;
    t.descTaken = false;
    if (rc < 0) {
      note("level 8: block ack, TID %u: our response could not be sent", tid);
      ++gBa.failed;
      return;
    }
    if (protect) gSta.pmf.txMgmtPn = nextPn;
    t.descId = tx.descId;
    t.sentAt = now;
    ++gBa.total;
    if (t.ans.accept) {
      t.active = true;
      t.window = t.ans.window;
      ++gBa.accepted;
      ++gBa.totalAccepted;
      if (gBa.accepted <= 8)
        note("level 8: block-ack agreement on TID %u: window %u (asked %u), A-MSDU %u (asked %u), timeout %u TU, starting "
             "sequence %u; its queue fresh memory of the pool (take %u), the firmware told, our response %u sent",
             tid, t.ans.window, t.req.window, t.ans.amsdu ? 1u : 0u, t.req.amsdu ? 1u : 0u, t.req.timeout, t.req.ssn,
             gReoPool.takes, tx.descId & 0xfffffu);
    } else {
      ++gBa.declined;
      ++gBa.totalDeclined;
      if (gBa.declined <= 4)
        note("level 8: block-ack request on TID %u declined (status %u, %s): our response %u sent", tid, t.ans.status, t.ans.why,
             tx.descId & 0xfffffu);
    }
    return;
  }
}

// The radio powered down between two passes: WLAN_EN low and PERST# asserted, the PCIe NoC's vote and the
// rails' owner bit given back while this driver holds them, and the link's state renewed (stopRadio's teardown looks at it:
// nothing may reach the endpoint's registers any more).
void chipDown()
{
  __atomic_store_n(&gRadioUsable, 0u, __ATOMIC_SEQ_CST);
  const bool held = gChipHeld;
  PcieSleepState pcieDown;
  if (gWin[kWinTlmm].va) {
    pcieDown = pcieSuspendNow([held] { if (held) wcnPut(); }).down;
    gChipHeld = false;
  } else {
    pcieDown = held ? chipRelease() : pcieDownNow();
  }
  linkReset(gLink);
  gLinkRunning = false;
  IOLog("Sm8750Wifi: pcie0 sleep: down %u gdsc %08x/%08x clkref %08x\n",
        pcieDown.ok(), pcieDown.gdscAfter, pcieDown.phyGdscAfter, pcieDown.clkrefAfter);
  note("restart: the radio is powered down (WLAN_EN low, PERST# asserted%s; PCIe0 down %u gdsc %08x/%08x clkref %08x)",
       held ? "; the PCIe NoC's vote and the rails' owner bit given back" : "",
       pcieDown.ok(), pcieDown.gdscAfter, pcieDown.phyGdscAfter, pcieDown.clkrefAfter);
}

// Every level's state as at the boot, before a restart's pass (the chip is powered down: nothing of the window is in use any
// more, so its allocations start again from its beginning). The DMA window, its translation, the SMMU's stream, the windows'
// mappings, BAR0's, the join profile, the 802.1X port and en0's attachment are kept.
__attribute__((noinline)) void ladderReset()
{
  gArena.used = 0;
  gArena.allocations = 0;
  gArena.failures = 0;
  renew(gImage);
  renew(gContexts);
  renew(gIpcr);
  gIpcrPlanned = false;
  renew(gBoot);
  gLinkState = nullptr;
  renew(gRddm);
  gRddmArmed = false;
  gCrashReported = false;
  renew(gMsi);
  gMsiPage = nullptr;
  gChipDead = false;
  gM0Events = gM1Answers = 0;
  renew(gRouter);
  renew(gClient);
  gQrtrUnrouted = 0;
  gWlfwInstance = kWlfwInstanceWord;
  renew(gCe);
  renew(gHtt);
  gHttPlanned = false;
  renew(gDp);
  gDpPlanned = false;
  linkReset(gLink);
  gLinkRunning = false;
  staPmfReset(gSta);
  saeRelayReset(gSta.sae);
  renew(gSta);
  for (StaDma &f : gStaFrames) renew(f);
  renew(gReoPoolMem);
  renew(gReoPool);
  {
    const uint32_t total = gBa.total, acc = gBa.totalAccepted, dec = gBa.totalDeclined, end = gBa.totalEnded;
    renew(gBa);
    gBa.total = total;
    gBa.totalAccepted = acc;
    gBa.totalDeclined = dec;
    gBa.totalEnded = end;
  }
  gStaPlanned = false;
  gL7EndedOnRequest = false;
  renew(gL8);
  if (gPortLock) {
    IOLockLock(gPortLock);
    netKeysRadioReset(gKeys);
    netEnterprisePmkReset(gEntPmk, 0u);
    __atomic_store_n(&gEntPmkPending, 0u, __ATOMIC_RELEASE);
    IOLockUnlock(gPortLock);
  }
  if (gAwdlBridge) gAwdlBridge->resetRadioPass();
  renew(gRates);
  renew(gVdevCounters);
}

// The rejoin's back-off: the transport and the data path kept running (their turns) until it ends, a stop is asked for, the
// link stops or the chip dies. Not inlined into level7, whose frame stays small (the ladder's 16 KiB stack).
void countryTurn(IOService *owner, uint64_t now, bool joining);

__attribute__((noinline)) const char *rejoinWait(IOService *owner, uint32_t waitMs, bool &stoppedOnRequest,
                                                 uint64_t &stopRequestedAt)
{
  const uint64_t until = nowMs() + waitMs;
  while (nowMs() < until) {
    const uint32_t seen = gWork.now();
    const uint64_t mark = turnMark(), now = nowMs();
    if (__atomic_load_n(&gStopRequested, __ATOMIC_ACQUIRE)) {
      stoppedOnRequest = true;
      if (!stopRequestedAt) stopRequestedAt = now;
      if (gAwdlBridge && gAwdlBridge->state != AwdlState::Off) {
        gAwdlBridge->beginShutdown(now, 200u);
      }
      return nullptr;
    }
    if (!gUserControl.allowed(gUserControl.read())) return nullptr;
    linkRun(gLink, now);
    if (gLink.step == kLinkStopped) return linkErrorName(gLink.error);
    countryTurn(owner, now, false);
    liveScanTurn(owner, now, false);   // (between joins: an ask ends at once)
    level8Turn(now);
    if (mhiHealth(gMhiIo, gBoot.bhi).dead()) {
      gChipDead = true;
      return "the chip died";
    }
    turnSleep(seen, mark, until);
  }
  return nullptr;
}

// Asks the firmware to stop scan `id`; 1 when the command went out.
int stopScan(uint32_t id)
{
  WmiScanRequest request;
  request.scanId = id;
  WmiWriter w;
  uint8_t command[64];
  const uint32_t n = wmiBuildStopScan(w, command, sizeof command, request);
  int rc = 0;
  const uint64_t until = nowMs() + 300;
  do {
    const uint32_t seen = gWork.now();
    rc = n ? linkSendWmi(gLink, command, n) : -1;
    if (rc) break;
    linkRun(gLink, nowMs());
    linkSleep(seen);
  } while (nowMs() < until);
  return rc;
}

// The menu's live scans end before they ran (a stop, a join that takes the radio, the level's end): the running scan for names
// stopped, every ask ended with `error` (the front end reports their end; airportd reads the list).
void nameScanStop(int error, const char *why)
{
  const bool active = nameScanActive(gNameScan);
  const int rc = active && gNameScan.sent && !gNameScan.done ? stopScan(gNameScan.scanId) : 1;
  if (active) nameScanEnd(gNameScan);
  gNameServing = 0;
  const uint32_t ended = liveEnd([&](LiveAsks &a) { return liveAskEnd(a, 0, error, true); });
  if (active || ended)
    note("level 7: Sm8750WifiLiveScanV1 asks up to %u end early: %s (%s) -> %d", ended, why,
         !active ? "no scan for names was running" : rc == 1 ? "the running scan's stop sent or not needed"
                                                         : "its stop refused or timed out",
         error);
}

__attribute__((noinline)) void userStopScans()
{
  const uint32_t ids[2] = {gBgScan == kBgScanSent ? gBgScanIdNow : 0u,
                           gSta.scanAsked && !gSta.scanDone ? gSta.scanId : 0u};
  for (uint32_t id : ids) {
    if (!id) continue;
    const int rc = stopScan(id);
    note("Sm8750WifiPowerLifecycleV1 stop scan: %s", rc == 1 ? "sent" : "transport refused or timed out");
  }
  nameScanStop(ECANCELED, "the radio's user control or a join");
  // an idle round cut short counts for nothing (Sm8750WifiScanExpireV1)
  if (gBgScanIdle && gBgScan == kBgScanSent) scanRoundAbort(gLink.scan);
  gBgScanIdle = false;
  // The background scans go on after the stop: the one cut short, or the next one, is armed and goes out at the next turn
  // that may scan (with no station, or 10 s after the next association's port opened). Dropping them here left a join that
  // began during an idle scan without background scans until level 8's link-up armed them again.
  if (gBgScan != kBgScanNone) gBgScan = kBgScanArmed;
  gBgScanNext = 0;
}

// Each turn of level 7 after the link's (its hand-off turn sends a country asked and a new domain's channel list): a
// domain whose list went out is published (the front end's word moves), and a station on a channel that domain does not allow
// leaves it (our deauthentication; the rejoin chooses among the channels it allows); then a SET 51 of the front end's is taken
// and, once the link has its result, answered. `joining`: the join loop, where a station may be up.
__attribute__((noinline)) void countryTurn(IOService *owner, uint64_t now, bool joining)
{
  if (gLink.reg.seen && gLink.regApplied == gLink.regAccepted && gLink.regAccepted != gRegPublished) {
    publishRegDomain(owner, 7);
    note("level 7: the channel list of that domain went out: %u channel(s) (%u passive, %u radar); the scans visit them",
         gLink.chanList.count, gLink.chanList.passive, gLink.chanList.radar);
    RegChannel on;
    if (joining && gSta.vdevUp && !gSta.disconnect && gSta.choice.freq &&
        (!regChannel(gLink.reg, gSta.choice.freq, on) || !on.allowed)) {
      note("level 7: the station's channel (%u MHz) is outside the domain of %s: it leaves (our deauthentication), the rejoin "
           "chooses among the domain's channels", gSta.choice.freq, gLink.reg.alpha2);
      staStop(gSta, now);
    }
  }
  const uint32_t ask = __atomic_load_n(&gCountryAsk, __ATOMIC_ACQUIRE), serial = ask >> 16;
  if (serial && serial != gCountryTaken && !gCountryServing) {
    gCountryTaken = serial;
    const char want[3] = {char(ask >> 8), char(ask), 0};
    if (!countryValid(want)) return;   // withdrawn: its requester gave up before it was taken
    if (!linkSetCountry(gLink, want, now)) {
      countryAnswer(serial, EBUSY);
      return;
    }
    gCountryServing = serial;
    note("level 7: the country: %s asked (SET 51); the firmware's domain is %s", want,
         gLink.reg.seen ? gLink.reg.alpha2 : "unknown");
  }
  if (!gCountryServing || gLink.countryState != kCountryIdle || gLink.countryResult == kCountryNone) return;
  const int result = gLink.countryResult;
  if (result == kCountrySet || result == kCountryAlready)
    for (unsigned i = 0; i < 3; ++i) gCountryWanted[i] = gLink.countryAsked[i];   // a restart's pass asks for it again
  const int error = result == kCountrySet || result == kCountryAlready ? 0 : result == kCountryRefused ? EINVAL : ETIMEDOUT;
  const uint64_t took =
      gLink.countrySentAt && gLink.countryDoneAt > gLink.countrySentAt ? gLink.countryDoneAt - gLink.countrySentAt : 0;
  note("level 7: the country %s: %s%s (%llu ms, status %u); the radio's domain is %s -> %d", gLink.countryAsked,
       linkCountryResultName(result), error ? ": the firmware keeps its domain" : "", (unsigned long long)took,
       gLink.countryStatus, gLink.reg.seen ? gLink.reg.alpha2 : "unknown", error);
  countryAnswer(gCountryServing, error);
  gCountryServing = 0;
}

int level7(IOService *owner)
{
  using namespace stadetail;
  stage(700, "level 7: the join on level 6's virtual device");
  // Window memory: the frames (the firmware reads each by DMA until its completion) and the 17 reorder queues.
  if (!gStaPlanned) {
    bool ok = true;
    for (unsigned i = 0; i < kAssocFrameBuffers && ok; ++i) {
      gStaFrames[i].va = arenaAlloc(gArena, kAssocFrameBytes, &gStaFrames[i].bus);
      gStaFrames[i].bytes = kAssocFrameBytes;
      ok = gStaFrames[i].va != nullptr;
    }
    if (ok) {
      gReoPoolMem.va = arenaAlloc(gArena, kReoPoolBytes, &gReoPoolMem.bus);
      gReoPoolMem.bytes = kReoPoolBytes;
      ok = gReoPoolMem.va != nullptr;
    }
    if (ok) reoPoolInit(gReoPool, gReoPoolMem.va, gReoPoolMem.bus, gReoPoolMem.bytes);
    gStaPlanned = ok;
  }
  if (!gStaPlanned) {
    stage(-700, "level 7: the DMA window has no room for the frames and the reorder queues");
    return -1;
  }
  StaOptions o;
  o.vdevId = gLink.options.vdevId;
  o.chains = linkdetail::chainCountOf(gLink.caps.rfChains);
  StaEnv env;
  env.ownMac = gLink.vdevMac;
  env.scan = &gLink.scan;
  env.reg = &gLink.reg;
  env.heRadio = &gLink.caps.heRadio;
  env.svc11ax = gLink.caps.he;
  env.fwVhtCaps = gLink.caps.heRadio.vht5 ? gLink.caps.heRadio.vht5 : gLink.caps.vhtCaps;
  env.chanList = &gLink.chanList;
  env.htt = (gHttPlanned && gLink.httEndpoint > 0) ? &gHtt : nullptr;
  for (unsigned i = 0; i < kAssocFrameBuffers; ++i) env.frame[i] = gStaFrames[i];
  note("level 7: the profile waited for up to %u ms, %u try(s) of %u ms per frame, up to %u access point(s), %u scan(s) of our "
       "own", o.profileWaitMs, o.frameTries, o.frameWaitMs, kStaCandidatesMax, o.rescans);
  note("level 7: the device %u (its address from %s), %u chain(s), %u network(s) in the list, the data interface %s; %u frame "
       "buffer(s) and %u bytes of reorder queues in the window",
       o.vdevId, gLink.vdevMacFrom, o.chains, gLink.scan.count, env.htt ? "connected (the peer map is waited for)" : "not connected",
       kAssocFrameBuffers, kStaReoqBytes);
  gSta.note = staNote;
  gSta.report = staReport;
  gSta.ctx = nullptr;
  if (gCountryServing) {   // a SET 51 the last pass's link ended under: that link is gone
    countryAnswer(gCountryServing, ECANCELED);
    gCountryServing = 0;
  }
  const uint64_t started = nowMs();
  gLevel7Owner = owner;
  level8Begin(started);
  awdlRadioUp(owner, o.chains);
  // One join per pass of this loop. After an association that ended by itself or a join that failed, the driver joins again
  // from the same request after its back-off, three times in a row; then the system's next SET20 is waited for.
  static const uint32_t kRejoinBackoffMs[] = {2000, 5000, 10000};
  constexpr uint32_t kRejoins = sizeof kRejoinBackoffMs / sizeof *kRejoinBackoffMs;
  // (a restart's pass begins after the wake that began it: that wake is not one this pass slept through)
  uint32_t joins = 0, rejoinStep = 0, wakesSeen = gWakes, sleepsSeen = gSleeps;
  bool stoppedOnRequest = false;
  uint64_t stopRequestedAt = 0;
  uint64_t firstOpenAt = 0;
  const char *why = nullptr;
  uint32_t sendWaits = 0;
  gBgScan = gArgs.apple80211 ? kBgScanArmed : kBgScanNone;   // beside the association too (bgScanTurn)
  gBgScanNext = 0;
  gBgScanIdle = gBgSuspectSet = false;
  gBgScanQuickUntil = 0;
  if (!gPass.level7At) gPass.level7At = nowMs();
  for (;;) {
  // Only a SET20 can start a station attempt.
  gLink.hook = staHook;
  for (;;) {
    const uint32_t seen = gWork.now();
    const uint64_t mark = turnMark();
    const uint32_t user = gUserControl.read();
    if (gUserControl.radioStop() || __atomic_load_n(&gStopRequested, __ATOMIC_ACQUIRE)) {
      const uint64_t now = nowMs();
      stoppedOnRequest = true;
      if (!stopRequestedAt) stopRequestedAt = now;
      if (gAwdlBridge && gAwdlBridge->state != AwdlState::Off) {
        gAwdlBridge->beginShutdown(now, 200u);
      }
      break;
    }
    const uint64_t now = nowMs();
    const WifiJoinRequest request = joinRequest();
    if (gUserControl.allowed(user) && request.canStart(now)) {
      if (gBgScan == kBgScanSent) userStopScans();
      nameScanStop(ECANCELED, "a join takes the radio");
      break;
    }
    gUserControl.stopped(user);  // no station exists between joins
    if (!request.terminal && request.result(now) == 9)
      recordAppleJoin(request.generation, 9, now);
    linkRun(gLink, now);
    countryTurn(owner, now, false);
    level8Turn(now);
    if (gArgs.apple80211 || gLive.bgRide) bgScanTurn(owner, now, true, false, true);
    liveScanTurn(owner, now, true);
    if (gLink.step == kLinkStopped || mhiHealth(gMhiIo, gBoot.bhi).dead()) { why = "the idle firmware stopped"; break; }
    turnSleep(seen, mark);
  }
  if (stoppedOnRequest || why) break;
  ++joins;
  // Fresh queues for every join: over an earlier QoS peer's memory a join never got its first frames.
  bool wrapped = false;
  env.reoq.bytes = kStaReoqBytes;
  reoPoolTake(gReoPool, kStaReoqBytes, &env.reoq.va, &env.reoq.bus, &wrapped);
  if (wrapped) note("level 7: the reorder queues' pool started again from its beginning (wrap %u)", gReoPool.wraps);
  // The last join's network is not this one's: staBegin waits for the profile, which profileToSta hands over at once.
  gSta.profileSet = false;
  for (unsigned i = 0; i < kSsidMax; ++i) gSta.ssid[i] = 0;
  gSta.ssidLength = 0;
  o.phy = gArgs.phy;
  o.scanFirst = gRejoinScanCause != 0;
  if (o.scanFirst)
    note("level 7: Sm8750WifiRejoinScanV1 join %u: the last association ended by %s (not ours): one scan of our own before the "
         "choice", joins, staDisconnectName(gRejoinScanCause));
  staBeginOnce(o, env, nowMs());
  gLink.hook = staHook;
  uint32_t generation = 0;
  bool stopping = false, profileNoted = false, clientWaitOver = false;
  uint64_t stopAt = 0, clientWaitFrom = 0;
  uint32_t userStop = 0;
  bool userStopped = false;
  why = nullptr;
  while (!staFinished(gSta)) {
    const uint32_t seen = gWork.now();
    const uint64_t mark = turnMark(), now = nowMs();
    // a system sleep and its wake with the radio kept on: noted once each, the association looked at by the turn
    if (gSleeps != sleepsSeen || gWakes != wakesSeen) {
      if (gWakes != wakesSeen)
        note("level 7: woke from system sleep %u during %s (the association %s)", gWakes, staStepName(gSta.step),
             gSta.disconnect ? "ended" : gSta.vdevUp ? "is still up as far as the firmware has said" : "was not up");
      sleepsSeen = gSleeps;
      wakesSeen = gWakes;
    }
    if (gSta.authorized && !firstOpenAt) firstOpenAt = now;
    const bool mayScan = !stopping && stationMayScan(gSta, gL8.linkUpTold, gL8.authorizedAt, now);
    if (firstOpenAt) {
      restartTurn(owner, now);
      bgScanTurn(owner, now, mayScan, stopping);
    }
    liveScanTurn(owner, now, mayScan);
    const uint32_t user = gUserControl.read();
    const WifiJoinRequest request = joinRequest();
    if (!stopping && (gUserControl.pending(user) || gUserControl.radioStop())) {
      userStop = user;
      userStopped = true;
      userStopScans();
      staStop(gSta, now, 300u);
      stopping = true;
      stopAt = now;
      note("Sm8750WifiPowerLifecycleV1 teardown serial %u: deauth, vdev down, peer delete, vdev stop",
           WifiUserControl::serial(user));
    }
    if (!stopping) {
      const bool replaced = generation && generation != request.generation;
      const bool expired = request.result(now) == 9;
      if (replaced || expired || (!generation && !request.canStart(now))) {
        if (expired) recordAppleJoin(request.generation, 9, now);
        staStop(gSta, now, 300u);
        stopping = true;
        stopAt = now;
      }
    }
    phyTurn();
    baTurn(now, stopping);
    if (!stopping && __atomic_load_n(&gStopRequested, __ATOMIC_ACQUIRE)) {
      stoppedOnRequest = true;
      note("level 7: %s during %s: the join is taken down",
           gStopWhy[0] == 's' && gStopWhy[1] == 'h' ? "a shutdown or restart asked the radio to stop"
                                                    : "a suspend asked the radio to stop",
           staStepName(gSta.step));
      // a suspend's power hook waits 2.5 s for this thread: each answer of the teardown is then waited for 300 ms at most
      staStop(gSta, now, 300u);
      stopping = true;
      stopAt = now;
    }
    // AWDL's teardown runs beside the station's, inside the same power-hook budget.
    if (gAwdlBridge && gAwdlBridge->state != AwdlState::Off) {
      if (__atomic_load_n(&gStopRequested, __ATOMIC_ACQUIRE) || gUserControl.radioStop()) {
        if (!stopRequestedAt) stopRequestedAt = now;
        gAwdlBridge->beginShutdown(now, 200u);
      }
    }
    if (stopping && now > stopAt + (__atomic_load_n(&gStopRequested, __ATOMIC_ACQUIRE) ? 1500u : 8000u)) {
      why = "the teardown did not finish in time";
      break;
    }
    linkRun(gLink, now);
    if (gLink.step == kLinkStopped) {
      why = linkErrorName(gLink.error);
      break;
    }
    countryTurn(owner, now, !stopping);
    if (generation == request.generation && !stopping)
      recordAppleJoin(generation, staAppleAssociateResult(gSta), nowMs());
    level8Turn(now);
    // a WPA2 profile waits for the 802.1X client, once per join: its end, either way, lets it pass
    bool holdForClient = false;
    if (!clientWaitOver) {
      const bool waiting = clientWaitFrom != 0;
      holdForClient = clientWaitHold(now, clientWaitFrom, generation);
      if (waiting && !clientWaitFrom) clientWaitOver = true;
    }
    if (!stopping && !holdForClient && !gSta.profileSet && profileToSta(gSta, generation, now) && !profileNoted) {
      profileNoted = true;
      if (!gPass.profileAt) gPass.profileAt = now;
      note("level 7: the join profile was handed over after %llu ms: a network name of %u byte(s), %s, the access point %s "
           "(none of it is logged)",
           (unsigned long long)(now - started), unsigned(gSta.ssidLength), sm8750_wifi_security_name(gSta.security),
           gSta.bssidGiven ? "given" : "not given");
    }
    staRunOnce(now);
    if (gSta.outLength) {
      const int rc = linkSendWmi(gLink, gSta.out, gSta.outLength);
      if (rc == 1) staSent(gSta, now);
      else if (rc == 0) ++sendWaits;
      else {
        why = "the copy engine refused a command";
        break;
      }
    }
    if (mhiHealth(gMhiIo, gBoot.bhi).dead()) {
      note("level 7: the chip reported a system error or its crash dump environment during %s (the last command went out at "
           "step %u)",
           staStepName(gSta.step), gSta.lastCommandStep);
      gChipDead = true;
      why = "the chip died";
      break;
    }
    turnSleep(seen, mark);
  }
  // the next pass may be a rejoin whose own scans need the radio, or the loop's end
  nameScanStop(ECANCELED, "the station's join ended");
  const uint64_t finishedAt = nowMs();
  recordAppleJoin(generation, 2, finishedAt);
  // an end that was not ours (the firmware's beacon miss, the access point's deauthentication or disassociation) makes the next
  // join scan first; any other end clears it. A join that failed before an association keeps the cause, so that every rejoin
  // after such an end scans first until one associates (the access point may be gone, or back on another channel).
  const bool notOurs = !userStopped;
  const bool failedBeforeAssoc = notOurs && !gSta.disconnect && !gSta.associatedAt;
  gRejoinScanCause = notOurs && gSta.disconnect ? gSta.disconnect : failedBeforeAssoc ? gRejoinScanCause : 0;
  // Sm8750WifiScanExpireV1: the access point of an association that ended by itself, or of a join it never answered, is looked
  // for by the next idle scan (soon: the idle scans come quicker for a while) and forgotten when that scan does not hear it
  if (notOurs && gSta.choice.found && (gSta.disconnect || (failedBeforeAssoc && !gSta.authAnswered))) {
    for (unsigned i = 0; i < 6; ++i) gBgSuspect[i] = gSta.bssid[i];
    gBgSuspectSet = true;
    const uint64_t at = nowMs();
    gBgScanQuickUntil = at + kBgScanQuickMs;
    gBgScanNext = at;   // a background scan still running ends first; the idle one follows at once
    if (gBgScan == kBgScanOver || gBgScan == kBgScanNone) gBgScan = kBgScanArmed;
    note("level 7: Sm8750WifiScanExpireV1 join %u ended by %s: the next idle scan looks for its access point (idle scans every "
         "%u s for %u min)", joins, gSta.disconnect ? staDisconnectName(gSta.disconnect) : "no answer from the access point",
         kBgScanQuickS, kBgScanQuickMs / 60000);
  }
  level8Follow(nowMs());
  bool keyUncertain = false;
  if (gPortLock) {
    IOLockLock(gPortLock);
    if (gKeys.inFlight) netKeysReset(gKeys);
    keyUncertain = gKeys.completionUncertain;
    IOLockUnlock(gPortLock);
  }
  if (userStopped) {
    if (gUserControl.radioStop()) stoppedOnRequest = true;
    // A power cycle is acknowledged only after physical power down. A
    // station leave completes here, before any new profile is allowed to run.
    if (!(userStop & WifiUserControl::kCycle)) gUserControl.stopped(userStop);
    note("Sm8750WifiPowerLifecycleV1 station stopped serial %u: down %u, peer %u, stop %u",
         WifiUserControl::serial(userStop), gSta.downSent ? 1u : 0u, gSta.peerDeleted ? 1u : 0u,
         gSta.vdevStopped ? 1u : 0u);
    if (!stoppedOnRequest && !keyUncertain) {
      if (!joinRequest().canStart(nowMs())) note("Sm8750WifiAppleJoinV1 station idle: waiting for another SET20");
      continue;
    }
  }
  if (keyUncertain && !why && !stoppedOnRequest) {
    note("level 7: a firmware key install stayed unanswered across teardown: restarting the radio to clear firmware state");
    why = "an unanswered firmware key install requires a radio restart";
    break;
  }
  // Keep AWDL WMI event delivery active across rejoinWait() and awdlShutdownBounded() without touching finished gSta.
  gLink.hook = awdlOnlyHook;
  if (!why && !stoppedOnRequest && !(notOurs && rejoinStep < kRejoins && rearmJoin())) {
    note("Sm8750WifiAppleJoinV1 station idle: waiting for another SET20");
    continue;
  }
  // ---- the rejoin's decision: only an association that ended or a join that failed, never a stop, a dead chip, a dead link
  // or a missing profile
  const bool joinEndedByItself = !why && !stoppedOnRequest && gSta.error != kStaErrNoProfile;
  if (joinEndedByItself) {
    const bool wasUp = gSta.vdevUp;
    if (gSta.authorized) rejoinStep = 0;   // a port that opened: the next one starts the back-off afresh
    const uint32_t waitMs = kRejoinBackoffMs[rejoinStep++];
    note("level 7: join %u ended (%s%s): joining again in %u s, from the profile", joins,
         wasUp ? "the association ended: " : "the join failed: ",
         gSta.disconnect ? staDisconnectName(gSta.disconnect)
         : wasUp         ? "the station left (a stop or the 802.1X client's LEAVE)"
                         : staErrorName(gSta.error),
         waitMs / 1000);
    why = rejoinWait(owner, waitMs, stoppedOnRequest, stopRequestedAt);
    if (!why && !stoppedOnRequest) continue;
  }
  break;
  }   // the rejoin's loop
  nameScanStop(ENXIO, "level 7 ends");
  if (why) note("level 7: the loop ended early: %s (step %d: %s)", why, gSta.step, staStepName(gSta.step));
  const bool done = gSta.step == kStaDone && !why;
  const int at = (done || !gSta.error) ? gSta.step : gSta.failedStep;
  note("level 7: %s after %llu ms (step %d: %s%s%s); %s; %u join(s)", done ? "done" : stoppedOnRequest ? "stopped on request" : "stopped",
       (unsigned long long)(nowMs() - started), at, staStepName(at), done ? "" : ", ", done ? "" : staErrorName(gSta.error),
       gSta.saeActive ? "WPA3-SAE (CCMP, SAE)"
                      : gSta.akm == kRsnAkm8021xSha256 ? "WPA2-Enterprise-SHA256 (CCMP, PMF)"
                      : gSta.akm == kRsnAkm8021x ? "WPA2-Enterprise (CCMP, 802.1X)"
                      : gSta.akm == kRsnAkmPskSha256 ? "WPA2-PSK-SHA256 (CCMP, PMF)"
                      : gSta.rsn ? "WPA2-PSK (CCMP, PSK)" : gSta.profileSet ? "open" : "no profile", joins);
  note("level 7: %u command(s) (%u transport wait(s)), %u event(s), %u management frame(s) of the join and %u of others, %u "
       "frame(s) sent, %u acknowledged",
       gSta.commands, sendWaits, gSta.events, gSta.mgmtOurs, gSta.mgmtOthers, gSta.descId, gSta.txAcked);
  note("level 7: the join: the peer %s%s, %u reorder queue(s), the device %s, authentication %s (status %u), association %s "
       "(status %u, AID %u), the station %s%s; the end: %s%s",
       gSta.peerCreated ? "created" : "not created", gSta.peerMapped ? " and mapped" : "", gSta.tidsSent,
       gSta.vdevStarted ? "started" : "not started", gSta.authAnswered ? "answered" : "not answered", gSta.authStatus,
       gSta.assocAnswered ? "answered" : "not answered", gSta.assocStatus, gSta.aid, gSta.vdevUp ? "up" : "not up",
       gSta.authorized ? " and authorised" : gSta.rsn && gSta.vdevUp ? " (the keys are piece 3's: not authorised)" : "",
       staDisconnectName(gSta.disconnect), gSta.disconnect ? "" : (gSta.vdevUp ? " (the watch ran out)" : ""));
  if (gHttPlanned)
    note("level 7: the data interface: %u peer map(s), %u unmap(s), %u message(s) in; refill: the firmware's tail at %u; radio "
         "buffer rings filled to %u and %u; status buffers given back %u, error entries %u",
         gHtt.peerMaps, gHtt.peerUnmaps, gHtt.t2hMessages, gHtt.refillTaken, gHtt.macBufFilled[0], gHtt.macBufFilled[1],
         gHtt.statusRecycled, gHtt.errorsSeen);
  const bool radioStopRequested =
      stoppedOnRequest || __atomic_load_n(&gStopRequested, __ATOMIC_ACQUIRE) != 0 || gUserControl.radioStop();
  if (radioStopRequested && !stopRequestedAt) stopRequestedAt = nowMs();
  // Keep STA + AWDL + linkTeardown (<= 1000 ms) inside stopRadio()'s 2500 ms power-hook window:
  // AWDL teardown starts in parallel at gStopRequested, so cap any residual wait at min(400 ms, 1500 ms - elapsed).
  uint32_t awdlCapMs = kAwdlStepTimeoutMs;
  if (radioStopRequested) {
    const uint64_t now = nowMs();
    const uint64_t elapsed = (stopRequestedAt && now >= stopRequestedAt) ? (now - stopRequestedAt) : 0ull;
    const uint64_t rem = elapsed < 1500ull ? (1500ull - elapsed) : 0ull;
    awdlCapMs = rem < 400ull ? uint32_t(rem) : 400u;
  }
  awdlShutdownBounded(owner, awdlCapMs, radioStopRequested ? 200u : kAwdlStepTimeoutMs);
  level8End(owner, nowMs());
  gLink.hook = nullptr;
  gLevel7Owner = nullptr;
  char state[200];
  snprintf(state, sizeof state, "step %d %s%s%s; aid %u, status %u/%u, %s", at, staStepName(at), done ? "" : ": ",
           done ? "" : staErrorName(gSta.error), gSta.aid, gSta.authStatus, gSta.assocStatus, staDisconnectName(gSta.disconnect));
  owner->setProperty("sm8750-wifi-level7", state);
  // The profile's copy and PMF/SAE key material in the join are wiped: the name and secrets do not linger.
  staPmfReset(gSta);
  saeRelayReset(gSta.sae);
  for (unsigned i = 0; i < kSsidMax; ++i) gSta.ssid[i] = 0;
  for (unsigned i = 0; i < kSsidMax; ++i) gSta.choice.net.ssidRaw[i] = 0;
  for (unsigned i = 0; i < sizeof gSta.choice.net.ssid; ++i) gSta.choice.net.ssid[i] = 0;
  gSta.ssidLength = 0;
  linkTeardown();
  gLinkRunning = false;
  __atomic_store_n(&gRadioUsable, 0u, __ATOMIC_SEQ_CST);
  // A stop that a suspend or a shutdown asked for is the level's normal end, not its failure.
  gL7EndedOnRequest = stoppedOnRequest && !gChipDead;
  return done || gL7EndedOnRequest ? 0 : -1;
}
}  // namespace

// ------------------------------------------------------------------------------------------------------------ the service
class Sm8750Wifi : public IOService {
  OSDeclareDefaultStructors(Sm8750Wifi)
  IOLock *firmwareLock = nullptr;
  OSData *firmwareUpload = nullptr;
  bool hardwareWorkerStarted = false;
  void free() override;
  void run();
  void runPass(uint32_t pass);
  bool restartWait(uint32_t pass);
  static void thread(void *self, wait_result_t);

  static void stopThread(void *self, wait_result_t);
  static void parkThread(void *self, wait_result_t);

 public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  bool start(IOService *provider) override;
  IOReturn setProperties(OSObject *properties) override;
  IOReturn setPowerState(unsigned long state, IOService *device) override;
  void systemWillShutdown(IOOptionBits specifier) override;
};

OSDefineMetaClassAndStructors(Sm8750Wifi, IOService)

IOService *Sm8750Wifi::probe(IOService *provider, SInt32 *score)
{
  readArgs();
  // With sm8750-wifi=0 too: the Wi-Fi function and its en0 exist whatever the radio does (start).
  if (!OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
  return IOService::probe(provider, score);
}

bool Sm8750Wifi::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  firmwareLock = IOLockAlloc();
  if (!firmwareLock) return false;
  if (gArgs.level) allocateLists();
  note("start: sm8750-wifi=%u (WCN7860 %04x:%04x on PCIe0 %#llx)", gArgs.level, kEndpointVendor, kEndpointDevice,
       (unsigned long long)kParf);
  note("options: iova %u, sleepoff %u, phy %u, apple80211 %u, native-boot %u, l8status %u ms", gArgs.iova, gArgs.sleepOff,
       gArgs.phy, gArgs.apple80211, gArgs.nativeBoot ? 1u : 0u, gArgs.l8status);
  setProperty("sm8750-wifi", gArgs.level, 32);
  if (gArgs.level) gProfileLock = IOLockAlloc();
  // en0's way in (Sm8750WifiNet.h) and Sm8750AirLink's AWDL bridge exist before Sm8750Wifi registers.
  awdlRegister();
  if (gArgs.level) {
    netRegister();
    portRegister();
    registerPhySysctls();
    // Its kOff stops the radio (Sm8750PowerContract.h).
    const IOReturn rc = sm8750power::join(this);
    if (rc != kIOReturnSuccess) note("the power tree refused this driver (%#x): a suspend will not stop the radio", rc);
  }
  // The Wi-Fi function as a Mac's device tree describes it (its PCIe function node: built-in, network-interface-unit-en = 0,
  // local-mac-address), on this driver, Sm8750WifiEthernet's provider: IONetworkInterface takes IOBuiltin from it, and
  // IOPrimaryInterface at unit 0; configd's InterfaceNamer names the interface with the reserved unit at once (it looks for
  // the property among the interface's parents); the address is the tablet's (WifiWmi.h boardMacFrom), the station's too.
  uint8_t mac[6];
  const BoardMac board = boardMac(mac);
  const uint32_t unit = 0;
  OSData *builtIn = OSData::withCapacity(0);
  OSData *unitEn = OSData::withBytes(&unit, sizeof unit);
  OSData *address = OSData::withBytes(mac, sizeof mac);
  if (builtIn) setProperty("built-in", builtIn);
  if (unitEn) setProperty("network-interface-unit-en", unitEn);
  if (address) setProperty("local-mac-address", address);
  OSSafeReleaseNULL(builtIn);
  OSSafeReleaseNULL(unitEn);
  OSSafeReleaseNULL(address);
  const char *from = board == BoardMac::own           ? "the tablet's own (/chosen/mac-address-wifi0)"
                     : board == BoardMac::placeholder ? "the build's placeholder (no tablet's identity)"
                                                      : "the build's placeholder (no usable /chosen/mac-address-wifi0)";
  note("the Wi-Fi function is the built-in en0's provider (unit 0 reserved), its address %s", from);
  // Registered at once: Sm8750WifiEthernet matches this driver and publishes en0 before any firmware is here.
  registerService();
  return true;
}

IOReturn Sm8750Wifi::setProperties(OSObject *properties)
{
  auto *dict = OSDynamicCast(OSDictionary, properties);
  if (!dict || !dict->getObject("WifiFirmware")) return IOService::setProperties(properties);
  if (!gArgs.level) return kIOReturnUnsupported;   // sm8750-wifi=0: the chip is never touched
  if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
    return kIOReturnNotPrivileged;
  auto *offset = OSDynamicCast(OSNumber, dict->getObject("WifiFirmwareOffset"));
  if (!offset) return kIOReturnBadArgument;
  IOLockLock(firmwareLock);
  bool complete = false;
  IOReturn status = erhai_wifi_accept_firmware(firmwareUpload, OSDynamicCast(OSDictionary, dict->getObject("WifiFirmware")),
                                              offset->unsigned64BitValue(), &complete);
  if (status == kIOReturnSuccess && complete) {
    thread_t worker = nullptr;
    retain();
    __atomic_store_n(&hardwareWorkerStarted, true, __ATOMIC_RELEASE);
    if (kernel_thread_start(&Sm8750Wifi::thread, this, &worker) != KERN_SUCCESS) {
      __atomic_store_n(&hardwareWorkerStarted, false, __ATOMIC_RELEASE);
      erhai_wifi_release_firmware();
      release();
      status = kIOReturnNoResources;
    } else {
      thread_deallocate(worker);
      IOLog("Sm8750Wifi: accepted board firmware; hardware worker started\n");
    }
  }
  IOLockUnlock(firmwareLock);
  return status;
}

void Sm8750Wifi::free()
{
  if (firmwareUpload) firmwareUpload->release();
  if (firmwareLock) IOLockFree(firmwareLock);
  IOService::free();
}

void Sm8750Wifi::thread(void *self, wait_result_t)
{
  thread_set_thread_name(current_thread(), "sm8750-wifi");
  gLadderThread = current_thread();
  gStackStart = ml_stack_remaining();
  gStackLeast = gStackStart;
  auto *service = static_cast<Sm8750Wifi *>(self);
  service->run();
  service->release();
}

// The power contract. Stopping the radio waits for the ladder's own thread (at most 2 s) and then for the chip to take the two
// commands (at most 1 s), which is longer than the one second a synchronous answer may take: the answer is a deadline in
// microseconds and an acknowledgement when it is done, and the waiting happens on a thread of its own.
IOReturn Sm8750Wifi::setPowerState(unsigned long state, IOService *)
{
  if (!__atomic_load_n(&hardwareWorkerStarted, __ATOMIC_ACQUIRE)) return sm8750power::kAckNow;
  // sm8750-wifi-sleepoff=0: the radio stays on. The ladder's thread is frozen with every other while the system is suspended,
  // and at the wake it finds the association as the firmware kept it, or ended (then the rejoin takes it up again).
  if (!gArgs.sleepOff && !__atomic_load_n(&gRadioStopped, __ATOMIC_ACQUIRE)) {
    if (state == sm8750power::kOff) {
      __atomic_add_fetch(&gSleeps, 1u, __ATOMIC_ACQ_REL);
      workKick();
      IOLog("Sm8750Wifi: power: a system sleep (%u): the radio stays on (sm8750-wifi-sleepoff=0)\n", gSleeps);
    } else if (state == sm8750power::kOn && gSleeps) {
      __atomic_add_fetch(&gWakes, 1u, __ATOMIC_ACQ_REL);
      workKick();
      IOLog("Sm8750Wifi: power: the wake (%u): the ladder looks at the association\n", gWakes);
    }
    return sm8750power::kAckNow;
  }
  // sm8750-wifi-sleepoff=2: at a system sleep the ladder's thread stops the join, powers the radio down and parks it (a thread
  // of this driver's waits for that, the acknowledgement late); at the wake the ladder runs again from level 2.
  if (gArgs.sleepOff == 2 && !__atomic_load_n(&gRadioStopped, __ATOMIC_ACQUIRE)) {
    if (state == sm8750power::kOff) {
      const uint32_t n = __atomic_add_fetch(&gSleeps, 1u, __ATOMIC_SEQ_CST);
      workKick();
      IOLog("Sm8750Wifi: power: a system sleep (%u): the radio is stopped and powered down; the wake brings it up again "
            "(sm8750-wifi-sleepoff=2)\n",
            n);
      thread_t t = nullptr;
      if (kernel_thread_start(&Sm8750Wifi::parkThread, this, &t) != KERN_SUCCESS) {
        parkRadio();
        return sm8750power::kAckNow;
      }
      thread_deallocate(t);
      return 4000000;
    }
    if (state == sm8750power::kOn && gSleeps != gWakes) {
      __atomic_store_n(&gWakes, __atomic_load_n(&gSleeps, __ATOMIC_SEQ_CST), __ATOMIC_SEQ_CST);
      workKick();
      IOLog("Sm8750Wifi: power: the wake (%u): the ladder brings the radio up again (the restart)\n", gWakes);
    }
    return sm8750power::kAckNow;
  }
  if (state != sm8750power::kOff || __atomic_load_n(&gRadioStopped, __ATOMIC_ACQUIRE)) return sm8750power::kAckNow;
  thread_t t = nullptr;
  if (kernel_thread_start(&Sm8750Wifi::stopThread, this, &t) != KERN_SUCCESS) {
    stopRadio("suspend");   // no thread to be had: do it here, late acknowledgement and all
    return sm8750power::kAckNow;
  }
  thread_deallocate(t);
  return 4000000;
}

void Sm8750Wifi::stopThread(void *self, wait_result_t)
{
  thread_set_thread_name(current_thread(), "sm8750-wifi-stop");
  Sm8750Wifi *driver = static_cast<Sm8750Wifi *>(self);
  stopRadio("suspend");
  driver->acknowledgeSetPowerState();
}

void Sm8750Wifi::parkThread(void *self, wait_result_t)
{
  thread_set_thread_name(current_thread(), "sm8750-wifi-park");
  Sm8750Wifi *driver = static_cast<Sm8750Wifi *>(self);
  parkRadio();
  driver->acknowledgeSetPowerState();
}

void Sm8750Wifi::systemWillShutdown(IOOptionBits specifier)
{
  if (!__atomic_load_n(&hardwareWorkerStarted, __ATOMIC_ACQUIRE)) {
    IOService::systemWillShutdown(specifier);
    return;
  }
  if (specifier == kIOMessageSystemWillPowerOff || specifier == kIOMessageSystemWillRestart) stopRadio("shutdown");
  IOService::systemWillShutdown(specifier);
}

void Sm8750Wifi::run()
{
  stage(1, "the supplies: their RPMh resources (cmd-db) and their regulators (SPMI, observer reads)");
  readCmdDb();
  if (!sm8750_wcn_pmu_lock(&gWcn.rails, 1)) {
    findSupplies();
    sm8750_wcn_pmu_lock(&gWcn.rails, 0);
  }
  gWakeStats.windowMs = sm8750irq::kWakeLogMs;
  for (unsigned i = 0; i < kRailCount; ++i) {
    gPower.rails[i].ppid = gRailPpid[i];
    gPower.rails[i].address = gRailAddress[i];
  }
  if (!mapWindows()) {
    stage(-8, "level 2: the windows could not be mapped; nothing was written");
    unmapWindows();
    return;
  }
  // The lines level 4 starts holding at the boot loader's doorbell (note(), deferStart) come out on every way out of the ladder.
  struct LadderExit {
    ~LadderExit()
    {
      levelEnd();
      deferFlush();
    }
  } ladderExit;
  // One pass of the levels at the boot, another after each restart (the firmware died, a level failed, the wake from a system
  // sleep): the chip is powered down between two passes and every level's state is as at the boot.
  uint32_t pass = 0;
  do runPass(++pass);
  while (restartWait(pass));
  reportStack("the ladder's end");
}

// One pass of the ladder from level 2: the boot's, or a restart's. gPass says how it ended.
void Sm8750Wifi::runPass(uint32_t pass)
{
  PassEnd &e = gPass;
  e.pass = pass;
  e.level = 0;
  e.failed = e.opened = false;
  e.level7At = 0;
  e.profileAt = 0;
  // A stop asked for (a system sleep) between two levels: the chip is given up before the next one begins.
  auto stopAsked = [&]() {
    if (!__atomic_load_n(&gStopRequested, __ATOMIC_SEQ_CST) && !gUserControl.radioStop()) return false;
    note("level %d: done, but a stop was asked for (%s): the next level does not begin", e.level, gStopWhy);
    safeOff(gHw);
    chipPut();
    e.failed = true;
    return true;
  };
  if (stopAsked()) return;
  reportStack("level 2 begins");
  note("level 2: the six PMU rails, PERST# low, WLAN_EN; the PHY's two LDOs are read only (one is the UFS PHY's PLL)");
  // Serialize the PMU rail request and WLAN_EN against the other radio.
  for (unsigned i = 0; i < kRailCount; ++i) gWcn.rails.ppid[i] = gRailPpid[i];
  gWcn.rails.retained_vote_fields = &gAppliedPmuFields;
  bool ranPowerUp = false;
  int rc = sm8750_wcn_pmu_lock(&gWcn.rails, 1);
  if (!rc) {
    rc = sm8750_wcn_rails_get(&gWcn.rails, SM8750_WCN_WLAN);
    for (unsigned i = 0; i < kRailCount; ++i) {
      const auto &r = gWcn.rails.rail[i];
      note("PMIC %s ppid=%03x pre=%u:%u/%02x/%02x post=%u:%u/%02x/%02x VSET/EN/MODE sent_mv=%u sent_en=%u rc=%d",
           kRails[i].cmdDb, r.ppid, r.read, r.millivolts, r.enable, r.mode,
           r.read_after, r.millivolts_after, r.enable_after, r.mode_after, r.voted, r.sent_enable, r.rc);
    }
    if (rc) {
      gPower.step = gWcn.rails.step ? gWcn.rails.step : -kStepRailsRead;
      gPower.error = rc == Sm8750WcnBusy ? kErrRailVote : rc;
    } else {
      ranPowerUp = true;
      rc = powerUp(gPower, gHw);
      if (rc) wcnPut();
    }
    sm8750_wcn_pmu_lock(&gWcn.rails, 0);
  } else {
    gPower.step = -kStepRailsRead;
    gPower.error = kErrRailVote;
    note("level 2: the PMU lock stayed held by %#x (Sm8750Bluetooth): nothing written", sm8750_wcn_load(&sm8750_wcn_pmu_owner));
  }
  if (ranPowerUp) reportPower(gPower);
  else note("PMU failed before pin sequencing: rc=%d step=%d", rc, gPower.step);
  reportSpmiLock("level 2");
  writeSummary("level 2");
  e.level = 2;
  if (rc) {
    stage(gPower.step, "level 2 stopped here");
    note("level 2: FAILED at step %d (%s): WLAN_EN is low and PERST# asserted; nothing above this level ran", gPower.step,
         errorName(gPower.error));
    e.failed = true;
    return;
  }
  gChipHeld = true;
  note("level 2: done (rails voted, WLAN_EN high, PERST# low, SW_CTRL in %u)", gPower.swCtrlIo & 1u);
  if (stopAsked()) return;

  // ---- level 3 ---------------------------------------------------------------------------------------------------------
  // The DMA path's bandwidth before the controller's clocks, as pcie-qcom does (WifiHw.h: the PCIe NoC's bus clock manager).
  reportStack("level 3 begins");
  nocVote(true);
  static LinkState gLadderLinkState;   // static: the ladder's stack stays small
  LinkState &link = gLadderLinkState;
  renew(link);
  rc = linkUp(link, gPower, gHw);
  reportLink(link);
  writeSummary("level 3");
  char state[200];
  snprintf(state, sizeof state, "step %d%s%s link %s gen %u bar %llu KiB at %#llx", link.step,
           link.error ? " error " : "", link.error ? errorName(link.error) : "",
           (link.debug1 & kPortDebug1LinkUp) ? "up" : "down", (link.linkStatus >> 16) & 0xfu,
           (unsigned long long)(link.barBytes / 1024), (unsigned long long)link.barAddress);
  setProperty("sm8750-wifi-link", state);
  e.level = 3;
  if (rc) {
    stage(link.step, "level 3 stopped here");
    note("level 3: FAILED at step %d (%s): WLAN_EN is low and PERST# asserted", link.step, errorName(link.error));
    chipPut();
    e.failed = true;
    return;
  }
  note("level 3: done (L0 at Gen%u x%u, the endpoint answers 17cb:110e, BAR0 %llu KiB at %#llx)", (link.linkStatus >> 16) & 0xfu,
       (link.linkStatus >> 20) & 0x3fu, (unsigned long long)(link.barBytes / 1024), (unsigned long long)link.barAddress);
  // The endpoint's SMMU stream is set up once: the controller's reset in a restart's level 3 leaves the SMMU as it was (and its
  // translation, iovaWindow below, in place).
  if (pass > 1) {
    note("level 3: the SMMU's stream for the endpoint is kept from pass 1");
  } else {
    stage(kStepBar + 1, "the SMMU: the endpoint's stream through a bypass context bank");
    if (!smmuStream(kStreamEndpoint)) {
      stage(-(kStepBar + 1), "level 3: the endpoint's SMMU stream was not set up; no DMA is started");
      safeOff(gHw);
      chipPut();
      e.failed = true;
      return;
    }
  }
  if (stopAsked()) return;

  // ---- level 4 ---------------------------------------------------------------------------------------------------------
  reportStack("level 4 begins");
  stage(400, "level 4: the DMA window, BAR0's MHI registers, the firmware over BHI/BHIe");
  e.level = 4;
  if (!dmaWindow()) {
    stage(-400, "level 4: no DMA window; nothing was given to the endpoint");
    safeOff(gHw);
    chipPut();
    e.failed = true;
    return;
  }
  static bool iovaReady;   // the window's translation, once (a restart keeps it)
  if (gArgs.iova && !iovaReady) {
    if (!iovaWindow()) {
      stage(-400, "level 4: the window's 32-bit addresses were not set up; nothing was given to the endpoint");
      safeOff(gHw);
      chipPut();
      e.failed = true;
      return;
    }
    iovaReady = true;
  }
  levelBegin(4, kLevelDeadlineMs);
  rc = level4(link);
  levelEnd();
  writeSummary("level 4");
  stage(rc ? -401 : 401, rc ? "level 4 stopped before mission mode" : "level 4: the firmware runs (mission mode)");
  note("level 4: %s", rc ? "the chip did not reach mission mode" : "the chip is in mission mode");
  if (rc) {
    chipPut();   // level 4's failures end in safeOff: WLAN_EN low
    e.failed = true;
    return;
  }
  if (stopAsked()) return;

  // ---- level 5 ---------------------------------------------------------------------------------------------------------
  reportStack("level 5 begins");
  levelBegin(5, kLevelDeadlineMs);
  rc = level5();
  levelEnd();
  if (rc) chipPut();   // level 5's failures end in safeOff too
  writeSummary("level 5");
  e.level = 5;
  stage(rc ? -504 : 504, rc ? "level 5 stopped before the firmware was ready" : "level 5: the firmware is ready");
  note("level 5: %s; %s", rc ? "the firmware did not become ready" : "the firmware is ready",
       rc ? "the pass ends here" : "level 6 follows: the copy engine, the transport and a passive scan");
  if (rc) {
    e.failed = true;
    return;
  }
  if (stopAsked()) return;

  // ---- level 6 ---------------------------------------------------------------------------------------------------------
  levelBegin(6, kLevel6Ms + 5000);   // its own bound comes first
  reportStack("level 6 begins");
  rc = level6(this);
  levelEnd();
  if (rc) chipPut();   // level 6's failures end in safeOff as well
  writeSummary("level 6");
  e.level = 6;
  stage(rc ? -613 : 613, rc ? "level 6 stopped before the scan was done" : "level 6: the scan is done");
  note("level 6: %s; %s", rc ? "the scan did not finish" : "the scan is done",
       rc ? "the pass ends here"
          : gLink.step == kLinkHandOff ? "level 7 joins on its virtual device" : "this driver stopped the scan, so level 7 has no virtual device");
  if (rc) {
    e.failed = true;
    return;
  }
  if (gLink.step == kLinkHandOff) {
    // ---- level 7 -------------------------------------------------------------------------------------------------------
    __atomic_store_n(&gRadioUsable, 1u, __ATOMIC_SEQ_CST);   // scans and joins are served from here
    reportStack("level 7 begins");
    e.level = 7;
    rc = level7(this);
    writeSummary("level 7");
    stage(rc ? -718 : 718, rc                  ? "level 7 stopped before its end"
                           : gL7EndedOnRequest ? "level 7: stopped on request (a suspend or a shutdown), its normal end"
                                               : "level 7: the join ran to its end");
    if (rc) e.failed = true;
    if (gChipDead) {
      crashReport("level 7");
      safeOff(gHw);
      chipPut();
    }
  }
  // The device may idle again (the wake doorbell back to 0, as the MHI host's last release does): nothing answers it after this
  // thread is gone.
  if (!gChipDead)
    note("level %d: device wake %s", e.level, mhiDevWake(gMhiIo, gMhiRegLen, false) ? "released (the chip may idle)" : "not released");
}

// Between two passes: why the pass ended, the chip powered down, the wait (a back-off; a system
// sleep's park until its wake; or, after a normal end with the chip left on, nothing until a sleep), and every level's state
// reset. False: the ladder ends (a shutdown, or the radio stopped until the next boot).
bool Sm8750Wifi::restartWait(uint32_t pass)
{
  constexpr uint32_t kRestartCap = 6;   // restarts in a row that did not bring Wi-Fi back
  static const uint32_t kRestartBackoffMs[kRestartCap] = {1000, 5000, 15000, 30000, 60000, 120000};
  enum Next { kNextSleep, kNextFailure, kNextIdle };
  const PassEnd &e = gPass;
  const uint64_t ended = nowMs();
  if (e.opened) gRestartRun = 0;   // Wi-Fi came back on this pass: the next failure starts the back-off afresh
  if (gRestarts && !e.opened)
    note("restart %u (%s) did not bring Wi-Fi back: pass %u ended at level %d%s", gRestarts, gRestartWhy, pass, e.level,
         gChipDead ? " (the firmware died)" : e.failed ? " (it failed)" : "");
  Next next = kNextIdle;
  const char *why = "its normal end";
  if (__atomic_load_n(&gStopRequested, __ATOMIC_SEQ_CST)) {
    next = kNextSleep;
    why = "a system sleep";
  } else if (gChipDead) {
    next = kNextFailure;
    why = "the firmware died";
  } else if (e.failed && e.level == 7 && gSta.error == kStaErrNoProfile) {
    why = "no join profile came";   // nothing to restart for: the chip stays as it is
  } else if (e.failed) {
    next = kNextFailure;
    why = e.level == 7 ? "level 7 failed (the link to the firmware stopped)" : "a level failed";
  }
  bool capped = false;
  uint32_t waitMs = 0;
  if (next == kNextFailure) {
    if (gRestartRun >= kRestartCap) {
      capped = true;
      note("restart: %u restart(s) in a row did not bring Wi-Fi back: the radio stays down until the next wake from a system "
           "sleep",
           gRestartRun);
    } else {
      waitMs = kRestartBackoffMs[gRestartRun];
    }
    // after a failure the chip may still be on (level 7's link stopped): it is powered down now in any case
    chipDown();
  }
  bool chipOn = gChipHeld;   // after a normal end the chip is on (the firmware idle); a sleep parks it below
  if (next == kNextFailure && !capped)
    note("restart: pass %u ended at level %d (%s): the radio is powered down and the ladder runs again from level 2 in %u ms "
         "(restart %u, %u in a row of at most %u)",
         pass, e.level, why, waitMs, gRestarts + 1, gRestartRun + 1, kRestartCap);
  else if (next == kNextIdle)
    note("restart: pass %u ended at level %d (%s): the radio stays as it is until a system sleep", pass, e.level, why);
  // The wait. A system sleep parks the radio (powered down) and only its wake ends the wait; a back-off ends by itself.
  const bool untilWake = next != kNextFailure || capped;
  const uint64_t until = ended + waitMs;
  bool parked = false, woke = false, userParked = false, userRestart = false;
  for (;;) {
    const uint32_t seen = gWork.now();
    if (__atomic_load_n(&gRadioStopped, __ATOMIC_ACQUIRE)) {   // a shutdown: stopRadio powered the radio down, unless the ladder still had it (then here)
      if (__atomic_load_n(&gStopLeftToLadder, __ATOMIC_SEQ_CST) && gChipHeld) chipDown();
      return false;
    }
    const uint32_t idleUser = gUserControl.read();
    if (gUserControl.pending(idleUser) && !(idleUser & WifiUserControl::kCycle))
      gUserControl.stopped(idleUser);  // level7/its station have ended
    if (gUserControl.radioStop() && (!userParked || (idleUser & WifiUserControl::kCycle))) {
      if (chipOn) { chipDown(); chipOn = false; }
      const uint32_t user = gUserControl.read();
      const bool off = gWin[kWinTlmm].va && wifiOffPins(gHw);
      if (off && (!userParked || (user & WifiUserControl::kCycle))) {
        note("Sm8750WifiPowerLifecycleV1 radio off: WLAN_EN low, PERST asserted, scans stopped serial %u",
             WifiUserControl::serial(user));
        setProperty("sm8750-wifi-user-radio", "off: WLAN_EN low, scans stopped");
      } else if (!off && !userParked) {
        note("Sm8750WifiPowerLifecycleV1 radio off readback failed serial %u", WifiUserControl::serial(user));
      }
      if (off) gUserControl.radioOff(user);
      userParked = true;
    }
    if (userParked && WifiUserControl::power(gUserControl.read()) && !gUserControl.radioStop() &&
        !__atomic_load_n(&gStopRequested, __ATOMIC_SEQ_CST)) {
      userRestart = true;
      break;
    }
    const uint32_t parkUser = gUserControl.read();
    if (userParked && !__atomic_load_n(&gStopRequested, __ATOMIC_SEQ_CST)) {
      if (parkUser & WifiUserControl::kCycle) {
        gWork.wait(seen, kOffPinRetryMs);
        continue;
      }
      if (!WifiUserControl::power(parkUser)) {
        gWork.wait(seen, kUntilKicked);
        continue;
      }
    }
    if (__atomic_load_n(&gStopRequested, __ATOMIC_SEQ_CST)) {
      if (!parked) {
        if (chipOn) {
          chipDown();
          chipOn = false;
        } else {
          const PcieSleepState pcieDown = pcieDownNow();
          IOLog("Sm8750Wifi: pcie0 sleep: down %u gdsc %08x/%08x clkref %08x\n",
                pcieDown.ok(), pcieDown.gdscAfter, pcieDown.phyGdscAfter, pcieDown.clkrefAfter);
        }
        parked = true;
        note("restart: the radio is parked for system sleep %u: WLAN_EN low and PERST# asserted, the rails given back; the "
             "wake brings it up again",
             gSleeps);
        __atomic_store_n(&gParked, 1u, __ATOMIC_SEQ_CST);
        __atomic_store_n(&gParkedFor, __atomic_load_n(&gSleeps, __ATOMIC_SEQ_CST), __ATOMIC_SEQ_CST);
      }
      // still parked: a later sleep's number too (review R12: a second kOff without a wake waits for its own number)
      __atomic_store_n(&gParkedFor, __atomic_load_n(&gSleeps, __ATOMIC_SEQ_CST), __ATOMIC_SEQ_CST);
      if (__atomic_load_n(&gWakes, __ATOMIC_SEQ_CST) >= __atomic_load_n(&gSleeps, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&gParked, 0u, __ATOMIC_SEQ_CST);
        __atomic_store_n(&gStopRequested, 0u, __ATOMIC_SEQ_CST);
        // a new sleep between that wake and the clear above: its stop is asked for again, and the radio parked again
        if (__atomic_load_n(&gWakes, __ATOMIC_SEQ_CST) < __atomic_load_n(&gSleeps, __ATOMIC_SEQ_CST)) {
          __atomic_store_n(&gStopRequested, 1u, __ATOMIC_SEQ_CST);
          parked = false;
          continue;
        }
        if (!WifiUserControl::power(gUserControl.read())) continue;
        woke = true;
        break;
      }
    } else {
      const auto request = joinRequest();
      if (request.canStart(nowMs()) && gUserControl.allowed(gUserControl.read())) {
        userRestart = true;
        break;
      }
      if (!untilWake && nowMs() >= until) break;
    }
    if (!untilWake && !__atomic_load_n(&gStopRequested, __ATOMIC_SEQ_CST)) {
      const uint64_t now = nowMs();
      if (now >= until) break;
      gWork.wait(seen, uint32_t(until - now));
    } else {
      gWork.wait(seen, kUntilKicked);
    }
  }
  if (__atomic_load_n(&gRadioStopped, __ATOMIC_ACQUIRE)) {   // a shutdown that came with the wake: no pass begins (review F6)
    if (__atomic_load_n(&gStopLeftToLadder, __ATOMIC_SEQ_CST) && gChipHeld) chipDown();
    return false;
  }
  // The restart.
  __atomic_add_fetch(&gRestarts, 1u, __ATOMIC_RELEASE);
  if (woke || userRestart) {
    ++gRestartsWake;
    gRestartRun = 0;   // a wake is a fresh start: the cap counts again from here
    gRestartWhy = userRestart ? "Wi-Fi user power on" : "the wake from a system sleep";
    if (woke) (void)rearmJoin();
    if (userRestart) {
      setProperty("sm8750-wifi-user-radio", "on: firmware restarting");
      note("Sm8750WifiPowerLifecycleV1 radio on: clean firmware restart");
    }
  } else {
    ++gRestartRun;
    if (gChipDead) ++gRestartsCrash;
    else ++gRestartsFail;
    gRestartWhy = why;
  }
  gRestartBegan = nowMs();
  char line[200];
  snprintf(line, sizeof line, "%u restart(s): %u at a wake, %u after the firmware died, %u after a failed level; the last: %s",
           gRestarts, gRestartsWake, gRestartsCrash, gRestartsFail, gRestartWhy);
  setProperty("sm8750-wifi-restarts", line);
  if (chipOn) chipDown();
  ladderReset();
  note("restart %u begins (%s), %llu ms after pass %u ended: every level's state as at the boot, the window's %u MiB free "
       "again; levels 2 to 8 follow",
       gRestarts, gRestartWhy, (unsigned long long)(gRestartBegan - ended), pass, gArena.bytes >> 20);
  deferPhase();
  return true;
}
