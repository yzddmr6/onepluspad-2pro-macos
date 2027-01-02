// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Leo Zhang. All rights reserved.
// Sm8750Sensors: the ADSP sensor hub of piano (SSC in msm/adsp/sensor_pd) for macOS 27, native at EL1, as a client of Sm8750Power's
// running DSP through package/include/Sm8750AdspContract.h (charging.md §9). Design and facts: docs/drivers/sensors.md. Never
// starts, stops or restarts the DSP, never votes a rail; requests follow DSP readiness (SensorsGuard.h, sensors.md §7).
// Without a non-zero sm8750-sensors the driver declines in probe() and maps nothing. With it, in this order:
//   the FastRPC channel registered (Sm8750Power answers the DSP's open, the state Linux keeps from boot) and a QRTR port following
//   service 400; the sensor pack read from the ESP and checked;
//   the FastRPC reverse file service (SensorsRpc.c): the arena mapped, the four streams through one stage-1 bank, attach to the sensors PD, the
//   listener, every DSP file call answered from the pack in memory, writes declined; the guard's tokens before the attach, its decline
//   while it waits; between the attach and the listening a deadline and, at any stop, the session released first (sensors.md §7 rule 7:
//   the PD is never left waiting);
//   the SNS client (SensorsClient.c): SUID lookups and attributes, the sensor list published;
//   the streams (SensorsStream.c, sensors.md §5c): the ambient light on change and the accelerometer at 10 Hz, each on a QRTR port (a
//   QMI client) of its own, only while a consumer needs it (the light: native IOHIDEventService clients and the display on; the
//   accelerometer: sm8750-rotated (sm8750-rotate), the display on, or a streaming camera); sm8750-sensors-lux,
//   -edge, -seq published; joins the power tree: a system sleep disables both first (a port closed if the hub does not answer in time).
// Properties on the Sm8750Sensors service (stable; sensors.md §5 lists them with their units).
//
// Ambient light reference: DylanVanAssche/libssc 0cf77b93b55752da34dca2dcecc06fca8665184b
// (src/libssc-sensor-light.c): SSC "ambient_light" QMI 0x190 event 1025 reports calibrated
// illuminance in lux as an IEEE-754 float in data[0].
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <LogLine.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IONotifier.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/hidevent/IOHIDEventService.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <stdarg.h>
#include <Sm8750AdspContract.h>
#include <Sm8750PowerContract.h>
#include <Sm8750SensorsContract.h>
#include "BootArg.h"
#include <Sm8750DisplayFollow.h>
#include "SensorsColour.h"
#include "SensorsReport.h"
extern "C" {
#include "FatVolume.h"
#include "SensorsClient.h"
#include "SensorsGuard.h"
#include "SensorsHealth.h"
#include "SensorsLoad.h"
#include "SensorsPolicy.h"
#include "SensorsRpc.h"
#include "SensorsStream.h"
#include "SensorsText.h"
// NativeUfs (package/NativeUfs): GPT lookup by name and 4096-byte block reads of any LUN, read only.
extern int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks);
extern int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst);
// Post-mortem breadcrumb (also in the console log): the last stage reached, negative when it failed there.
volatile int32_t sm8750_sensors_stage = 0;
}
#include <SmmuStage1Window.h>
#include <Sm8750SmmuLock.h>

class Sm8750AlsService : public IOHIDEventService {
  OSDeclareDefaultStructors(Sm8750AlsService)
  IOWorkLoop *workLoop_ = nullptr;
  OSString *transport_ = nullptr;
  OSString *manufacturer_ = nullptr;
  OSString *product_ = nullptr;
  OSArray *usagePairs_ = nullptr;
  uint32_t lux_ = 0;
  SsReading light_ = {};
  bool hasSample_ = false;
  IOTimerEventSource *timer_ = nullptr;
  SrGate gate_ = {};

  IOHIDEvent *makeEvent() const;
  void report(int now, uint64_t dueUs);
  static void reportDue(OSObject *owner, IOTimerEventSource *);
  static IOReturn intervalAction(OSObject *owner, void *arg0, void *, void *, void *);
  static IOReturn publishAction(OSObject *owner, void *arg0, void *arg1, void *, void *);
  static IOReturn clearAction(OSObject *owner, void *, void *, void *, void *);
  static IOReturn copyAction(OSObject *owner, void *arg0, void *, void *, void *);
  IOHIDEvent *copyCurrentEvent();

 protected:
  void free() override;
  bool handleStart(IOService *provider) override;
  OSString *getTransport() override;
  OSString *getManufacturer() override;
  OSString *getProduct() override;
  OSArray *getDeviceUsagePairs() override;
  UInt32 getPrimaryUsagePage() override;
  UInt32 getPrimaryUsage() override;
  IOHIDEvent *copyMatchingEvent(OSDictionary *matching) override;

 public:
  bool configure(const char *vendor, const char *product);
  IOWorkLoop *getWorkLoop() const override;
  IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *matching = nullptr, IOOptionBits options = 0) override;
  IOReturn setProperties(OSObject *properties) override;
  void publishReading(uint32_t lux, const SsReading &light);
  void clearReading();
};

namespace {

// ------------------------------------------------------------------------------------------------------------ arguments, time
uint32_t gRotateAgent;   // sm8750-rotate: sm8750-rotated exits at 0

uint64_t nowMs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000;
}

uint64_t nowUs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000;
}

void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  erhai_log::vlogf("Sm8750Sensors: ", fmt, ap);
  va_end(ap);
}

void stage(int32_t value, const char *what)
{
  sm8750_sensors_stage = value;
  note("%s %d: %s", value < 0 ? "FAILED at stage" : "stage", value < 0 ? -value : value, what);
}

// Events of a thread: bits set by any thread (also Sm8750Power's DSP thread: no lock, only an atomic or and a wakeup), waited on
// with a deadline (Sm8750Adsp's pattern).
volatile uint32_t gMainEvents, gRpcEvents;
enum : uint32_t { kEvChannel = 1, kEvResponse = 2, kEvSns = 4, kEvPacket = 8, kEvPack = 16, kEvPower = 32, kEvConditions = 64 };

void wake(volatile uint32_t *events, uint32_t bits)
{
  __atomic_fetch_or(events, bits, __ATOMIC_ACQ_REL);
  thread_wakeup((event_t)events);
}

uint32_t waitEvents(volatile uint32_t *events, uint32_t ms)
{
  uint64_t deadline;
  clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
  for (;;) {
    uint32_t bits = __atomic_exchange_n(events, 0, __ATOMIC_ACQ_REL);
    if (bits) return bits;
    const uint64_t now = mach_absolute_time();
    if (now >= deadline) return 0;
    uint64_t left = 0;
    absolutetime_to_nanoseconds(deadline - now, &left);
    assert_wait_timeout((event_t)events, THREAD_UNINT, uint32_t(left / 1000000) + 1, kMillisecondScale);
    bits = __atomic_exchange_n(events, 0, __ATOMIC_ACQ_REL);
    if (bits) {clear_wait(current_thread(), THREAD_AWAKENED); return bits;}
    thread_block(THREAD_CONTINUE_NULL);
  }
}

// ------------------------------------------------------------------------------------------------------------ the guard
IOLock *gGuardLock;
SgGuard gGuard;

int guardState()
{
  IOLockLock(gGuardLock);
  const int s = gGuard.state;
  IOLockUnlock(gGuardLock);
  return s;
}
int guardMayRequest()
{
  IOLockLock(gGuardLock);
  const int ok = sg_may_request(&gGuard, nowMs());
  IOLockUnlock(gGuardLock);
  return ok;
}
void guardResult(int ok)
{
  IOLockLock(gGuardLock);
  sg_result(&gGuard, ok, nowMs());
  IOLockUnlock(gGuardLock);
}
int guardAdmit()
{
  IOLockLock(gGuardLock);
  const int serve = sg_serve_files(&gGuard);
  IOLockUnlock(gGuardLock);
  return serve;
}

// ------------------------------------------------------------------------------------------------------------ MMIO, the SMMU
inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}
inline void wr32(uintptr_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]" ::"r"(v), "r"(a) : "memory"); }
inline void dsb() { __asm__ volatile("dsb sy" ::: "memory"); }

void cleanCache(const void *p, size_t bytes)
{
  uint64_t ctr = 0;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
  const uintptr_t line = 4ull << ((ctr >> 16) & 15u);
  for (uintptr_t at = uintptr_t(p) & ~(line - 1); at < uintptr_t(p) + bytes; at += line)
    __asm__ volatile("dc cvac, %0" ::"r"(at) : "memory");
  dsb();
}

constexpr uint64_t kSmmu = PS_SMMU_BASE, kSmmuBytes = PS_SMMU_BYTES;   // the apps SMMU (arm-smmu-500), as Sm8750Wifi's WifiHw.h
constexpr sm8750smmu::stage1::WindowConfig kSensorsWindow{
    uint32_t(PS_ARENA_IOVA), uint32_t(SSR_ARENA_BYTES / sm8750smmu::stage1::kL2BlockBytes)};
static_assert(kSensorsWindow.valid() && kSensorsWindow.windowBytes() == SSR_ARENA_BYTES,
              "sensors stage-1 window must cover SSR_ARENA_BYTES");
IOMemoryMap *gSmmuMap;
uintptr_t gSmmuVa;
IOBufferMemoryDescriptor *gArenaDesc, *gTableDesc;
uint64_t gTablePa;
uint32_t smmuRead(uint32_t off) { return rd32(gSmmuVa + off); }
void smmuWrite(uint32_t off, uint32_t v) { wr32(gSmmuVa + off, v); dsb(); }

bool mapSmmu()
{
  if (gSmmuVa) return true;
  IODeviceMemory *m = IODeviceMemory::withRange(kSmmu, kSmmuBytes);
  IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  if (!map) return false;
  gSmmuMap = map;
  gSmmuVa = uintptr_t(map->getVirtualAddress());
  return true;
}

// The sensors PD's stream ids, both ids of each masked entry.
constexpr uint16_t kStreams[4] = {PS_STREAM_A, PS_STREAM_A | PS_STREAM_A_MASK, PS_STREAM_B, PS_STREAM_B | PS_STREAM_B_MASK};

char gSmmuText[200] = "not read";

// The plan only (every access a load).
void surveySmmu()
{
  if (!mapSmmu()) {strlcpy(gSmmuText, "cannot map the apps SMMU", sizeof gSmmuText); return;}
  const sm8750smmu::stage1::Plan p = sm8750smmu::stage1::plan(kStreams, 4u, kSmmuBytes, smmuRead);
  if (p.error) {
    note("SMMU stage-1 survey failed: %s", p.error);
    snprintf(gSmmuText, sizeof gSmmuText, "stage-1 plan failed: %s", p.error);
    return;
  }
  note("SMMU stage-1 survey: bank %u (ASID %u, %u stream groups, OAS idx %u) for %#x/%#x/%#x/%#x",
       p.bank, p.bank, p.matchCount, p.pasize, kStreams[0], kStreams[1], kStreams[2], kStreams[3]);
  snprintf(gSmmuText, sizeof gSmmuText, "stage-1 bank %u (%u groups) planned for %#x/%#x/%#x/%#x",
           p.bank, p.matchCount, kStreams[0], kStreams[1], kStreams[2], kStreams[3]);
}

// The file service's prepare, just before the first attach. All four streams or none: a stream left out would have no
// translation for the arena, and the DSP chooses which one it uses.
int applySmmu()
{
  if (!gTablePa || !mapSmmu()) return -12;
  Sm8750AppsSmmuGuard guard(0x53454e31u);
  if (!guard.held) return -16;
  const sm8750smmu::stage1::Plan p = sm8750smmu::stage1::plan(kStreams, 4u, kSmmuBytes, smmuRead);
  if (p.error) {
    note("SMMU stage-1 plan failed: %s", p.error);
    snprintf(gSmmuText, sizeof gSmmuText, "stage-1 plan failed: %s", p.error);
    return -16;
  }
  // ARM SMMUv2 TLB sync timeout (100 ms, matching drivers/soc/audio/PcmDma.cpp and Sm8750Wifi/WifiSmmuWindow.h).
  const uint64_t deadline = nowMs() + 100u;
  bool rolledBack = true;
  const char *failure = sm8750smmu::stage1::apply(
      p, gTablePa, kSensorsWindow.tableBytes(), smmuRead, smmuWrite,
      [deadline] { return nowMs() >= deadline; }, &rolledBack);
  if (failure) {
    note("SMMU stage-1 apply failed (bank %u): %s (rolledBack=%u)", p.bank, failure, rolledBack ? 1u : 0u);
    snprintf(gSmmuText, sizeof gSmmuText, "stage-1 apply failed: %s", failure);
    return -16;
  }
  note("SMMU stage-1 active: bank %u (ASID %u, %u groups) IOVA %#llx + %#x",
       p.bank, p.bank, p.matchCount, (unsigned long long)PS_ARENA_IOVA, SSR_ARENA_BYTES);
  snprintf(gSmmuText, sizeof gSmmuText, "stage-1 bank %u (%u groups) IOVA %#llx",
           p.bank, p.matchCount, (unsigned long long)PS_ARENA_IOVA);
  return 0;
}

// ------------------------------------------------------------------------------------------------------------ the pack (the ESP)
struct Partition {
  uint32_t lun;
  uint64_t first;
  uint64_t cached;
  uint8_t block[4096];
};

int partitionRead(void *context, uint64_t offset, void *to, size_t length)
{
  Partition *p = static_cast<Partition *>(context);
  uint8_t *out = static_cast<uint8_t *>(to);
  while (length) {
    const uint64_t lba = offset / 4096;
    const size_t within = size_t(offset % 4096);
    if (!within && length >= 4096) {
      const uint32_t n = length / 4096 > 256 ? 256 : uint32_t(length / 4096);
      if (!native_ufs_part_read(p->lun, p->first + lba, n, out)) return -1;
      out += size_t(n) * 4096;
      offset += uint64_t(n) * 4096;
      length -= size_t(n) * 4096;
      continue;
    }
    if (p->cached != lba) {
      p->cached = ~0ull;
      if (!native_ufs_part_read(p->lun, p->first + lba, 1, p->block)) return -1;
      p->cached = lba;
    }
    const size_t take = 4096 - within < length ? 4096 - within : length;
    memcpy(out, p->block + within, take);
    out += take;
    offset += take;
    length -= take;
  }
  return 0;
}

uint8_t *gPack;
uint32_t gPackBytes, gPackBits;
SspPack gPackTable;
volatile int32_t gPackState = -1;   // -1 not yet, else SL_*
char gPackText[160] = "not read";

void loadPack()
{
  uint32_t lun = 0;
  uint64_t first = 0, blocks = 0;
  // NativeUfs matches the same root device at a higher probe score and starts first, so its bring-up is decided by now.
  if (!native_ufs_part_find(SL_PARTITION, &lun, &first, &blocks)) {
    strlcpy(gPackText, "no ESP partition (\"" SL_PARTITION "\" not in the UFS partition tables, or the UFS host is down)", sizeof gPackText);
    note("pack: %s", gPackText);
    __atomic_store_n(&gPackState, SL_NOT_FOUND, __ATOMIC_RELEASE);
    wake(&gRpcEvents, kEvPack);
    return;
  }
  Partition *part = IOMallocType(Partition);
  FatVolume *volume = IOMallocType(FatVolume);
  int rc = SL_READ;
  if (part && volume) {
    part->lun = lun;
    part->first = first;
    part->cached = ~0ull;
    FatFile f;
    if (fat_mount(volume, blocks * 4096, partitionRead, part)) {
      rc = SL_NOT_FAT;
    } else if (fat_open(volume, SL_PATH, &f) || f.directory) {
      rc = SL_NOT_FOUND;
    } else if (f.size > SL_MAX_BYTES || f.size < SSP_HEADER) {
      rc = f.size > SL_MAX_BYTES ? SL_TOO_BIG : SL_INVALID;
    } else if (!(gPack = static_cast<uint8_t *>(IOMallocData(f.size)))) {
      rc = SL_READ;
    } else {
      uint32_t size = 0;
      rc = sl_load(volume, SL_PATH, gPack, f.size, &size, &gPackTable);
      if (rc == SL_OK) {
        gPackBytes = size;
        gPackBits = sl_contents(&gPackTable);
        snprintf(gPackText, sizeof gPackText, "ok: %u entries, %u bytes;%s%s%s%s; from the ESP", gPackTable.count, gPackBytes,
                 gPackBits & SL_HAS_REG_CONFIG ? " sns_reg_config" : " NO sns_reg_config",
                 gPackBits & SL_HAS_JSON_LIST ? " json.lst" : " NO json.lst",
                 gPackBits & SL_HAS_REGISTRY ? " registry" : " NO registry (stock defaults)",
                 gPackBits & SL_HAS_SOC0 ? " soc0" : " NO soc0");
      } else {
        IOFreeData(gPack, f.size);
        gPack = nullptr;
      }
    }
  }
  if (part) IOFreeType(part, Partition);
  if (volume) IOFreeType(volume, FatVolume);
  if (rc != SL_OK) snprintf(gPackText, sizeof gPackText, "%s (%s on the ESP)", sl_error_name(rc), SL_PATH);
  note("pack: %s", gPackText);
  __atomic_store_n(&gPackState, rc, __ATOMIC_RELEASE);
  wake(&gRpcEvents, kEvPack);
}

// ------------------------------------------------------------------------------------------------------------ the file service
SsrCore *gCore;
Sm8750AdspChannel *gChannel;
uint8_t *gArena, *gBounce, *gShadow;   // gShadow: the DSP's calls served in normal memory (SensorsRpc.h, SSR_SHADOW_BYTES)
volatile uint32_t gChannelUp, gChannelUps;
char gArenaText[200] = "not mapped";

void channelState(void *, int up)   // Sm8750Power's DSP thread: record and wake only
{
  __atomic_store_n(&gChannelUp, up ? 1u : 0u, __ATOMIC_RELEASE);
  if (up) __atomic_fetch_add(&gChannelUps, 1u, __ATOMIC_ACQ_REL);
  if (gCore) ssr_core_channel(gCore, up);
  wake(&gRpcEvents, kEvChannel);
  wake(&gMainEvents, kEvChannel);
}
void channelReceive(void *, const uint8_t *data, uint32_t length)
{
  if (gCore) ssr_core_receive(gCore, data, length);
  wake(&gRpcEvents, kEvResponse);
}

uint64_t opNow(void *) {return nowMs();}
int opSend(void *, const uint8_t *message, uint32_t length) {return sm8750_adsp_send(gChannel, message, length) ? -1 : 0;}
void opWait(void *, uint32_t ms) {waitEvents(&gRpcEvents, ms ? ms : 1);}
void opTrace(void *, const char *line) {note("rpc:%s%s", line[0] == ' ' ? "" : " ", line);}
void opPublish(void *) {dsb();}
int opPrepare(void *) {return applySmmu();}
int opPackSize(void *, uint64_t *size)
{
  const int32_t state = __atomic_load_n(&gPackState, __ATOMIC_ACQUIRE);
  if (state < 0) return SsrPackNotYet;
  *size = state == SL_OK ? gPackBytes : 0;
  return state == SL_OK ? SsrPackOk : state == SL_NOT_FOUND ? SsrPackAbsent : SsrPackError;
}
int opPackRead(void *, uint64_t offset, void *to, uint32_t length)
{
  if (!gPack || offset > gPackBytes || length > gPackBytes - offset) return -1;
  memcpy(to, gPack + offset, length);   // to: SensorsRpc's bounce buffer (normal memory)
  return 0;
}
void *opAlloc(void *, uint32_t bytes) {return IOMallocData(bytes);}
int opAdmit(void *) {return guardAdmit();}
// Session identity belongs to the RPC thread, not to the guard's next generation.
uint32_t gRpcLink, gRpcCharger;
bool gRpcIdentity;
int opTellable(void *)
{
  Sm8750AdspHealth h;
  sm8750_adsp_health(&h);
  return gRpcIdentity && h.version == SM8750_ADSP_HEALTH_VERSION && h.dsp_up && !h.fatal &&
         h.charger_pd == SG_CHARGER_UP && h.link_generation == gRpcLink && h.charger_generation == gRpcCharger;
}
const SsrOps kRpcOps = {nullptr, opNow, opSend, opWait, opTrace, opPublish, opPrepare, opPackSize, opPackRead, opAlloc, opAdmit,
                        opTellable};

// The arena: ordinary kernel memory, its pages wherever they are; the DSP sees one coherent range at PS_ARENA_IOVA.
bool mapArena()
{
  const char *why = nullptr;
  const uint32_t kPage = sm8750smmu::stage1::kPage;
  const uint32_t tableBytes = kSensorsWindow.tableBytes();
  auto *arenaDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
      kernel_task, IOOptionBits(kIODirectionInOut), SSR_ARENA_BYTES, 0x0000000ffffff000ULL);
  auto *tableDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
      kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous),
      tableBytes, 0x0000000ffffff000ULL);
  uint8_t *bounce = static_cast<uint8_t *>(IOMallocData(SSR_BOUNCE));
  uint8_t *shadow = static_cast<uint8_t *>(IOMallocData(SSR_SHADOW_BYTES));
  bool arenaPrepared = false, tablePrepared = false, ok = arenaDesc && tableDesc && bounce && shadow;
  if (ok) {
    arenaPrepared = arenaDesc->prepare() == kIOReturnSuccess;
    tablePrepared = tableDesc->prepare() == kIOReturnSuccess;
    ok = arenaPrepared && tablePrepared;
  }
  uint64_t tablePa = 0, firstPa = 0, lastPa = 0;
  uint64_t *tables = nullptr;
  uint8_t *arenaVa = nullptr;
  if (ok) {
    IOByteCount ptSpan = 0;
    tablePa = tableDesc->getPhysicalSegment(0, &ptSpan, kIOMemoryMapperNone);
    tables = static_cast<uint64_t *>(tableDesc->getBytesNoCopy());
    arenaVa = static_cast<uint8_t *>(arenaDesc->getBytesNoCopy());
    ok = tables && arenaVa && tablePa && ptSpan >= tableBytes &&
         sm8750smmu::stage1::initPageTables(kSensorsWindow, tables, tablePa, 1u);
  }
  if (ok) {
    for (uint32_t off = 0; off < SSR_ARENA_BYTES;) {
      IOByteCount segLen = 0;
      const uint64_t segPa = arenaDesc->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
      if (!segPa || (segPa & (kPage - 1u)) || segLen < kPage || (segLen & (kPage - 1u))) {
        why = "invalid physical segment";
        ok = false;
        break;
      }
      const uint32_t avail = segLen > SSR_ARENA_BYTES - off ? SSR_ARENA_BYTES - off : uint32_t(segLen);
      for (uint32_t d = 0; d < avail; d += kPage) {
        const uint32_t pageIdx = (off + d) / kPage;
        const uint64_t pagePa = segPa + d;
        if (!pageIdx) firstPa = pagePa;
        if (pageIdx == kSensorsWindow.totalPages() - 1u) lastPa = pagePa;
        if (!sm8750smmu::stage1::mapPage(kSensorsWindow, tables, pageIdx, pagePa, 1u)) {
          why = "stage-1 L3 map failed";
          ok = false;
          break;
        }
      }
      if (!ok) break;
      off += avail;
    }
  }
  if (ok) {
    ok = sm8750smmu::stage1::walk(kSensorsWindow, tables, tablePa, uint32_t(PS_ARENA_IOVA)) == firstPa &&
         sm8750smmu::stage1::walk(kSensorsWindow, tables, tablePa, uint32_t(PS_ARENA_IOVA) + SSR_ARENA_BYTES - kPage) == lastPa &&
         sm8750smmu::stage1::walk(kSensorsWindow, tables, tablePa, uint32_t(PS_ARENA_IOVA) + SSR_ARENA_BYTES) == 0u;
    if (!ok) why = "stage-1 table self-check failed";
  }
  if (!ok) {
    if (arenaPrepared) arenaDesc->complete();
    if (tablePrepared) tableDesc->complete();
    if (arenaDesc) arenaDesc->release();
    if (tableDesc) tableDesc->release();
    if (bounce) IOFreeData(bounce, SSR_BOUNCE);
    if (shadow) IOFreeData(shadow, SSR_SHADOW_BYTES);
    snprintf(gArenaText, sizeof gArenaText, "XNU stage-1 arena failed: %s", why ? why : "allocation");
    return false;
  }
  bzero(arenaVa, SSR_ARENA_BYTES);
  cleanCache(tables, tableBytes);
  cleanCache(arenaVa, SSR_ARENA_BYTES);
  gArenaDesc = arenaDesc;
  gTableDesc = tableDesc;
  gTablePa = tablePa;
  gArena = arenaVa;
  gBounce = bounce;
  gShadow = shadow;
  snprintf(gArenaText, sizeof gArenaText, "XNU DRAM -> IOVA %#llx + %#x (coherent stage-1, %u table pages)",
           (unsigned long long)PS_ARENA_IOVA, SSR_ARENA_BYTES, kSensorsWindow.tablePages());
  return true;
}

// ------------------------------------------------------------------------------------------------------------ the SNS ports
// Port 0 (gPort) carries the sensor list; each stream has a port of its own (a QMI client of its own at the hub). Every
// packet goes through one ring to the main thread, tagged with its port's source.
int gPort = -1;
struct Packet {
  uint32_t length, source;   // source: 0 the list, 1 + SS_LIGHT / SS_ACCEL
  uint8_t data[2048];
};
constexpr unsigned kRing = 32;
struct Ring {
  volatile uint32_t head, tail, dropped;   // head: the DSP thread's, tail: the main thread's
  Packet slot[kRing];
};
Ring *gRing;
const uint32_t kSources[1 + SS_STREAMS] = {0, 1 + SS_LIGHT, 1 + SS_ACCEL};

void snsServer(void *, int, uint32_t, uint32_t, uint32_t) { wake(&gMainEvents, kEvSns); }
void snsReceive(void *context, uint32_t, uint32_t, const uint8_t *data, uint32_t length)   // the DSP thread: copy and wake
{
  if (!gRing || length > sizeof gRing->slot[0].data) return;
  const uint32_t head = __atomic_load_n(&gRing->head, __ATOMIC_RELAXED), tail = __atomic_load_n(&gRing->tail, __ATOMIC_ACQUIRE);
  if (head - tail >= kRing) {__atomic_fetch_add(&gRing->dropped, 1u, __ATOMIC_RELAXED); return;}
  Packet &p = gRing->slot[head % kRing];
  memcpy(p.data, data, length);
  p.length = length;
  p.source = context ? *static_cast<const uint32_t *>(context) : 0;
  __atomic_store_n(&gRing->head, head + 1, __ATOMIC_RELEASE);
  wake(&gMainEvents, kEvPacket);
}
const Sm8750QrtrClient kSnsClient = {snsServer, snsReceive};

Sm8750QrtrServer gSns;
ScClient *gClient;
volatile int gTypesDirty;
unsigned gSnsLines;

uint64_t scNow(void *) {return nowMs();}
int scSend(void *, const uint8_t *data, uint32_t length)
{
  if (!gSns.up) return -1;
  return sm8750_qrtr_send(gPort, gSns.node, gSns.port, data, length) ? -1 : 0;
}
int scMayRequest(void *) {return guardMayRequest();}
void scResult(void *, int ok) {guardResult(ok);}
void scTrace(void *, const char *line)
{
  if (gSnsLines++ < 80) note("%s", line);
}
void scChanged(void *) {gTypesDirty = 1;}
const ScOps kScOps = {nullptr, scNow, scSend, scMayRequest, scResult, scTrace, scChanged};

// ------------------------------------------------------------------------------------------------------------ the streams
SsEngine *gEngine;
int gEdge = PS_EDGE_NONE;   // ssPublish's, for sm8750_sensors_edge()
bool gEdgeWanted;           // sm8750_sensors_want_edge()
int gStreamPort[SS_STREAMS] = {-1, -1};
Sm8750QrtrServer gStreamServer[SS_STREAMS];
IOService *gSelf;
Sm8750AlsService *gAlsService;
bool gAlsFailed;

void syncAlsService()
{
  if (gAlsService || gAlsFailed || !gEngine->ch[SS_LIGHT].found) return;
  const ScSensor &s = gClient->sensor[SC_LIGHT];
  const char *vendor = s.attr == SC_ATTR_READ && s.attrs.vendor[0] ? s.attrs.vendor : "Qualcomm";
  const char *product = s.attr == SC_ATTR_READ && s.attrs.name[0] ? s.attrs.name : "Ambient Light Sensor";
  Sm8750AlsService *als = OSTypeAlloc(Sm8750AlsService);
  if (!als || !als->configure(vendor, product) || !als->attach(gSelf)) {
    OSSafeReleaseNULL(als);
    gAlsFailed = true;
    note("light: failed to configure native IOHIDEventService");
    return;
  }
  if (!als->start(gSelf)) {
    als->detach(gSelf);
    OSSafeReleaseNULL(als);
    gAlsFailed = true;
    note("light: failed to start native IOHIDEventService");
    return;
  }
  gAlsService = als;
  note("light: native IOHIDEventService ready (vendor=%s product=%s)", vendor, product);
}

// A stream's own port, following service 400 like the list's; the engine starts the stream afresh on it.
void openStreamPort(int stream)
{
  gStreamServer[stream] = Sm8750QrtrServer{};
  gStreamPort[stream] = sm8750_qrtr_open(PS_QMI_SNS, SM8750_QRTR_ANY, &kSnsClient, const_cast<uint32_t *>(&kSources[1 + stream]));
  note("%s: QRTR port %d for service %#x (its own QMI client)", ss_stream_name(stream), gStreamPort[stream], PS_QMI_SNS);
  if (gStreamPort[stream] >= 0) ss_port_opened(gEngine, stream);
}

uint64_t ssNow(void *) {return nowMs();}
int ssSend(void *, int stream, const uint8_t *data, uint32_t length)
{
  const Sm8750QrtrServer &s = gStreamServer[stream];
  if (gStreamPort[stream] < 0 || !s.up) return -1;
  return sm8750_qrtr_send(gStreamPort[stream], s.node, s.port, data, length) ? -1 : 0;
}
void ssTrace(void *, const char *line) {note("%s", line);}   // the engine limits its own lines
void ssPublish(void *, const SsOutputs *o)
{
  // the values first, the sequence last: a consumer that sees the new sequence reads the new values
  gSelf->setProperty("sm8750-sensors-lux", uint64_t(o->lux), 32);
  gSelf->setProperty("sm8750-sensors-edge", ps_edge_name(o->edge));
  __atomic_store_n(&gEdge, o->edge, __ATOMIC_RELAXED);
  gSelf->setProperty("sm8750-sensors-light-valid", bool(o->light_valid));
  gSelf->setProperty("sm8750-sensors-light-session", uint64_t(o->light_session), 32);
  if (OSDictionary *d = OSDictionary::withCapacity(5)) {
    const char *keys[] = {"lux", "session", "seq", "kelvin"};
    const uint64_t values[] = {o->lux, o->light_session, o->seq, sfx_lux(o->light.kelvin, 1000)};
    for (unsigned i = 0; i < 4u; ++i) {
      if (OSNumber *n = OSNumber::withNumber(values[i], 64)) { d->setObject(keys[i], n); n->release(); }
    }
    d->setObject("valid", o->light_valid ? kOSBooleanTrue : kOSBooleanFalse);
    gSelf->setProperty("sm8750-sensors-light", d);
    d->release();
  }
  if (gAlsService && (o->changed & (SS_OUT_LIGHT_STATE | SS_OUT_LUX | SS_OUT_COLOUR))) {
    if (o->light_valid) gAlsService->publishReading(o->lux, o->light);
    else gAlsService->clearReading();
  }
  gSelf->setProperty("sm8750-sensors-seq", o->seq, 64);
  if (o->changed & SS_OUT_EDGE) gSelf->messageClients(kIOMessageServicePropertyChange);   // sm8750-rotated's interest notification
}
void ssClosePort(void *, int stream)
{
  if (gStreamPort[stream] < 0) return;
  sm8750_qrtr_close(gStreamPort[stream]);   // DEL_CLIENT: the hub drops this client's requests
  note("%s: QRTR port %d closed", ss_stream_name(stream), gStreamPort[stream]);
  gStreamPort[stream] = -1;
  gStreamServer[stream] = Sm8750QrtrServer{};
}

// The display's power is a condition of the streams.
sm8750display::Follow gDisplay;

void displayChanged(void *, int)
{
  wake(&gMainEvents, kEvConditions);
}

const char *gLightWhy = "?", *gAccelWhy = "?";

SsConditions readConditions()
{
  SsConditions c;
  c.display = gDisplay.state();   // unknown (not yet published) counts as on
  c.lid = -1;   // nothing reports it; display power gates the light stream
  if (gAlsService && gAlsService->isOpen()) {
    c.light_consumer = 1;
    gLightWhy = "IOHIDEventService client";
  } else {
    c.light_consumer = 0;
    gLightWhy = gAlsService ? "no HID client" : "no ALS service yet";
  }
  c.accel_consumer = gRotateAgent >= 1;
  c.accel_always = __atomic_load_n(&gEdgeWanted, __ATOMIC_RELAXED);
  gAccelWhy = c.accel_consumer ? "sm8750-rotated" : "no rotation agent (sm8750-rotate=0)";
  return c;
}

const SsOps kSsOps = {nullptr, ssNow, ssSend, scMayRequest, scResult, ssTrace, ssPublish, ssClosePort};

// The power contract (Sm8750PowerContract.h): kOff asks the thread to disable the streams and acknowledge (at most kSleepWaitMs, then
// the ports of streams not off are closed); kOn lets them start again.
volatile uint32_t gAsleep, gAckDue;
constexpr uint32_t kSleepWaitMs = 800;
// Retry released sessions with backoff; an unconfirmed release waits for a new channel.
void fileServiceStopped()
{
  static const char *const releases[] = {"no release needed", "released", "release refused", "release not answered", "release withheld"};
  const SsrStatus &s = gCore->status;
  const int r = s.release >= 0 && s.release <= SSR_RELEASE_WITHHELD ? s.release : 0;
  note("file service stopped: stage %d error %d frame %s inits %u: %s", s.stage, s.error, ssr_frame_name(s.frame), s.inits, releases[r]);
  guardResult(0);
  wake(&gMainEvents, kEvChannel);

}

}  // namespace

extern "C" int sm8750_sensors_edge(void) { return __atomic_load_n(&gEdge, __ATOMIC_RELAXED); }
extern "C" void sm8750_sensors_want_edge(bool on)
{
  __atomic_store_n(&gEdgeWanted, on, __ATOMIC_RELAXED);
  wake(&gMainEvents, kEvConditions);
}

extern "C" bool sm8750_sensors_file(const char *path, const uint8_t **bytes, uint32_t *size)
{
  if (__atomic_load_n(&gPackState, __ATOMIC_ACQUIRE) != SL_OK) return false;
  const int index = ssp_find(&gPackTable, path);
  SspEntry file;
  if (index < 0) return false;
  ssp_entry(&gPackTable, uint32_t(index), &file);
  *bytes = gPack + file.offset;
  *size = uint32_t(file.size);
  return !(file.flags & SSP_DIRECTORY);
}

OSDefineMetaClassAndStructors(Sm8750AlsService, IOHIDEventService)

bool Sm8750AlsService::configure(const char *vendor, const char *product)
{
  if (!init()) return false;
  workLoop_ = IOWorkLoop::workLoop();
  timer_ = workLoop_ ? IOTimerEventSource::timerEventSource(this, &Sm8750AlsService::reportDue) : nullptr;
  if (timer_ && workLoop_->addEventSource(timer_) != kIOReturnSuccess) OSSafeReleaseNULL(timer_);
  transport_ = OSString::withCString("SSC");
  manufacturer_ = OSString::withCString(vendor);
  product_ = OSString::withCString(product);
  OSDictionary *pair = OSDictionary::withCapacity(2);
  OSNumber *page = OSNumber::withNumber(65280ull, 32);
  OSNumber *usage = OSNumber::withNumber(4ull, 32);
  if (pair && page && usage &&
      pair->setObject("DeviceUsagePage", page) &&
      pair->setObject("DeviceUsage", usage)) {
    const OSObject *entry = pair;
    usagePairs_ = OSArray::withObjects(&entry, 1, 1);
  }
  OSSafeReleaseNULL(usage);
  OSSafeReleaseNULL(page);
  OSSafeReleaseNULL(pair);
  return workLoop_ && timer_ && transport_ && manufacturer_ && product_ && usagePairs_;
}

void Sm8750AlsService::free()
{
  if (timer_) {
    timer_->cancelTimeout();
    workLoop_->removeEventSource(timer_);
    OSSafeReleaseNULL(timer_);
  }
  OSSafeReleaseNULL(usagePairs_);
  OSSafeReleaseNULL(product_);
  OSSafeReleaseNULL(manufacturer_);
  OSSafeReleaseNULL(transport_);
  OSSafeReleaseNULL(workLoop_);
  IOHIDEventService::free();
}

IOWorkLoop *Sm8750AlsService::getWorkLoop() const { return workLoop_; }
OSString *Sm8750AlsService::getTransport() { return transport_; }
OSString *Sm8750AlsService::getManufacturer() { return manufacturer_; }
OSString *Sm8750AlsService::getProduct() { return product_; }
OSArray *Sm8750AlsService::getDeviceUsagePairs() { return usagePairs_; }
UInt32 Sm8750AlsService::getPrimaryUsagePage() { return 65280u; }
UInt32 Sm8750AlsService::getPrimaryUsage() { return 4u; }

bool Sm8750AlsService::handleStart(IOService *provider)
{
  if (!IOHIDEventService::handleStart(provider)) return false;
  setProperty("HIDServiceSupport", kOSBooleanTrue);
  setProperty("Built-In", kOSBooleanTrue);
  if (PS_LIGHT_RGB) setProperty("crgb", 1, 32);   // CoreBrightness: the events carry a colour, True Tone is available
  return true;
}

double doubleOf(uint32_t bits)
{
  float value;
  memcpy(&value, &bits, sizeof value);
  return value;
}

// CoreBrightness takes the colour from the XYZ components, and with a colour the lux from the illuminance rather than the level.
IOHIDEvent *Sm8750AlsService::makeEvent() const
{
  const uint64_t now = mach_absolute_time();
  if (!light_.kelvin) return IOHIDEvent::ambientLightSensorEvent(now, lux_);
  const double kelvin = doubleOf(light_.kelvin), lux = doubleOf(light_.lux);
  double xyz[3];
  sensors_colour_xyz(kelvin, lux, xyz);
  IOHIDEvent *ev = IOHIDEvent::ambientLightSensorEvent(now, lux_, kIOHIDEventColorSpaceXYZ, xyz[0], xyz[1], xyz[2]);
  if (ev) {
    ev->setDoubleValue(kIOHIDEventFieldAmbientLightSensorColorTemperature, kelvin);
    ev->setDoubleValue(kIOHIDEventFieldAmbientLightSensorIlluminance, lux);
  }
  return ev;
}

IOReturn Sm8750AlsService::copyAction(OSObject *owner, void *arg0, void *, void *, void *)
{
  auto *self = static_cast<Sm8750AlsService *>(owner);
  auto **out = static_cast<IOHIDEvent **>(arg0);
  *out = self->hasSample_ ? self->makeEvent() : nullptr;
  return kIOReturnSuccess;
}

IOHIDEvent *Sm8750AlsService::copyCurrentEvent()
{
  IOHIDEvent *ev = nullptr;
  workLoop_->runAction(&Sm8750AlsService::copyAction, this, &ev);
  return ev;
}

IOHIDEvent *Sm8750AlsService::copyEvent(IOHIDEventType type, IOHIDEvent *, IOOptionBits)
{
  return type == kIOHIDEventTypeAmbientLightSensor ? copyCurrentEvent() : nullptr;
}

IOHIDEvent *Sm8750AlsService::copyMatchingEvent(OSDictionary *)
{
  return copyCurrentEvent();
}

IOReturn Sm8750AlsService::publishAction(OSObject *owner, void *arg0, void *arg1, void *, void *)
{
  auto *self = static_cast<Sm8750AlsService *>(owner);
  if (self->isInactive()) return kIOReturnOffline;
  const uint32_t lux = uint32_t(uintptr_t(arg0));
  self->lux_ = lux;
  self->light_ = *static_cast<const SsReading *>(arg1);
  self->hasSample_ = true;
  self->setProperty("CurrentLuxValue", uint64_t(lux), 32);
  uint64_t due = 0;
  self->report(sr_reading(&self->gate_, nowUs(), &due), due);
  return kIOReturnSuccess;
}

// On the work loop: the newest reading now, or the timer for the interval's end.
void Sm8750AlsService::report(int now, uint64_t dueUs)
{
  if (now) {
    timer_->cancelTimeout();
    if (IOHIDEvent *ev = makeEvent()) {
      dispatchEvent(ev, 0);
      ev->release();
    }
  } else if (dueUs) {
    uint64_t at = 0;
    nanoseconds_to_absolutetime(dueUs * 1000, &at);
    timer_->wakeAtTime(at);
  }
}

void Sm8750AlsService::reportDue(OSObject *owner, IOTimerEventSource *)
{
  auto *self = static_cast<Sm8750AlsService *>(owner);
  uint64_t due = 0;
  if (!self->isInactive()) self->report(sr_due(&self->gate_, nowUs(), &due), due);
}

IOReturn Sm8750AlsService::intervalAction(OSObject *owner, void *arg0, void *, void *, void *)
{
  auto *self = static_cast<Sm8750AlsService *>(owner);
  const uint32_t us = uint32_t(uintptr_t(arg0));
  uint64_t due = 0;
  self->setProperty(kIOHIDSensorPropertyReportIntervalKey, uint64_t(us), 32);
  self->report(sr_interval(&self->gate_, us, nowUs(), &due), due);
  return kIOReturnSuccess;
}

// The HID event system sets the report interval its clients asked for (IOHIDEventDriver::setProperties takes it to a sensor's
// kHIDUsage_Snsr_Property_ReportInterval); the rest goes on to IOHIDEventService.
IOReturn Sm8750AlsService::setProperties(OSObject *properties)
{
  OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
  OSNumber *us = dict ? OSDynamicCast(OSNumber, dict->getObject(kIOHIDSensorPropertyReportIntervalKey)) : nullptr;
  if (us) workLoop_->runAction(&Sm8750AlsService::intervalAction, this, reinterpret_cast<void *>(uintptr_t(us->unsigned32BitValue())));
  const IOReturn ret = IOHIDEventService::setProperties(properties);
  return us ? kIOReturnSuccess : ret;
}

void Sm8750AlsService::publishReading(uint32_t lux, const SsReading &light)
{
  workLoop_->runAction(&Sm8750AlsService::publishAction, this, reinterpret_cast<void *>(uintptr_t(lux)), const_cast<SsReading *>(&light));
}

IOReturn Sm8750AlsService::clearAction(OSObject *owner, void *, void *, void *, void *)
{
  auto *self = static_cast<Sm8750AlsService *>(owner);
  sr_drop(&self->gate_);
  self->timer_->cancelTimeout();
  if (self->hasSample_) {
    self->hasSample_ = false;
    self->removeProperty("CurrentLuxValue");
  }
  return kIOReturnSuccess;
}

void Sm8750AlsService::clearReading()
{
  workLoop_->runAction(&Sm8750AlsService::clearAction, this);
}

// ------------------------------------------------------------------------------------------------------------ the service
class Sm8750Sensors : public IOService {
  OSDeclareDefaultStructors(Sm8750Sensors)
  void run();
  void runRpc();
  uint32_t runStreams(uint64_t now, int state);
  void publishTypes();
  void publishStatus(const SgDsp &d, const Sm8750AdspHealth &h);
  static void mainThread(void *self, wait_result_t);
  static void rpcThread(void *self, wait_result_t);

 public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  bool start(IOService *provider) override;
  IOReturn setPowerState(unsigned long state, IOService *device) override;
};

OSDefineMetaClassAndStructors(Sm8750Sensors, IOService)

IOService *Sm8750Sensors::probe(IOService *provider, SInt32 *score)
{
  if (!bootArg("sm8750-sensors") || !OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
  return IOService::probe(provider, score);
}

bool Sm8750Sensors::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  gRotateAgent = bootArg("sm8750-rotate");
  note("start: sm8750-rotate=%u; a client of ErhaiAdsp's DSP (Sm8750AdspContract.h): it never starts, stops or restarts the DSP",
       gRotateAgent);
  gSelf = this;
  registerService();   // consumers (sm8750-rotated) find the service by matching
  gGuardLock = IOLockAlloc();
  gCore = static_cast<SsrCore *>(IOMallocZeroData(sizeof(SsrCore)));
  gRing = static_cast<Ring *>(IOMallocZeroData(sizeof(Ring)));
  gClient = static_cast<ScClient *>(IOMallocZeroData(sizeof(ScClient)));
  gEngine = static_cast<SsEngine *>(IOMallocZeroData(sizeof(SsEngine)));
  if (!gGuardLock || !gCore || !gRing || !gClient || !gEngine) {stage(-1, "no memory"); return true;}
  sg_init(&gGuard, nullptr);
  // The arena first, then the core with its final configuration, then the channel: an open the DSP made already is
  // answered at the registration, and its state must find the core ready.
  const bool arena = mapArena();
  const SsrConfig cfg = {gArena, PS_ARENA_IOVA, SSR_ARENA_BYTES, gBounce, 1 /* Linux's first client id */, PS_CONTEXT_BANK, 1 /* log, rationed */,
                         0 /* SSR_DEADLINE_MS */, gShadow};
  ssr_core_init(gCore, &kRpcOps, &cfg);
  static const Sm8750AdspClient client = {channelState, channelReceive};
  gChannel = sm8750_adsp_channel(PS_GLINK_CHANNEL, 512, 16, 0 /* the DSP opens it */, &client, this);
  note("channel %s: %s", PS_GLINK_CHANNEL, gChannel ? "registered (the DSP's open is answered by ErhaiAdsp)" : "NOT registered (taken or no slot)");
  gPort = sm8750_qrtr_open(PS_QMI_SNS, SM8750_QRTR_ANY, &kSnsClient, const_cast<uint32_t *>(&kSources[0]));
  note("QRTR port for service %#x: %d", PS_QMI_SNS, gPort);
  sc_init(gClient, &kScOps);
  ss_init(gEngine, &kSsOps, nullptr);
  for (int i = 0; i < SS_STREAMS; ++i) openStreamPort(i);
  setProperty("sm8750-sensors-edge", ps_edge_name(PS_EDGE_NONE));   // the interface from the start (sensors.md §5)
  setProperty("sm8750-sensors-seq", 0ull, 64);
  thread_t t = nullptr;
  if (kernel_thread_start(&Sm8750Sensors::mainThread, this, &t) != KERN_SUCCESS) {stage(-1, "no thread"); return true;}
  thread_deallocate(t);
  if (!arena) {
    note("no file service: the arena: %s", gArenaText);
  } else if (gChannel) {
    thread_t r = nullptr;
    if (kernel_thread_start(&Sm8750Sensors::rpcThread, this, &r) == KERN_SUCCESS) thread_deallocate(r);
    else note("no file service thread");
  }
  return true;
}

void Sm8750Sensors::mainThread(void *self, wait_result_t)
{
  thread_set_thread_name(current_thread(), "sm8750-sensors");
  static_cast<Sm8750Sensors *>(self)->run();
}

void Sm8750Sensors::rpcThread(void *self, wait_result_t)
{
  thread_set_thread_name(current_thread(), "sm8750-sensors-rpc");
  static_cast<Sm8750Sensors *>(self)->runRpc();
}

void Sm8750Sensors::publishStatus(const SgDsp &d, const Sm8750AdspHealth &h)
{
  char line[200];
  snprintf(line, sizeof line, "stage %d up %u fatal %u/%u link %u charger_pd %#x gen %u%s%s", h.stage, h.dsp_up, h.fatal,
           h.fatal_reports, h.link_generation, h.charger_pd, h.charger_generation, h.crash[0] ? " crash: " : "", h.crash);
  setProperty("sm8750-sensors-dsp", line);
  IOLockLock(gGuardLock);
  const int state = gGuard.state, reason = gGuard.reason;
  IOLockUnlock(gGuardLock);
  setProperty("sm8750-sensors-guard", sg_state_name(state));
  setProperty("sm8750-sensors-guard-reason", sg_reason_name(reason));
  setProperty("sm8750-sensors-channel", uint64_t(__atomic_load_n(&gChannelUp, __ATOMIC_ACQUIRE)), 32);
  setProperty("sm8750-sensors-channel-ups", uint64_t(__atomic_load_n(&gChannelUps, __ATOMIC_ACQUIRE)), 32);
  if (gSns.up) snprintf(line, sizeof line, "node %u port %u instance %#x (generation %u)", gSns.node, gSns.port, gSns.instance, gSns.generation);
  else snprintf(line, sizeof line, "not announced (generation %u)", gSns.generation);
  setProperty("sm8750-sensors-sns", line);
  setProperty("sm8750-sensors-pack", gPackText);
  setProperty("sm8750-sensors-smmu", gSmmuText);
  setProperty("sm8750-sensors-arena", gArenaText);
  const SsrStatus &s = gCore->status;   // a snapshot for a line: a torn counter does no harm
  static const char *const releases[] = {"none", "done", "refused", "unanswered", "withheld"};
  char rpc[300];
  snprintf(rpc, sizeof rpc, "stage %d error %d attaches %u frame %s inits %u release %s calls %u opens %u missing %u reads %u refused %u "
           "declined %u bytes %llu%s%s", s.stage, s.error, s.attaches, ssr_frame_name(s.frame), s.inits,
           s.release >= 0 && s.release <= SSR_RELEASE_WITHHELD ? releases[s.release] : "?", s.calls, s.opens, s.missing, s.reads,
           s.refused, s.declined, (unsigned long long)s.bytes, s.note[0] ? " first missing " : "", s.note);
  setProperty("sm8750-sensors-rpc", rpc);
  const SsLight &l = gEngine->light;
  setProperty("sm8750-sensors-light-raw", uint64_t(l.raw_bits), 32);
  setProperty("sm8750-sensors-light-sample-valid", bool(l.sample_valid));
  setProperty("sm8750-sensors-light-status", uint64_t(gEngine->ch[SS_LIGHT].sample_status), 64);
  setProperty("sm8750-sensors-light-valid-samples", uint64_t(l.samples), 32);
  setProperty("sm8750-sensors-light-invalid-samples", uint64_t(l.invalid), 32);
  setProperty("sm8750-sensors-light-sample-ms", l.sample_ms, 64);
  setProperty("sm8750-sensors-light-valid-ms", l.valid_ms, 64);
  setProperty("sm8750-sensors-light-consumer", bool(gEngine->cond.light_consumer));
  if (OSDictionary *streams = OSDictionary::withCapacity(SS_STREAMS)) {
    for (int i = 0; i < SS_STREAMS; ++i) {
      char text[320];
      ss_status(gEngine, i, text, sizeof text);
      strlcat(text, "; consumer: ", sizeof text);
      strlcat(text, i == SS_LIGHT ? gLightWhy : gAccelWhy, sizeof text);
      if (OSString *v = OSString::withCString(text)) {
        streams->setObject(ss_stream_name(i), v);
        v->release();
      }
    }
    setProperty("sm8750-sensors-streams", streams);
    streams->release();
  }
  (void)d;
}

void Sm8750Sensors::publishTypes()
{
  OSDictionary *dict = OSDictionary::withCapacity(SC_TYPES);
  if (!dict) return;
  for (unsigned i = 0; i < SC_TYPES; ++i) {
    const ScSensor &s = gClient->sensor[i];
    char line[160];
    if (!gClient->up) snprintf(line, sizeof line, "service not announced");
    else if (s.lookup != SC_LOOKUP_ANSWERED) snprintf(line, sizeof line, "pending");
    else if (s.lookup_gave_up) snprintf(line, sizeof line, "no answer");
    else if (!s.found) snprintf(line, sizeof line, "none");
    else if (s.attr != SC_ATTR_READ) snprintf(line, sizeof line, "found %u%s, attributes %s", s.found, s.more ? "+" : "",
                                              s.attr == SC_ATTR_GAVE_UP ? "not read" : "pending");
    else {
      const SscAttrs &a = s.attrs;
      const int32_t low = a.rate_count ? sfx_milli(a.rates[0]) / 1000 : 0, high = a.rate_count ? sfx_milli(a.rates[a.rate_count - 1]) / 1000 : 0;
      snprintf(line, sizeof line, "found %u%s: %s (%s), available %d, %s, rates %d-%d Hz", s.found, s.more ? "+" : "", a.name, a.vendor,
               a.available, a.stream_type == SSC_STREAM_ON_CHANGE ? "on change" : a.stream_type == SSC_STREAM_STREAMING ? "streaming" : "other",
               low, high);
    }
    if (OSString *v = OSString::withCString(line)) {
      dict->setObject(sc_type_name[i], v);
      v->release();
    }
  }
  setProperty("sm8750-sensors-types", dict);
  dict->release();
}

void Sm8750Sensors::run()
{
  stage(1, "survey: health, the channel, the SNS service, the SMMU entries (loads only), the pack");
  surveySmmu();
  note("arena: %s", gArenaText);
  loadPack();
  stage(2, "survey done; the file service waits for the guard");
  Sm8750AdspHealth last;
  bzero(&last, sizeof last);
  int lastState = -1;
  uint64_t published = 0;
  bool first = true;
  uint32_t waitMs = 250;
  if (!gDisplay.start(displayChanged, nullptr)) note("streams: failed to watch NativeGopDisplay");
  // joined once this loop runs, so that a sleep's kOff always finds the thread that acknowledges it
  const IOReturn joined = sm8750power::join(this);
  note("streams: joined the power tree (%#x): a system sleep disables them first", joined);
  for (;;) {
    waitEvents(&gMainEvents, waitMs);
    const uint64_t t = nowMs();
    Sm8750AdspHealth h;
    sm8750_adsp_health(&h);
    const SgDsp d = sensors_dsp_of(&h);
    IOLockLock(gGuardLock);
    const bool generationChanged = gGuard.started &&
        (d.link_generation != gGuard.link0 || d.charger_ups != gGuard.charger_ups0);
    const int state = sg_observe(&gGuard, &d, t), reason = gGuard.reason;
    IOLockUnlock(gGuardLock);
    if (first || h.stage != last.stage || h.dsp_up != last.dsp_up || h.fatal != last.fatal || h.fatal_reports != last.fatal_reports ||
        h.link_generation != last.link_generation || h.charger_pd != last.charger_pd || h.charger_generation != last.charger_generation ||
        strncmp(h.crash, last.crash, sizeof h.crash)) {
      note("dsp: stage %d up %u fatal %u/%u link %u charger_pd %#x gen %u%s%s%s", h.stage, h.dsp_up, h.fatal, h.fatal_reports,
           h.link_generation, h.charger_pd, h.charger_generation, h.crash[0] ? " crash: " : "", h.crash,
           h.crash[0] && sg_crash_is_sensors(h.crash) ? " (the sensor framework)" : "");
      last = h;
    }
    if (state != lastState) {
      note("guard: %s", sg_state_name(state));
      lastState = state;
    }
    if (generationChanged || (state == SG_WAIT && reason != SG_REASON_NONE)) {
      sc_service(gClient, 0, gSns.generation);
      gSns.up = 0;
      for (int i = 0; i < SS_STREAMS; ++i) {
        ss_service(gEngine, i, 0, gStreamServer[i].generation);
        gStreamServer[i].up = 0;
      }
    }
    Sm8750QrtrServer s;
    if (state != SG_WAIT && gPort >= 0 && !sm8750_qrtr_server(gPort, &s) && (s.generation != gSns.generation || s.up != gSns.up)) {
      gSns = s;
      note("SNS service %#x: %s node %u port %u instance %#x (generation %u)", PS_QMI_SNS, s.up ? "announced at" : "not announced,", s.node,
           s.port, s.instance, s.generation);
      sc_service(gClient, s.up, s.generation);
    }
    while (gRing->tail != __atomic_load_n(&gRing->head, __ATOMIC_ACQUIRE)) {
      const Packet &p = gRing->slot[gRing->tail % kRing];
      if (!p.source) sc_receive(gClient, p.data, p.length);
      else if (p.source <= SS_STREAMS) ss_receive(gEngine, int(p.source) - 1, p.data, p.length);
      __atomic_store_n(&gRing->tail, gRing->tail + 1, __ATOMIC_RELEASE);
    }
    if (state == SG_RUN || state == SG_BACKOFF) sc_tick(gClient);
    if (gTypesDirty) {
      gTypesDirty = 0;
      publishTypes();
      if (sc_settled(gClient)) note("sensor list settled (sm8750-sensors-types)");
    }
    waitMs = runStreams(t, state);
    if (first || t - published >= 1000) {
      publishStatus(d, h);
      published = t;
    }
    first = false;
  }
}

// On the main thread after the list: the guard's word, the ports, the list's sensors, the conditions, a sleep under way, then
// the engine's tick. Returns how long the thread may wait: until the engine's deadline, at most 1 s (what comes with no event: the
// DSP's health and whether an ALS client has the service open; packets and the display wake the thread), 250 ms while the
// sensor list still settles, 20 ms while a sleep waits for the disables.
uint32_t Sm8750Sensors::runStreams(uint64_t t, int state)
{
  static uint32_t engineAsleep;
  static uint64_t sleepSince, reopenAt;
  const uint32_t asleep = __atomic_load_n(&gAsleep, __ATOMIC_ACQUIRE);
  // A port the engine closed (a sleep's wait ran out, a new default sensor) is opened again, never during a sleep.
  for (int i = 0; i < SS_STREAMS; ++i) {
    if (gStreamPort[i] < 0 && !asleep && t >= reopenAt) {
      openStreamPort(i);
      if (gStreamPort[i] < 0) reopenAt = t + 5000;
    }
    Sm8750QrtrServer s;
    if (state != SG_WAIT && gStreamPort[i] >= 0 && !sm8750_qrtr_server(gStreamPort[i], &s) &&
        (s.generation != gStreamServer[i].generation || s.up != gStreamServer[i].up)) {
      gStreamServer[i] = s;
      ss_service(gEngine, i, s.up, s.generation);
    }
  }
  ss_from_list(gEngine, gClient);
  const SsConditions c = readConditions();
  ss_conditions(gEngine, &c);
  if (asleep != engineAsleep) {
    engineAsleep = asleep;
    sleepSince = t;
    ss_sleep(gEngine, int(asleep));
    note("streams: %s", asleep ? "system sleep: disabling them" : "awake");
  }
  ss_tick(gEngine);
  syncAlsService();
  if (asleep && __atomic_load_n(&gAckDue, __ATOMIC_ACQUIRE)) {
    const bool idle = ss_idle(gEngine) != 0;
    if (!idle && t - sleepSince < kSleepWaitMs) return 20;
    // Not off in time: their ports are closed (the hub drops a gone client's requests).
    if (!idle) ss_force_off(gEngine);
    note("streams: ready for the sleep after %llu ms%s", (unsigned long long)(t - sleepSince), idle ? "" : " (ports closed)");
    __atomic_store_n(&gAckDue, 0u, __ATOMIC_RELEASE);
    acknowledgeSetPowerState();
  }
  uint32_t wait = sc_settled(gClient) ? 1000 : 250;
  const uint64_t due = ss_deadline(gEngine);
  if (due && due <= t) wait = 10;
  else if (due && due - t < wait) wait = due - t < 10 ? 10 : uint32_t(due - t);
  return wait;
}

// The power contract (Sm8750PowerContract.h, docs/power.md §4): kOff is acknowledged by the thread once both streams are disabled (at
// most kSleepWaitMs: then the ports of those not off are closed); kOn lets them start again (fresh sessions: the room's light at once).
IOReturn Sm8750Sensors::setPowerState(unsigned long state, IOService *)
{
  if (state == sm8750power::kOff) {
    if (__atomic_load_n(&gAsleep, __ATOMIC_ACQUIRE)) return kIOPMAckImplied;
    __atomic_store_n(&gAckDue, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&gAsleep, 1u, __ATOMIC_RELEASE);
    wake(&gMainEvents, kEvPower);
    return (kSleepWaitMs + 1200) * 1000;   // microseconds: the thread acknowledges within kSleepWaitMs
  }
  __atomic_store_n(&gAsleep, 0u, __ATOMIC_RELEASE);
  wake(&gMainEvents, kEvPower);
  return kIOPMAckImplied;
}

void Sm8750Sensors::runRpc()
{
  // A pack first, then the guard's word before each bring-up call.
  while (__atomic_load_n(&gPackState, __ATOMIC_ACQUIRE) < 0) waitEvents(&gRpcEvents, 1000);
  if (gPackState != SL_OK) {
    note("file service: not started without a valid pack (%s)", gPackText);
    return;
  }
  stage(3, "the file service: attach when the guard allows, then serve");
  for (;;) {
    const int state = guardState();
    const bool serving = gCore->status.stage >= SsrStListen;
    // Between the attach and the listening the sensor PD may already wait for us: the bring-up goes on without tokens and ends at the
    // deadline with the session released (SensorsRpc.c), so no PD thread is left waiting into its watchdog.
    if (ssr_core_bringing_up(gCore)) {
      if (ssr_core_overdue(gCore)) {
        ssr_core_abort(gCore, "the listener was not up within the deadline");
        fileServiceStopped();
        continue;
      }
      if (state == SG_WAIT) {
        waitEvents(&gRpcEvents, 100);
        continue;
      }
    } else if (!serving) {
      if (state != SG_RUN || (gCore->status.stage >= SsrStPack && !guardMayRequest())) {
        waitEvents(&gRpcEvents, 250);
        continue;
      }
    }
    if (gCore->status.stage < 0) {
      if (state != SG_RUN) { waitEvents(&gRpcEvents, 250); continue; }
      if (!ssr_core_retry(gCore) &&
          __atomic_load_n(&gCore->link_changes, __ATOMIC_ACQUIRE) == gCore->seen_changes) {
        waitEvents(&gRpcEvents, 1000);
        continue;
      }
    }
    if (!gCore->attached) {
      Sm8750AdspHealth h;
      sm8750_adsp_health(&h);
      gRpcIdentity = h.version == SM8750_ADSP_HEALTH_VERSION && h.dsp_up && !h.fatal;
      gRpcLink = h.link_generation;
      gRpcCharger = h.charger_generation;
    }
    const uint32_t attaches = gCore->status.attaches;
    if (!ssr_core_step(gCore)) {
      fileServiceStopped();
      continue;
    }
    if (gCore->status.attaches != attaches) guardResult(gCore->status.stage >= SsrStAttach);
  }
}

