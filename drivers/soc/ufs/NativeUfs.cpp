// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro @ 2438556c77c90c22c7b76e57eb8b40c44b35f1af, package/NativeUfs/NativeUfs.cpp
// leozhang, 2026-11-18: video: dispose output surface references without stopping the task client
// SM8750 UFS root image windows. Hardware access is enabled by native-ufs-root=1.
#include <IOKit/IOService.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <libkern/crypto/sha2.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>
/* Newer XNU keeps the kernel memory and map protection interfaces in these headers. */
#if __has_include(<vm/vm_kern_xnu.h>)
#include <vm/vm_kern_xnu.h>
#endif
#include <mach/mach_vm.h>
#include <sys/param.h>
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK   // UniXNU-piano: the development build needs neither
#include "verified_root.h"
#include "VerifiedBlockPolicy.h"

#endif
extern "C" {
extern const struct vr_crypto vr_xnu_crypto;
extern const uint8_t verified_root_key[];
}
#endif
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSIterator.h>
#include <IOKit/IOBSD.h>

#include "../../common/block-io/DiskIdentity.h"
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <machine/machine_routines.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <kern/debug.h>
#include <stdarg.h>
#include <PianoPowerContract.h>   // UniXNU-piano: native-ufs-suspend=1 (RootPower.h)
#include "Erhai.h"
#include "UfsSleepClocks.h"
#include "RootDiagnostics.h"
#include "RootUnmap.h"
#include "TransferPoll.h"
#include "SmmuTakeover.h"
#include <Sm8750SmmuLock.h>

static UfsRootDiagnostics gRootDiagnostic;
// UniXNU-piano: every bring-up stage also goes to the console (the native-run log mailbox), so a stall shows where it is.
static inline void rootStage (const char *stage)
{
  gRootDiagnostic.stage = stage;
  IOLog ("NativeUfs: stage %s\n", stage);
}

static bool gRootDiagnosticEnabled;
static void rootDiagnosticFailure (const char *reason);

extern "C" {
// Optional passive observer; absent in ordinary builds. It may run while a
// window lock is held, so its contract forbids blocking or transport access.
#if defined(NATIVE_UFS_SOURCE_API) && NATIVE_UFS_SOURCE_API
// The source runtime archive carries a weak no-op definition; a weak
// reference here would become an unresolved pointer-auth import instead.
void boot_progress_poll (void);
#else
void boot_progress_poll (void) __attribute__((weak));
#endif
volatile uint32_t native_ufs_probe_calls = 0;
volatile uint32_t native_ufs_matched = 0;
volatile uint32_t native_ufs_probe_requested = 0;
volatile uint32_t native_ufs_mapped = 0;
volatile uint32_t native_ufs_status = 0;
// Root start: 1 entered, 2 host up, 3 layout found; the last soft-failure reason (a static string), for the boot page.
volatile uint32_t native_ufs_root_step = 0;
const char *volatile native_ufs_root_failure = nullptr;
volatile uint32_t native_ufs_cap = 0;
volatile uint32_t native_ufs_version = 0;
volatile uint32_t native_ufs_hcs = 0;
volatile uint32_t native_ufs_hce = 0;
volatile uint32_t native_ufs_utrl_ready = 0;
volatile uint32_t native_ufs_uic_status = 0;
volatile uint32_t native_ufs_uic_result = 0;
}

// UniXNU-piano: outside NATIVE_VERIFIED_BLOCK, the read path uses these in both builds.
// Time spent hashing/verifying and reading from the UFS transport, in generic-timer ticks (diagnostic only).
volatile uint64_t native_ufs_verify_ticks = 0, native_ufs_read_ticks = 0;
static inline uint64_t timerTicks (void) {uint64_t v; __asm__ volatile ("isb\n\tmrs %0, cntpct_el0" : "=r" (v)); return v;}

#include "../../common/block-io/BlockIOQueue.h"
namespace {
#include "RootTransportLayout.h"
}
class NativeUfsBlock;
class NativeUfs : public IOService {
  OSDeclareDefaultStructors (NativeUfs)
  bool startRoot (IOService *provider);
  bool fPowerJoined = false;   // UniXNU-piano: in the power tree (native-ufs-suspend=1, RootPower.h)
  bool fPowerSeenOn = false;   // the first setPowerState(on) came (an off before it is no system sleep)
  void joinPower (void);
public:
  BlockIOQueue<NativeUfsBlock, kSlots, false> reads = {};
  void free () override;
  IOService *probe (IOService *provider, SInt32 *score) override;
  bool start (IOService *provider) override;
  void stop (IOService *provider) override;
  IOReturn setPowerState (unsigned long state, IOService *device) override;
  void cancelSleep (void);   // UniXNU-piano: native-ufs-suspend-cancel=1 (RootPower.h ufsCancelWanted)
};

OSDefineMetaClassAndStructors (NativeUfs, IOService)

static uint32_t read32 (uintptr_t base, unsigned offset)
{
  return *reinterpret_cast<volatile uint32_t *> (base + offset);
}

static void write32 (uintptr_t base, unsigned offset, uint32_t value)
{
  *reinterpret_cast<volatile uint32_t *> (base + offset) = value;
}

static bool contains (const char *data, size_t length, const char *needle)
{
  size_t wanted = 0;
  while (needle[wanted]) {
    wanted++;
  }
  for (size_t at = 0; at + wanted <= length; at++) {
    size_t index = 0;
    while (index < wanted && data[at + index] == needle[index]) {
      index++;
    }
    if (index == wanted) {
      return true;
    }
  }
  return false;
}

IOService *NativeUfs::probe (IOService *provider, SInt32 *score)
{
  native_ufs_probe_calls = native_ufs_probe_calls + 1;
  if (OSDynamicCast (IOPlatformExpertDevice, provider)) {
    // Second personality (KernelConfigTables: IOMatchCategory NativeUfsRoot): attaches to the
    // root device, which starts before the platform expert publishes IOResources, so the
    // hardware probes run before the original AMFI (whose start panics without a PMGR).
    native_ufs_matched = 1;
    if (score) {
      *score = 500;
    }
    return this;
  }
  OSObject *property = provider->getProperty ("compatible");
  OSData *data = OSDynamicCast (OSData, property);
  OSString *string = OSDynamicCast (OSString, property);
  bool match = false;
  if (data) {
    const char *text = static_cast<const char *> (data->getBytesNoCopy ());
    match = text && contains (text, data->getLength (), "qcom,sm8750-ufshc");
  } else if (string) {
    const char *text = string->getCStringNoCopy ();
    match = text && contains (text, string->getLength (), "qcom,sm8750-ufshc");
  }
  if (!match) {
    return nullptr;
  }
  native_ufs_matched = 1;
  if (score) {
    *score = 1000;
  }
  return this;
}

static uintptr_t mapPhys (uint64_t phys, uint64_t length, OSSharedPtr<IOMemoryMap> &keep)
{
  IODeviceMemory *memory = IODeviceMemory::withRange (phys, length);
  if (!memory) {
    return 0;
  }
  keep = OSSharedPtr<IOMemoryMap> (memory->map (kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
  memory->release ();
  return keep ? static_cast<uintptr_t> (keep->getVirtualAddress ()) : 0;
}

static void cacheClean (const void *start, size_t length)
{
  uintptr_t address = reinterpret_cast<uintptr_t> (start) & ~uintptr_t (63);
  uintptr_t end = reinterpret_cast<uintptr_t> (start) + length;
  for (; address < end; address += 64) {
    __asm__ volatile ("dc cvac, %0" :: "r" (address) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

// Origin: https://github.com/xuqian-git/UniXNU-erhai @ c18858bb442308cd6ed5dcf8539fb82e8ecb8fb1, drivers/NativeUfs/NativeUfs.cpp
// qian, 2026-10-23: NativeUfs: erhai UFS reads work (identity stage-1 SMMU context, Hibern8 exit)
static void configureStorageStream (uint16_t stream, OSSharedPtr<IOMemoryMap> &keep, uint32_t *report,
                              uint64_t dma, uint64_t bytes)
{
  uintptr_t smmu = mapPhys (UFS_SMMU_BASE, UFS_SMMU_SIZE, keep);
  if (!smmu) {
    panic ("NATIVE_UFS smmu: map failed");
  }
  static IOBufferMemoryDescriptor *table;
  if (!table) {
    table = IOBufferMemoryDescriptor::inTaskWithOptions (
      kernel_task, static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) |
      static_cast<IOOptionBits> (kIOMemoryMapperNone), 8192, 4096);
  }
  uint64_t *entry = table ? static_cast<uint64_t *> (table->getBytesNoCopy ()) : nullptr;
  IOByteCount contiguous = 0;
  uint64_t tablePhys = table ? table->getPhysicalSegment (0, &contiguous, kIOMemoryMapperNone) : 0;
  if (contiguous < 8192 || !entry || !tablePhys || (tablePhys & 4095)) {
    panic ("NATIVE_UFS smmu: identity table allocation");
  }
  // Hardware 2026-10-23: a single level-1 page with T0SZ for the 36-bit IDR2.IAS faulted
  // (FSR TF, FSYNR0.PLVL=0): the walk really starts at level 0. Page 0 therefore works as
  // either: entry 0 is a table pointing at page 1 (level 0 reading: 0..512 GiB), entries
  // 1.. are 1 GiB blocks (level 1 reading; DMA never sits in the first GiB). Page 1 holds
  // the 512 level-1 blocks. Block: AttrIndx 0 (write-back), AP=01, inner shareable, AF.
  constexpr uint64_t block = 0x741;
  for (unsigned index = 0; index < 512; index++) {
    entry[index] = index ? ((uint64_t (index) << 30) | block) : ((tablePhys + 4096) | 3);
    entry[512 + index] = (uint64_t (index) << 30) | block;
  }
  cacheClean (entry, 8192);

  unsigned index = 0, bank = 0;
  uint32_t cbar = 0, sctlr = 0;
  {
    Sm8750AppsSmmuGuard smmuGuard (0x55465330u);
    if (!smmuGuard.held) {
      panic ("NATIVE_UFS smmu: apps SMMU lock timeout (owner=%#x)",
             __atomic_load_n (&sm8750_apps_smmu_owner, __ATOMIC_ACQUIRE));
    }
    UfsSmmuPlan plan = planUfsSmmu (stream, dma, bytes, [smmu](unsigned offset) { return read32 (smmu, offset); });
    gRootDiagnostic.smmuId1 = read32 (smmu, 0x24);
    gRootDiagnostic.smmuId2 = read32 (smmu, 0x28);
    gRootDiagnostic.smmuSlot = plan.slot;
    if (plan.error) {
      gRootDiagnostic.stage = "SMMU planning";
      gRootDiagnostic.result = static_cast<uint32_t> (kIOReturnNotReady);
      gRootDiagnostic.smr = plan.smr; gRootDiagnostic.s2cr = plan.s2cr;
      rootDiagnosticFailure (plan.error);
      panic ("NATIVE_UFS smmu: %s slot=%u smr=%x s2cr=%x idr0=%x idr1=%x idr2=%x", plan.error, plan.slot, plan.smr, plan.s2cr,
             read32 (smmu, 0x20), gRootDiagnostic.smmuId1, gRootDiagnostic.smmuId2);
    }
    bank = plan.bank;
    index = plan.slot;
    uintptr_t cb = smmu + (plan.pages + bank) * 4096;
    auto readGr = [smmu](unsigned offset) { return read32 (smmu, offset); };
    auto writeGr = [smmu](unsigned offset, uint32_t value) {
      write32 (smmu, offset, value);
      __asm__ volatile ("dsb sy" ::: "memory");
    };
    const char *failure = prepareUfsContext (plan, readGr, writeGr);
    cbar = readGr (0x1000 + 4 * bank);
    sctlr = read32 (cb, 0);
    gRootDiagnostic.cbar = cbar;
    gRootDiagnostic.cba2r = readGr (0x1800 + 4 * bank);
    if (failure) {
      gRootDiagnostic.stage = "SMMU readback";
      gRootDiagnostic.result = static_cast<uint32_t> (kIOReturnNotReady);
      rootDiagnosticFailure (failure);
      panic ("NATIVE_UFS smmu: %s idx=%u bank=%u cba2r=%x", failure, index, bank,
             gRootDiagnostic.cba2r);
    }
    unsigned ias = ufsSmmuAddressBits (read32 (smmu, 0x28) & 15);
    if (ias < 32 || ias > 39) {
      panic ("NATIVE_UFS smmu: identity map needs 32..39-bit input, idr2=%x", read32 (smmu, 0x28));
    }
    auto put = [cb] (unsigned offset, uint32_t value) {
      write32 (cb, offset, value);
      __asm__ volatile ("dsb sy" ::: "memory");
    };
    put (0x0, 0);                                         // SCTLR off while programming
    // TCR2: PASize = IDR2.OAS, SEP = upstream (7). Hardware 2026-10-23: with SEP=0 (sign bit 31)
    // the DMA address 0x8c806a000 was taken as a TTBR1 address and faulted at level 0 (EPD1).
    put (0x10, ((read32 (smmu, 0x28) >> 4) & 7) | (7U << 15));
    put (0x20, static_cast<uint32_t> (tablePhys));        // TTBR0, ASID 0
    put (0x24, static_cast<uint32_t> (tablePhys >> 32));
    put (0x28, 0);
    put (0x2c, 0);
    uint32_t tcr = (64 - ias) | (1U << 8) | (1U << 10) | (3U << 12) | (1U << 23);  // T0SZ, WB walks, IS, 4K, EPD1
    put (0x30, tcr);
    put (0x34, 0);
    put (0x38, 0x0444ff);                                 // MAIR0: attr0 WB, attr1 NC, attr2 device
    put (0x3c, 0);
    put (0x58, read32 (cb, 0x58));                        // clear stale FSR
    put (0x618, ~0U);                                       // TLBIALL
    put (0x7f0, ~0U);                                       // TLBSYNC
    for (unsigned loops = 0; (read32 (cb, 0x7f4) & 1) && loops < 100000; loops++) IODelay (1);
    if (read32 (cb, 0x7f4) & 1) panic ("NATIVE_UFS: context TLB sync timeout");
    put (0x0, 0x67);                                      // M | TRE | AFE | CFRE | CFIE, faults terminate
    sctlr = read32 (cb, 0x0);
    if (sctlr != 0x67 || read32 (cb, 0x30) != tcr) {
      panic ("NATIVE_UFS smmu: identity context readback sctlr=%x tcr=%x ttbr0=%x", sctlr, read32 (cb, 0x30), read32 (cb, 0x20));
    }
    gRootDiagnostic.sctlr = sctlr;
    failure = attachUfsStream (plan, stream, readGr, writeGr);
    if (failure) panic ("NATIVE_UFS smmu: %s slot=%u bank=%u", failure, index, bank);
    // Complete the firmware-to-driver translation handoff before restarting UFS.
    writeGr (0x68, ~0U); // TLBIALLNSNH
    writeGr (0x70, ~0U); // sTLBGSYNC (Qualcomm requires a non-WZR write)
    uint64_t deadline;
    clock_interval_to_deadline (100, kMillisecondScale, &deadline);
    while (readGr (0x74) & 1) {
      if (mach_absolute_time () >= deadline) panic ("NATIVE_UFS smmu: global TLB sync timeout");
    }
    gRootDiagnostic.smr = readGr (0x800 + 4 * index);
    gRootDiagnostic.s2cr = readGr (0xc00 + 4 * index);
  }
  IOLog ("NativeUfs: stage-1 active SID=%x slot=%u bank=%u sctlr=%x\n", stream, index, bank, sctlr);
  report[0] = index | (bank << 16);
  report[1] = cbar;
  report[2] = sctlr;
}

namespace {

struct UfsHost {
  OSSharedPtr<IOMemoryMap> hcMap, smmuMap;
  uintptr_t hc;
  IOBufferMemoryDescriptor *dma;
  uint8_t *virt;
  uint64_t phys;
  uint32_t dmaBytes;
  IOLock *lock;   // the command slot pool's (RootCommands.h)
  bool ready;
  bool poisoned = false;
  uintptr_t smmu = 0, cb = 0;
};
UfsHost gHost = { OSSharedPtr<IOMemoryMap> (), OSSharedPtr<IOMemoryMap> (), 0, nullptr, nullptr, 0, 0, nullptr, false };
// Command slots in use (1 to kSlots), for the log.
extern "C" volatile uint32_t native_ufs_slots = 0;

static IOReturn recordTransport (IOReturn result, uint32_t ocs)
{
  gRootDiagnostic.result = static_cast<uint32_t> (result);
  gRootDiagnostic.ocs = ocs;
  if (result != kIOReturnSuccess && gRootDiagnosticEnabled) {
    // Read only the already mapped HC's status/registers used by this driver.
    gRootDiagnostic.hcs = read32 (gHost.hc, 0x30);
    gRootDiagnostic.hce = read32 (gHost.hc, 0x34);
    gRootDiagnostic.doorbell = read32 (gHost.hc, 0x58);
    gRootDiagnostic.interrupt = read32 (gHost.hc, 0x20);
    gRootDiagnostic.list = uint64_t (read32 (gHost.hc, 0x50)) |
                          (uint64_t (read32 (gHost.hc, 0x54)) << 32);
    gRootDiagnostic.runStop = read32 (gHost.hc, 0x60);
    gRootDiagnostic.ahit = read32 (gHost.hc, 0x18);
    for (unsigned i = 0; i < 5; ++i) gRootDiagnostic.uic[i] = read32 (gHost.hc, 0x38 + 4 * i);
    if (gHost.smmu && gHost.cb) {
      gRootDiagnostic.gfsr = read32 (gHost.smmu, 0x48);
      gRootDiagnostic.gsyn = read32 (gHost.smmu, 0x54);
      gRootDiagnostic.fsr = read32 (gHost.cb, 0x58);
      gRootDiagnostic.fsyn = read32 (gHost.cb, 0x68);
      gRootDiagnostic.far = uint64_t (read32 (gHost.cb, 0x60)) |
                            (uint64_t (read32 (gHost.cb, 0x64)) << 32);
    }
  }
  return result;
}

static void cacheCivac (const void *start, size_t length)
{
  uintptr_t address = reinterpret_cast<uintptr_t> (start) & ~uintptr_t (63);
  uintptr_t end = reinterpret_cast<uintptr_t> (start) + length;
  for (; address < end; address += 64) {
    __asm__ volatile ("dc civac, %0" :: "r" (address) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

// Device-owned cache lines must not be written back over DMA results. All
// callers use complete 64-byte lines from the dedicated page-aligned buffer.
static void cacheInvalidate (const void *start, size_t length)
{
  __asm__ volatile ("dsb sy" ::: "memory");
  uintptr_t address = reinterpret_cast<uintptr_t> (start);
  for (uintptr_t end = address + length; address < end; address += 64) {
    __asm__ volatile ("dc ivac, %0" :: "r" (address) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

static void hostWrite (unsigned offset, uint32_t value)
{
  __asm__ volatile ("dsb sy" ::: "memory");
  write32 (gHost.hc, offset, value);
  __asm__ volatile ("dsb sy" ::: "memory");
}

#include "RootQueue.h"

// Completion interrupt hooks of RootCommands.h; defined after it.
static uint32_t hostCompletionCount (unsigned slot);
static bool hostInterruptMode (void);
static void hostWaitCompletion (unsigned slot, uint32_t seen, uint64_t started);
static uint64_t hostDmaAddress (const void *va);
// native-ufs-perf=1's accounting (defined with the completion wait below).
static uint64_t hostPerfNow (void);
static void hostPerfSpan (unsigned kind, uint64_t start, uint64_t bytes);
static void hostPerfDepth (int delta);
#include "RootCommands.h"

#if defined(NATIVE_UFS_SM8750) && NATIVE_UFS_SM8750
// UniXNU-piano: the power contract's UFS side (RootPower.h: native-ufs-suspend=1, native-ufs-ahit=MS) and its port.
static uint64_t hostPowerMicros (uint64_t ticks)
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds (ticks, &ns);
  return ns / 1000;
}
static void hostPowerLog (const char *format, ...) __attribute__((format(printf, 1, 2)));
static void hostPowerLog (const char *format, ...)
{
  char line[400];
  va_list ap;
  va_start (ap, format);
  vsnprintf (line, sizeof (line), format, ap);
  va_end (ap);
  IOLog ("NativeUfs: %s\n", line);
}
// The root disk cannot come back: say so on the console first (the mailbox keeps it), then a panic rather than a system that hangs on
// its next file access.
static void hostPowerPanic (const char *text)
{
  IOLog ("NativeUfs: %s\n", text);
  IOSleep (200);
  panic ("NativeUfs: %s", text);
}
static bool hostPowerGateClocks (const char **why, uint32_t *gatedCount);
static bool hostPowerRestoreClocks (const char **why);
static bool hostPowerClocksUp (void);
#include "RootPower.h"
#endif

// ---- Completion interrupt ------------------------------------------------------------------------------------------
// The controller's interrupt (GIC SPI 265, level) with only UTRCS enabled (IE bit 0), as in UFSHCI's legacy doorbell mode under Linux
// ufshcd. The handler clears UTRCS, then, like ufshcd's completion of the requests whose doorbell bits cleared, finds the outstanding
// commands whose bits are clear and wakes only their waiters; a waiter rechecks its own doorbell bit and OCS. A wait polls for its
// spin budget (gSpinUs) first and then sleeps until its slot's completion. Bring-up and the panic path always poll; without the
// interrupt (attach refused) the host polls as before.
#if !(defined(NATIVE_UFS_POLL_ONLY) && NATIVE_UFS_POLL_ONLY)
extern "C" IOReturn armcpu_spi_attach (uint32_t, bool, void (*) (void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" IOReturn armcpu_spi_mask (uint32_t, bool) __attribute__((weak_import));
#endif
constexpr uint32_t kUfsIrq = kUfsSpi + 32;
static volatile uint32_t gIrqCount = 0;
static bool gIrqMode = false;
extern "C" volatile uint64_t native_ufs_irq_sleeps = 0, native_ufs_irqs = 0;
extern "C" volatile uint32_t native_ufs_irq_mode = 0;

static uint32_t hostCompletionCount (unsigned slot) { return __atomic_load_n (&gSlotGen[slot], __ATOMIC_ACQUIRE); }
static bool hostInterruptMode (void) { return gIrqMode && !gHostPanic; }
static uint64_t gSpinTicks = 0;
static uint32_t gSpinTicksUs = ~0U;

// ---- Read path switches (UniXNU-piano, 2026-11-14, the boot-time lane) --------------------------------------------------------------
// Window I/O always runs on driver threads. Four workers serve reads by default.
//   native-ufs-perf=1        collect transfer and queue timing.
//   native-ufs-async=N       select the number of read workers up to the transport's command slots.
//   native-ufs-bounce=KiB    each window's bounces this big (128..1024; physically contiguous, DMA-reachable, else 128 KiB as before):
//                            one command of up to 1 MiB per bounce instead of 128 KiB.
//   native-ufs-maxio=KiB     publish IOMaximumByteCountRead / IOMaximumBlockCountRead on each window (64..16384), so the layers above
//                            size their reads to it. Absent: no property, as before. Read side only.
//   native-ufs-nap=US        a read worker whose command has run longer than native-ufs-nap-spin=US (default 30) sleeps US
//                            microseconds between polls (1..1000) instead of spinning. Only the workers; every other caller spins.
//   native-ufs-direct=1      a window read whose start and length are whole device blocks and whose buffer is whole, reachable pages is
//                            read by DMA straight into those pages (one command per 1 MiB, the pages cleaned before and invalidated
//                            after by physical address), no bounce and no copy; any other read goes through a bounce as before.
//                            Development (unverified) builds only: a verified window must check a snapshot the client cannot touch.
//   native-ufs-fast=1        async 8, bounce 1024, maxio 1024, nap 25 (each explicit switch above wins; not direct).
static bool gPerf = false, gDirect = false;
static unsigned gReadWorkers = 0;
static uint32_t gBounceBytes = kDataMax, gMaxIoBytes = 0, gNapUs = 0, gNapSpinUs = 30;
static uint64_t gNapSpinTicks = 0;
static thread_t gReadThread[kSlots];
static unsigned gReadThreads = 0;
static bool hostIsReadWorker (void)
{
  const thread_t self = current_thread ();
  for (unsigned i = 0; i < __atomic_load_n (&gReadThreads, __ATOMIC_ACQUIRE); ++i) if (__atomic_load_n (&gReadThread[i], __ATOMIC_RELAXED) == self) return true;
  return false;
}

// native-ufs-perf=1: sums of spans (count, time, bytes, longest) per kind, the request size histogram, and the time-weighted depth of
// the requests in the windows and of the commands on the device (from which the busy share of each second).
enum : unsigned { kUfsPerfRequest = kUfsPerfCommandKinds, kUfsPerfQueue, kUfsPerfCopy, kUfsPerfBounceWait, kUfsPerfDirect, kUfsPerfFlush,
                  kUfsPerfKinds };
struct UfsPerfSum { uint64_t count, ticks, bytes, maxTicks; };
static UfsPerfSum gPerfSum[kUfsPerfKinds];
static constexpr unsigned kPerfSizeBuckets = 10;   // <=4K, 8K, 16K, 32K, 64K, 128K, 256K, 512K, 1M, more
static uint64_t gPerfSize[kPerfSizeBuckets], gPerfUnaligned = 0;
struct UfsPerfDepth { uint32_t now, max; uint64_t last, area, busy; };
static UfsPerfDepth gPerfRequests = {}, gPerfCommands = {};
static IOSimpleLock *gPerfLock = nullptr;

static uint64_t hostPerfNow (void) { return gPerf ? mach_absolute_time () : 0; }
static void hostPerfSpan (unsigned kind, uint64_t start, uint64_t bytes)
{
  if (!start || kind >= kUfsPerfKinds) return;
  const uint64_t spent = mach_absolute_time () - start;
  UfsPerfSum &sum = gPerfSum[kind];
  __atomic_fetch_add (&sum.count, 1, __ATOMIC_RELAXED);
  __atomic_fetch_add (&sum.ticks, spent, __ATOMIC_RELAXED);
  __atomic_fetch_add (&sum.bytes, bytes, __ATOMIC_RELAXED);
  uint64_t seen = __atomic_load_n (&sum.maxTicks, __ATOMIC_RELAXED);
  while (spent > seen && !__atomic_compare_exchange_n (&sum.maxTicks, &seen, spent, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { }
}
static void perfDepth (UfsPerfDepth &depth, int delta)
{
  if (!gPerf || !gPerfLock || gHostPanic) return;
  const uint64_t now = mach_absolute_time ();
  IOSimpleLockLock (gPerfLock);
  if (depth.last && now > depth.last) {
    depth.area += (now - depth.last) * depth.now;
    if (depth.now) depth.busy += now - depth.last;
  }
  depth.last = now;
  if (delta > 0) ++depth.now;
  else if (depth.now) --depth.now;
  if (depth.now > depth.max) depth.max = depth.now;
  IOSimpleLockUnlock (gPerfLock);
}
static void hostPerfDepth (int delta) { perfDepth (gPerfCommands, delta); }

static void hostWaitCompletion (unsigned slot, uint32_t seen, uint64_t started)
{
  const uint32_t spinUs = *static_cast<volatile uint32_t *> (&gSpinUs);
  if (spinUs != gSpinTicksUs) { nanoseconds_to_absolutetime (uint64_t (spinUs) * 1000, &gSpinTicks); gSpinTicksUs = spinUs; }
  if (!hostInterruptMode () || mach_absolute_time () - started < gSpinTicks || !ml_get_interrupts_enabled ()) {
    // native-ufs-nap=US: a read worker past its spin budget sleeps between polls (a timed wait without leeway; nothing wakes it
    // early, the next poll comes after US microseconds). Never in a panic, with interrupts masked, or in any other thread.
    if (gNapUs && !gHostPanic && mach_absolute_time () - started >= gNapSpinTicks && ml_get_interrupts_enabled () &&
        preemption_enabled () && hostIsReadWorker ()) {
      assert_wait_timeout_with_leeway ((event_t) &gNapUs, THREAD_UNINT, TIMEOUT_URGENCY_SYS_CRITICAL | TIMEOUT_URGENCY_LEEWAY, gNapUs, 0,
                                       NSEC_PER_USEC);
      thread_block (THREAD_CONTINUE_NULL);
      return;
    }
    IODelay (2);
    return;
  }
  assert_wait_timeout ((event_t) (uintptr_t) &gSlotGen[slot], THREAD_UNINT, 1000, NSEC_PER_USEC);
  if (hostCompletionCount (slot) != seen) {
    clear_wait (current_thread (), THREAD_AWAKENED);
    return;
  }
  __atomic_fetch_add (&native_ufs_irq_sleeps, 1, __ATOMIC_RELAXED);
  thread_block (THREAD_CONTINUE_NULL);
}

static void hostInterrupt (void *)
{
  if (read32 (gHost.hc, 0x20) & 1) {
    write32 (gHost.hc, 0x20, 1);
    __asm__ volatile ("dsb sy" ::: "memory");
  }
  __atomic_add_fetch (&gIrqCount, 1, __ATOMIC_RELEASE);
  __atomic_fetch_add (&native_ufs_irqs, 1, __ATOMIC_RELAXED);
  uint32_t done = __atomic_load_n (&gOutstanding, __ATOMIC_ACQUIRE) & ~read32 (gHost.hc, 0x58);
  while (done) {
    const unsigned entry = static_cast<unsigned> (__builtin_ctz (done));
    done &= done - 1;
    const int slot = gEntrySlot[entry];
    if (slot < 0) continue;
    __atomic_add_fetch (&gSlotGen[slot], 1, __ATOMIC_RELEASE);
    thread_wakeup ((event_t) (uintptr_t) &gSlotGen[slot]);
  }
}

// Zero copy (RootCommands.h): a kernel page's physical address, if the storage stream can reach it (gDmaLimit, from the SMMU's
// bypass width and the controller's 64-bit addressing, set at bring-up; 0 until then, so no zero copy).
static uint64_t gDmaLimit = 0;
static uint64_t hostDmaAddress (const void *va)
{
  const uint64_t address = ml_vtophys (reinterpret_cast<vm_offset_t> (va));
  return address && address < gDmaLimit && gDmaLimit - address >= 4096 ? address : 0;
}
// native-ufs-direct: clean and invalidate physical pages to the point of coherency (the kernel's own routine for incoherent I/O, by the
// physical aperture or a CPU window per page). `remaining` 0 always: a larger one would let it flush the whole cache by set/way.
extern "C" void dcache_incoherent_io_flush64 (addr64_t pa, unsigned int count, unsigned int remaining, unsigned int *res);
static void hostFlushPhys (const UfsPrd *prd, unsigned prds)
{
  const uint64_t start = hostPerfNow ();
  uint64_t bytes = 0;
  for (unsigned i = 0; i < prds; ++i) {
    unsigned int result = 0;
    dcache_incoherent_io_flush64 (prd[i].addr, prd[i].bytes, 0, &result);
    bytes += prd[i].bytes;
  }
  __asm__ volatile ("dsb sy" ::: "memory");
  hostPerfSpan (kUfsPerfFlush, start, bytes);
}
extern "C" void native_ufs_set_zero_copy (int on) { gZeroCopy = on != 0; }
extern "C" void native_ufs_set_spin (uint32_t us) { gSpinUs = us; }

static void hostEnableInterrupt (void)
{
#if defined(NATIVE_UFS_POLL_ONLY) && NATIVE_UFS_POLL_ONLY
  // UniXNU-piano: k27 links an ArmCpu without armcpu_spi_attach/mask, and its KC linker takes no weak imports;
  // completion stays on the UTRCE polling path.
  (void) kUfsIrq;
  (void) hostInterrupt;
  return;
#else
  if (gIrqMode || !&armcpu_spi_attach || !&armcpu_spi_mask) return;
  if (armcpu_spi_attach (kUfsIrq, false, hostInterrupt, nullptr, nullptr, nullptr) != kIOReturnSuccess) return;
  hostWrite (0x24, 1);                      // UTRCE only
  if (armcpu_spi_mask (kUfsIrq, false) != kIOReturnSuccess) { hostWrite (0x24, 0); return; }
  gIrqMode = true;
  native_ufs_irq_mode = 1;
#endif
}

// The request list on a write-combined page of its own (RootTransportLayout.h): every entry serves a slot, and region A's slots use
// entries 0..n-1. With 32 entries and region A's 16 slots, region B adds slots 16..31. Any refusal (allocation, address beyond the
// stream's bypass width or 32 bits without 64-bit addressing, mapping) keeps region A's list and entries 0, 2, ...
static OSSharedPtr<IOMemoryMap> gListMap;
static IOBufferMemoryDescriptor *gListDma, *gRegionB;
extern "C" volatile uint32_t native_ufs_list_mode = 0;   // 0 list in region A (entry 2s), 1 own write-combined page, 2 also region B
static bool hostReachable (uint64_t phys, uint64_t bytes, bool wide)
{
  if (!wide && phys + bytes > 0x100000000ULL) return false;
  if (!gHost.smmu) return false;
  const uint32_t idr2 = read32 (gHost.smmu, 0x28);
  for (unsigned shift = 0; shift <= 8; shift += 4) {
    const unsigned bits = ufsSmmuAddressBits ((idr2 >> shift) & 15);
    if (!bits || phys >= (1ULL << bits) || bytes > (1ULL << bits) - phys) return false;
  }
  return true;
}
static IOBufferMemoryDescriptor *hostContiguous (uint32_t bytes, IOOptionBits cache, bool wide, uint8_t **virt, uint64_t *phys)
{
  IOBufferMemoryDescriptor *dma = IOBufferMemoryDescriptor::inTaskWithOptions (
    kernel_task, static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) |
    static_cast<IOOptionBits> (kIOMemoryMapperNone) | cache, bytes, 4096);
  if (!dma) return nullptr;
  IOByteCount contiguous = 0;
  *virt = static_cast<uint8_t *> (dma->getBytesNoCopy ());
  *phys = dma->getPhysicalSegment (0, &contiguous, kIOMemoryMapperNone);
  if (!*virt || !*phys || (*phys & 4095) || contiguous < bytes || !hostReachable (*phys, bytes, wide)) {
    dma->release ();
    return nullptr;
  }
  bzero (*virt, bytes);
  cacheCivac (*virt, bytes);
  return dma;
}
static void hostSlotsUpgrade (unsigned regionSlots, unsigned entries, bool wide)
{
  if (gListDma || regionSlots < 2 || entries < regionSlots) return;
  uint8_t *cached = nullptr; uint64_t listPhys = 0;
  IOBufferMemoryDescriptor *list = hostContiguous (4096, kIOMapWriteCombineCache, wide, &cached, &listPhys);
  if (!list) return;
  OSSharedPtr<IOMemoryMap> map (list->createMappingInTask (kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache), OSNoRetain);
  uint8_t *listVirt = map ? reinterpret_cast<uint8_t *> (map->getVirtualAddress ()) : nullptr;
  if (!listVirt) { list->release (); return; }
  for (unsigned i = 0; i < 4096; ++i) listVirt[i] = 0;
  __asm__ volatile ("dsb sy" ::: "memory");
  gListDma = list; gListMap = map; gUtrlPhys = listPhys;
  for (unsigned e = 0; e < 32; ++e) gEntrySlot[e] = -1;
  for (unsigned s = 0; s < regionSlots; ++s)
    hostSlotGeometry (s, listVirt + 32 * s, s, gHost.virt + ufsSlotUcdOffset (s), gHost.phys + ufsSlotUcdOffset (s),
                      gHost.virt + ufsSlotDataOffset (s), gHost.phys + ufsSlotDataOffset (s));
  gListUncached = true;
  unsigned total = regionSlots;
  native_ufs_list_mode = 1;
  uint8_t *b = nullptr; uint64_t bPhys = 0;
  if (regionSlots == kRegionSlots && entries >= kSlots && (gRegionB = hostContiguous (kRegionBBytes, 0, wide, &b, &bPhys))) {
    for (unsigned k = 0; k < kRegionSlots; ++k)
      hostSlotGeometry (kRegionSlots + k, listVirt + 32 * (kRegionSlots + k), kRegionSlots + k, b + k * kUcdStride,
                        bPhys + k * kUcdStride, b + kRegionBDataOffset + k * kDataMax, bPhys + kRegionBDataOffset + k * kDataMax);
    total = kSlots;
    native_ufs_list_mode = 2;
  }
  hostSlotsInit (total, gHost.lock);
  native_ufs_slots = gSlotCount;
}

// Bring the live controller up for reading: map, SMMU pass-through for the UFS stream, take over
// the request list, wake the device from UFS-PowerDown and wait for LUN 0 to be ready.
// `why` receives a short reason on failure.
static bool ufsBusClocksOn (unsigned gdsc, unsigned axi, unsigned ahb, unsigned aggre)
{
  auto on = [](unsigned v) { return (v & 3) && (!(v & 0x80000000U) || (v & 2)); };
  return (gdsc & 0x80000000U) && on (axi) && on (ahb) && on (aggre);
}

static bool hostBringUp (const char **why)
{
  if (gHost.poisoned) {
    *why = "transport quarantined";
    return false;
  }
  if (gHost.ready) {
    return true;
  }
#if defined(NATIVE_UFS_SM8750) && NATIVE_UFS_SM8750
  // UniXNU-piano: never touch the controller with its power domain or bus clocks off (a stalled bus access hangs the CPU).
  {
    rootStage ("GCC power and clocks");
    OSSharedPtr<IOMemoryMap> gccMap;
    uintptr_t gcc = mapPhys (GCC_BASE + 0x77000, 0x1000, gccMap);
    if (!gcc) {
      *why = "GCC map";
      return false;
    }
    uint32_t gdsc = read32 (gcc, GCC_UFS_PHY_GDSCR - 0x77000), axi = read32 (gcc, GCC_UFS_PHY_AXI_ENABLE - 0x77000);
    uint32_t ahb = read32 (gcc, GCC_UFS_PHY_AHB_ENABLE - 0x77000), aggre = read32 (gcc, GCC_AGGRE_UFS_PHY_AXI_ENABLE - 0x77000);
    IOLog ("NativeUfs: GCC gdsc=%08x axi=%08x ahb=%08x aggre=%08x\n", gdsc, axi, ahb, aggre);
    if (!ufsBusClocksOn (gdsc, axi, ahb, aggre)) {
      *why = "UFS power/clocks off after the firmware; cold initialization required";
      return false;
    }
  }
#endif
  rootStage ("controller map");
  gHost.hc = mapPhys (UFS_HC_BASE, UFS_HC_SIZE, gHost.hcMap);
  if (!gHost.hc) {
    *why = "controller map";
    return false;
  }
  IOLog ("NativeUfs: HC cap=%08x ver=%08x hcs=%08x hce=%08x is=%08x\n", read32 (gHost.hc, 0x00), read32 (gHost.hc, 0x08),
         read32 (gHost.hc, 0x30), read32 (gHost.hc, 0x34), read32 (gHost.hc, 0x20));
  if (gRootDiagnosticEnabled) {
    gRootDiagnostic.cap = read32 (gHost.hc, 0x00);
    gRootDiagnostic.version = read32 (gHost.hc, 0x08);
    gRootDiagnostic.hcs = read32 (gHost.hc, 0x30);
    gRootDiagnostic.hce = read32 (gHost.hc, 0x34);
  }
  rootStage ("DMA allocation");
  // All kSlots command slots when the region is physically contiguous and addressable, else slot 0's original layout alone. The
  // request list must also have entries for them (CAP.NUTRS, entries 0, 2, ...).
  const bool wide = read32 (gHost.hc, 0) & 0x01000000;
  const unsigned entries = (read32 (gHost.hc, 0) & 0x1f) + 1;
  unsigned slots = (entries + 1) / 2 < kRegionSlots ? (entries + 1) / 2 : kRegionSlots;
  gHost.lock = IOLockAlloc ();
  // Smaller regions keep the same layout for their first slots: 16, then 8, then 1.
  const uint32_t sizes[3] = { uint32_t (kDmaBytes), uint32_t (kDmaBytesEightSlots), uint32_t (kDmaBytesOneSlot) };
  const unsigned counts[3] = { kRegionSlots, 8, 1 };
  for (unsigned attempt = 0; attempt < 3 && !gHost.virt; ++attempt) {
    const uint32_t bytes = sizes[attempt];
    if (counts[attempt] > slots && counts[attempt] > 1) continue;
    IOLog ("NativeUfs: DMA attempt %u: %u bytes (slots %u, wide %d)\n", attempt, bytes, slots, wide);
    IOBufferMemoryDescriptor *dma = IOBufferMemoryDescriptor::inTaskWithOptions (
      kernel_task, static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) |
      static_cast<IOOptionBits> (kIOMemoryMapperNone),
      bytes, 4096);
    if (!dma) continue;
    uint8_t *virt = static_cast<uint8_t *> (dma->getBytesNoCopy ());
    IOByteCount contiguous = 0;
    uint64_t phys = dma->getPhysicalSegment (0, &contiguous, kIOMemoryMapperNone);
    IOLog ("NativeUfs: DMA virt=%p phys=%llx contiguous=%llx\n", virt, (unsigned long long) phys, (unsigned long long) contiguous);
    gRootDiagnostic.dma = phys;
    gRootDiagnostic.contiguous = contiguous;
    if (!virt || !phys || (phys & 4095) || contiguous < bytes || (!wide && phys + bytes > 0x100000000ULL)) {
      dma->release ();
      continue;
    }
    gHost.dma = dma; gHost.virt = virt; gHost.phys = phys; gHost.dmaBytes = bytes;
  }
  if (!gHost.virt || !gHost.lock) {
    *why = !gHost.lock ? "dma buffer" : "DMA address/contiguity";
    return false;
  }
  const unsigned regionSlots = gHost.dmaBytes == kDmaBytes ? slots : gHost.dmaBytes == kDmaBytesEightSlots ? (slots < 8 ? slots : 8) : 1;
  IOLog ("NativeUfs: DMA region %u bytes, %u slots\n", gHost.dmaBytes, regionSlots);
  hostSlotGeometryRegionA (regionSlots);
  hostSlotsInit (regionSlots, gHost.lock);
  native_ufs_slots = gSlotCount;
  IOLog ("NativeUfs: slots initialised (%u)\n", gSlotCount);
  bzero (gHost.virt, gHost.dmaBytes);
  IOLog ("NativeUfs: DMA region cleared\n");
  cacheCivac (gHost.virt, gHost.dmaBytes);
  IOLog ("NativeUfs: DMA region cleaned to PoC\n");
  uint32_t report[3] = { 0, 0, 0 };
  rootStage ("SMMU and request list");
  if (!hostStopQueue (why)) return false;
  configureStorageStream (kUfsStream, gHost.smmuMap, report, gHost.phys, gHost.dmaBytes);
  gHost.smmu = gHost.smmuMap->getVirtualAddress ();
  uint32_t idr1 = read32 (gHost.smmu, 0x24);
  gHost.cb = gHost.smmu + ((1U << (((idr1 >> 28) & 7) + 1)) + (report[0] >> 16)) * 4096;
  if (gRootDiagnosticEnabled) {
    gRootDiagnostic.gfsrBefore = read32 (gHost.smmu, 0x48);
    gRootDiagnostic.fsrBefore = read32 (gHost.cb, 0x58);
    gRootDiagnostic.smmuId2 = read32 (gHost.smmu, 0x28);
    gRootDiagnostic.cba2r = read32 (gHost.smmu, 0x1800 + 4 * (report[0] >> 16));
  }
  {
    uint64_t limit = wide ? ~0ULL : 0x100000000ULL;
    const uint32_t idr2 = gHost.smmu ? read32 (gHost.smmu, 0x28) : 0;
    for (unsigned shift = 0; shift <= 8; shift += 4) {
      const unsigned bits = ufsSmmuAddressBits ((idr2 >> shift) & 15);
      const uint64_t width = bits ? (bits >= 64 ? ~0ULL : 1ULL << bits) : 0;
      if (width < limit) limit = width;
    }
    gDmaLimit = limit;
  }
  hostSlotsUpgrade (regionSlots, entries, wide);
  if (!hostStartQueue (why)) return false;
  rootStage ("NOP OUT");
  // NOP OUT proves the transport before touching the SCSI layer.
  if (hostNop () != kIOReturnSuccess) {
    gHost.ready = false;
    *why = "NOP OUT";
    return false;
  }
  uint32_t power = 0;
  rootStage ("power mode query");
  if (hostQueryRead (0x03, 0x02, &power) != kIOReturnSuccess) {
    gHost.ready = false;
    *why = "power mode query";
    return false;
  }
  gRootDiagnostic.power = power;
  if ((power & 0xff) != 0x11) {
    rootStage ("device wake");
    // START STOP UNIT, power condition ACTIVE, to the UFS Device well-known LU (as Linux resumes).
    uint8_t ssu[6] = { 0x1b, 0, 0, 0, 0x10, 0 };
    uint32_t scsi = 0;
    if (hostScsi (0xd0, ssu, 6, false, 0, 500000, &scsi) != kIOReturnSuccess) {
      gHost.ready = false;
      *why = "wake (START STOP UNIT)";
      return false;
    }
    IOSleep (50);
  }
  rootStage ("LUN ready");
  for (unsigned attempt = 0; attempt < 20; attempt++) {
    uint8_t tur[6] = { 0, 0, 0, 0, 0, 0 };
    uint32_t scsi = 0;
    if (hostScsi (0, tur, 6, false, 0, 200000, &scsi) == kIOReturnSuccess) {
      gHost.ready = true;
      hostEnableInterrupt ();
#if defined(NATIVE_UFS_SM8750) && NATIVE_UFS_SM8750
      // UniXNU-piano: native-ufs-ahit=MS, the runtime auto-hibernate timer (RootPower.h); without it AHIT stays 0 as hostWakeLink left it.
      uint32_t ahitMs = 0;
      if (PE_parse_boot_argn ("native-ufs-ahit", &ahitMs, sizeof (ahitMs))) hostAutoHibernateStart (ahitMs);
#endif
      return true;
    }
    if (gHost.poisoned) break;
    IOSleep (10);
  }
  gHost.ready = false;
  *why = "LUN 0 not ready";
  return false;
}
}

namespace {
#include "RootLayout.h"
#include "RootWindowRead.h"
#include "RootPublication.h"

}

// Persistent Data uses the dedicated GPT partition.
namespace {
struct StoreGeometry {
  uint64_t entriesLba;
  uint32_t headerCrc, entriesCrc, entryCount;
};
StoreGeometry gStoreGeometry;
bool gLayoutReady;
static bool layoutReady ()
{
  return __atomic_load_n (&gLayoutReady, __ATOMIC_ACQUIRE);
}
static unsigned storeMode (void)
{
  static int cached = -1;
  if (cached < 0) {
    uint32_t value = 0;
    if (!PE_parse_boot_argn ("data-persist", &value, sizeof (value)) || value > 2) value = 0;
#if !NATIVE_UFS_DATA_WRITES
    if (value == 2) value = 0;
#endif
    cached = static_cast<int> (value);
  }
  return static_cast<unsigned> (cached);
}
}

extern "C" unsigned native_ufs_store_mode (void) { return storeMode (); }

// Returns 1 and the first absolute 4096-byte LBA of the window, 0 on refusal (reason in *why, may be null).
// The window starts at the partition's first block whatever its size, so every store on a partition has its header in the same
// block: a kernel whose Data size differs from the installed store's (a build for another layout) finds that header and keeps
// the store (PersistOverlay checkHeader 3), where a window placed by its own size would start inside the other store's pages.
extern "C" int native_ufs_store_open (uint64_t blocks, uint64_t *firstLba, const char **why)
{
  const char *reason = "";
  int ok = 0;
  if (!storeMode ()) reason = "off";
  else if (!layoutReady () || !gHost.ready) reason = "no root layout";
  else if (gStoreRegionBlocks) reason = "already open";
  else if (!gAllowedData.fits (blocks)) reason = "no suitable Data partition";
  else {
    gStoreRegionFirst = gAllowedData.first;
    gStoreRegionBlocks = blocks;
    if (firstLba) *firstLba = gStoreRegionFirst;
    ok = 1;
  }
  if (why) *why = reason;
  return ok;
}

// UniXNU-piano: NativeRamBlock publishes the Data disk from a thread that can run before the root layout is read; it waits on this
// before opening its store. 1 ready, 0 root bring-up still running, -1 it failed (the store will never open).
extern "C" int native_ufs_store_ready (void)
{
  if (layoutReady () && gHost.ready) return 1;
  return native_ufs_root_failure ? -1 : 0;
}

// Store window commands, in mach_absolute_time ticks: count and time of reads, writes and cache flushes, and the longest single call.
extern "C" volatile uint64_t native_ufs_store_rd_ops = 0, native_ufs_store_rd_ticks = 0, native_ufs_store_wr_ops = 0,
                             native_ufs_store_wr_ticks = 0, native_ufs_store_sync_ops = 0, native_ufs_store_sync_ticks = 0,
                             native_ufs_store_max_ticks = 0;
static void storeAccount (volatile uint64_t *ops, volatile uint64_t *ticks, uint64_t t0)
{
  const uint64_t spent = mach_absolute_time () - t0;
  __atomic_fetch_add (ops, 1, __ATOMIC_RELAXED);
  __atomic_fetch_add (ticks, spent, __ATOMIC_RELAXED);
  uint64_t seen = native_ufs_store_max_ticks;
  while (spent > seen && !__atomic_compare_exchange_n (&native_ufs_store_max_ticks, &seen, spent, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { }
}

extern "C" int native_ufs_store_read (uint64_t rel, uint32_t blocks, void *dst)
{
  if (!gStoreRegionBlocks || !dst || !blocks || rel >= gStoreRegionBlocks || blocks > gStoreRegionBlocks - rel) return 0;
  const uint64_t t0 = mach_absolute_time ();
  int ok = 1;
  while (blocks) {
    uint32_t chunk = blocks > kXferMax / 4096 ? static_cast<uint32_t> (kXferMax / 4096) : blocks;
    if (hostRead4k (0, gStoreRegionFirst + rel, chunk, dst) != kIOReturnSuccess) { ok = 0; break; }
    dst = static_cast<uint8_t *> (dst) + chunk * 4096ULL;
    rel += chunk;
    blocks -= chunk;
  }
  storeAccount (&native_ufs_store_rd_ops, &native_ufs_store_rd_ticks, t0);
  return ok;
}

static int storeWrite (uint64_t rel, uint32_t blocks, const void *src)
{
  if (storeMode () != 2 || !gStoreRegionBlocks || !src || !blocks || rel >= gStoreRegionBlocks ||
      blocks > gStoreRegionBlocks - rel) return 0;
  const uint64_t t0 = mach_absolute_time ();
  int ok = 1;
  while (blocks) {
    uint32_t chunk = blocks > kXferMax / 4096 ? static_cast<uint32_t> (kXferMax / 4096) : blocks;
    if (hostWrite4k (0, gStoreRegionFirst + rel, chunk, src) != kIOReturnSuccess) { ok = 0; break; }
    src = static_cast<const uint8_t *> (src) + chunk * 4096ULL;
    rel += chunk;
    blocks -= chunk;
  }
  storeAccount (&native_ufs_store_wr_ops, &native_ufs_store_wr_ticks, t0);
  return ok;
}

// Forced unit access: the block is on the medium when the command completes, so a write-through overlay needs no cache flush.
extern "C" int native_ufs_store_write (uint64_t rel, uint32_t blocks, const void *src)
{
  return storeWrite (rel, blocks, src);
}

// Cached callers receive the same durability guarantee.
extern "C" int native_ufs_store_write_cached (uint64_t rel, uint32_t blocks, const void *src)
{
  return storeWrite (rel, blocks, src);
}

extern "C" int native_ufs_store_sync (void)
{
  if (storeMode () != 2 || !gStoreRegionBlocks) return 0;
  // FUA commits each completed write without a whole-LUN flush.
  return gHost.ready && !gHost.poisoned;
}

// Unmap of the store's freed pages (RootUnmap.h). native_ufs_store_unmap_open asks LUN 0, once the window is open read-write, what
// Linux's sd asks it: READ CAPACITY(16), the Block Limits and the Logical Block Provisioning VPD pages. When the LU supports UNMAP
// it returns 1 with the blocks per command in *maxBlocks, and native_ufs_store_unmap may then unmap the window's blocks from `floor`
// on (the caller's page area; the window blocks below it, the store's header and bitmap, never). 0 with the reason in *why otherwise,
// and nothing is ever unmapped.
static uint32_t gStoreUnmapMax;
static uint64_t gStoreUnmapFailures;   // the first four get a console line
extern "C" int native_ufs_store_unmap_open (uint64_t floor, uint32_t *maxBlocks, const char **why)
{
  const char *reason = "";
  *maxBlocks = 0;
#if !NATIVE_UFS_DATA_WRITES
  (void) floor;
  reason = "this NativeUfs writes nothing";
#else
  if (storeMode () != 2) reason = "the store is not read-write";
  else if (!layoutReady () || !gHost.ready) reason = "no root layout";
  else if (!gStoreRegionBlocks) reason = "no store window";
  else if (gStoreUnmapFloor) reason = "already open";
  else if (floor < 2 || floor >= gStoreRegionBlocks) reason = "no page area in the window";
  else {
    uint8_t rc16[32] = {}, b0[64] = {}, b2[8] = {};
    uint32_t rc16Bytes = 0, b0Bytes = 0, b2Bytes = 0, rcScsi = 0, b0Scsi = 0, b2Scsi = 0;
    // READ CAPACITY(16) (SBC-4: 9Eh, service action 10h, allocation length in bytes 10..13); INQUIRY with EVPD (SPC-4: 12h, page
    // code in byte 2, allocation length in bytes 3..4). An LU that refuses a page answers CHECK CONDITION: the page is absent.
    const uint8_t readCapacity[16] = { 0x9e, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, sizeof rc16, 0, 0 };
    const uint8_t blockLimits[6] = { 0x12, 1, 0xb0, 0, sizeof b0, 0 };
    const uint8_t provisioning[6] = { 0x12, 1, 0xb2, 0, sizeof b2, 0 };
    const IOReturn rc = hostScsiReadShort (0, readCapacity, sizeof readCapacity, sizeof rc16, rc16, &rc16Bytes, &rcScsi);
    if (rc == kIOReturnSuccess && hostScsiReadShort (0, blockLimits, sizeof blockLimits, sizeof b0, b0, &b0Bytes, &b0Scsi) != kIOReturnSuccess)
      b0Bytes = 0;
    if (rc == kIOReturnSuccess && hostScsiReadShort (0, provisioning, sizeof provisioning, sizeof b2, b2, &b2Bytes, &b2Scsi) != kIOReturnSuccess)
      b2Bytes = 0;
    UfsUnmapLimits limits;
    const uint32_t max = ufsUnmapSupport (rc16, rc16Bytes, b0, b0Bytes, b2, b2Bytes, &limits, &reason);
    IOLog ("NativeUfs: unmap probe: READ CAPACITY(16) %#x/%#x (%u bytes) LBPME %u LBPRZ %u; Block Limits VPD %#x (%u bytes): max %u "
           "blocks, %u descriptors, granularity %u, alignment %u; Provisioning VPD %#x (%u bytes) LBPU %u\n", rc, rcScsi, rc16Bytes,
           rc16[14] >> 7 & 1, rc16[14] >> 6 & 1, b0Scsi, b0Bytes, limits.deviceMaxBlocks, limits.maxDescriptors, limits.granularity,
           limits.alignment, b2Scsi, b2Bytes, b2Bytes >= 8 ? b2[5] >> 7 : 0);
    if (max) {
      gStoreUnmapMax = max;
      gStoreUnmapFloor = floor;
      *maxBlocks = max;
    }
  }
#endif
  if (why) *why = reason;
  return *maxBlocks != 0;
}

// UNMAP of the window's blocks [rel, rel + blocks), in commands of at most the LU's limit. Only inside the page area that
// native_ufs_store_unmap_open was given (and hostIssue checks every command again). 1 done, 0 refused or failed (the blocks then
// hold what they held, or zeros where the device got to them).
extern "C" int native_ufs_store_unmap (uint64_t rel, uint64_t blocks)
{
  uint64_t lba = 0;
  if (!gStoreUnmapFloor || !ufsUnmapWindowRun (gStoreRegionFirst, gStoreRegionBlocks, gStoreUnmapFloor, rel, blocks, &lba)) return 0;
  while (blocks) {
    const uint32_t chunk = blocks > gStoreUnmapMax ? gStoreUnmapMax : static_cast<uint32_t> (blocks);
    uint32_t scsi = 0;
    const IOReturn status = hostUnmap4k (lba, chunk, &scsi);
    if (status != kIOReturnSuccess) {
      const uint64_t failures = __atomic_add_fetch (&gStoreUnmapFailures, 1, __ATOMIC_RELAXED);
      if (failures <= 4)
        IOLog ("NativeUfs: UNMAP of %u blocks at LBA %llu failed: %#x, SCSI status %#x, sense %05x%s\n", chunk, lba, status, scsi,
               gRootDiagnostic.sense, failures == 4 ? " (later failures are only counted by NativeRamBlock)" : "");
      return 0;
    }
    lba += chunk;
    blocks -= chunk;
  }
  return 1;
}

// The boot logger can query this ABI, but it has no storage window.
extern "C" int native_ufs_log_open (uint64_t *, uint64_t *, const char **why)
{
  if (why) *why = "disabled";
  return 0;
}
extern "C" int native_ufs_log_write (uint64_t, uint32_t, const void *) { return 0; }
extern "C" uint64_t native_ufs_export_blocks (void) { return 0; }
extern "C" int native_ufs_export_write (uint64_t, uint32_t, const void *) { return 0; }

// ---- UniPro attributes (read only) --------------------------------------------------------------------------------
// DME_GET through the UIC command registers (UFSHCI 5.6): wait for HCS.UCRDY, write UCMDARG1..3 and UICCMD, poll IS.UCCS, read the
// result code (UCMDARG2[7:0]) and the value (UCMDARG3). Interrupts stay masked, so completion is polled. Under the slot pool lock: one
// UIC command at a time. Returns 1 with *value, 0 on refusal, timeout or a nonzero result code (*value then holds 0xffff0000 | code).
extern "C" int native_ufs_dme_get (uint32_t attribute, uint32_t selector, uint32_t *value)
{
  if (!gHost.ready || !value || gHostPanic) return 0;
  IOLockLock (gHost.lock);
  int ok = 0;
  *value = 0xffffffffU;
  // UniXNU-piano: not while a system sleep holds the queue (the link is going into, or is in, Hibern8: RootPower.h).
  if (!gHostHeld && hostWaitRegister (0x30, 1U << 3, 1U << 3)) {
    hostWrite (0x20, 1U << 10);                       // clear a stale UIC completion
    hostWrite (0x94, (attribute << 16) | (selector & 0xffff));
    hostWrite (0x98, 0);
    hostWrite (0x9c, 0);
    hostWrite (0x90, 0x01);                           // DME_GET
    if (hostWaitRegister (0x20, 1U << 10, 1U << 10)) {
      const uint32_t code = read32 (gHost.hc, 0x98) & 0xff;
      if (!code) { *value = read32 (gHost.hc, 0x9c); ok = 1; }
      else *value = 0xffff0000U | code;
      hostWrite (0x20, 1U << 10);
    }
  }
  IOLockUnlock (gHost.lock);
  return ok;
}

extern "C" int native_ufs_part_find (const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks)
{
  if (!gHost.ready || !name || !lun || !first || !blocks) return 0;
  uint8_t *buffer = static_cast<uint8_t *> (IOMalloc (4096));
  if (!buffer) return 0;
  int found = 0;
  const size_t length = strlen (name);
  for (uint32_t l = 0; l < 6 && !found; ++l) {
    if (hostRead4k (static_cast<uint8_t> (l), 1, 1, buffer) != kIOReturnSuccess || memcmp (buffer, "EFI PART", 8)) continue;
    uint64_t entriesLba;
    uint32_t count, size;
    memcpy (&entriesLba, buffer + 72, 8);
    memcpy (&count, buffer + 80, 4);
    memcpy (&size, buffer + 84, 4);
    if (size < 128 || size > 4096 || count > 512) continue;
    for (uint32_t i = 0; i < count && !found; ++i) {
      const uint64_t at = static_cast<uint64_t> (i) * size;
      if (i == 0 || at % 4096 < size) {
        if (hostRead4k (static_cast<uint8_t> (l), entriesLba + at / 4096, 1, buffer) != kIOReturnSuccess) break;
      }
      const uint8_t *entry = buffer + at % 4096;
      uint64_t firstLba, lastLba;
      memcpy (&firstLba, entry + 32, 8);
      memcpy (&lastLba, entry + 40, 8);
      if (!firstLba || lastLba < firstLba) continue;
      size_t n = 0;
      while (n < length && n < 36 && entry[56 + 2 * n] == static_cast<uint8_t> (name[n]) && entry[57 + 2 * n] == 0) ++n;
      if (n == length && (n == 36 || (entry[56 + 2 * n] == 0 && entry[57 + 2 * n] == 0))) {
        *lun = l;
        *first = firstLba;
        *blocks = lastLba - firstLba + 1;
        found = 1;
      }
    }
  }
  IOFree (buffer, 4096);
  return found;
}

// Reads `blocks` 4096-byte blocks from lba of the LUN (absolute, as native_ufs_part_find returned them).
extern "C" int native_ufs_part_read (uint32_t lun, uint64_t lba, uint32_t blocks, void *dst)
{
  if (!gHost.ready || !dst || !blocks || lun > 5) return 0;
  while (blocks) {
    uint32_t chunk = blocks > kXferMax / 4096 ? static_cast<uint32_t> (kXferMax / 4096) : blocks;
    if (hostRead4k (static_cast<uint8_t> (lun), lba, chunk, dst) != kIOReturnSuccess) return 0;
    dst = static_cast<uint8_t *> (dst) + chunk * 4096ULL;
    lba += chunk;
    blocks -= chunk;
  }
  return 1;
}

// Command slots: in use, the most taken at once, takes that waited for a free slot (RootCommands.h), for the log.
extern "C" void native_ufs_slot_stats (uint32_t *slots, uint32_t *peak, uint64_t *waits)
{
  *slots = gSlotCount; *peak = gSlotsPeak; *waits = gSlotWaits;
}

extern "C" int native_ufs_log_sync (void) { return 0; }
extern "C" int native_ufs_log_panic (void) { return 0; }

// Re-read the GPT header and entry array and compare their CRCs with what was recorded at root start. 0 = unchanged.
extern "C" unsigned native_ufs_store_gpt_check (void)
{
  if (!layoutReady () || !gHost.ready) return 1;
  static uint8_t block[4096];
  if (hostRead4k (0, 1, 1, block) != kIOReturnSuccess) return 2;
  uint32_t headerBytes = le32 (block + 12);
  if (headerBytes < 92 || headerBytes > 4096 || rootCrc32 (block, headerBytes, true) != le32 (block + 16) ||
      le32 (block + 16) != gStoreGeometry.headerCrc) return 3;
  uint32_t blocks = (gStoreGeometry.entryCount * 128 + 4095) / 4096;
  static uint8_t entries[4096 * 4];
  if (blocks > 4 || hostRead4k (0, gStoreGeometry.entriesLba, blocks, entries) != kIOReturnSuccess) return 4;
  return rootCrc32 (entries, gStoreGeometry.entryCount * 128) == gStoreGeometry.entriesCrc ? 0 : 5;
}

// One read-only window of the root image as a block device: 512-byte sectors on top of 4096-byte
// UFS blocks, so the unchanged dmg disk images (GPT with 512-byte sectors) parse as they do on
// the virtio path.
class NativeUfsBlock : public IOBlockStorageDevice {
  OSDeclareDefaultStructors (NativeUfsBlock)
  NativeUfs *controller = nullptr;
  uint64_t absolute = 0;      // byte offset of the window on LUN 0
  uint64_t bytes = 0;
  char label[32] = {};
  // Requests run concurrently, each with its own bounce buffer from the pool: a request verifies and copies the snapshot in its
  // own buffer, so no lock is held across the read, the integrity check or the copy (RootWindowRead.h).
  // UniXNU-piano: 4 bounces of kDataMax by default (as before); native-ufs-async=N gives N (one per read worker, at most kBounces),
  // native-ufs-bounce=KiB makes them bigger (physically contiguous, so one command fills one; bounceMd keeps their descriptors).
  static constexpr unsigned kBounces = 16;
  uint8_t *bounces[kBounces] = {};
  uint32_t bounceBytes[kBounces] = {};
  IOBufferMemoryDescriptor *bounceMd[kBounces] = {};
  uint32_t bounceFree = 0;
  IOLock *windowLock = nullptr;   // guards bounceFree
  bool online = false;
  bool allocBounce (unsigned k);
  unsigned takeBounce ()
  {
    const uint64_t waitStart = hostPerfNow ();
    bool waited = false;
    IOLockLock (windowLock);
    while (!bounceFree) {
      waited = true;
      IOLockSleep (windowLock, &bounceFree, THREAD_UNINT);
    }
    const unsigned k = static_cast<unsigned> (__builtin_ctz (bounceFree));
    bounceFree &= ~(1U << k);
    IOLockUnlock (windowLock);
    if (waited) hostPerfSpan (kUfsPerfBounceWait, waitStart, 0);
    return k;
  }
  void giveBounce (unsigned k)
  {
    IOLockLock (windowLock);
    bounceFree |= 1U << k;
    IOLockWakeup (windowLock, &bounceFree, true);
    IOLockUnlock (windowLock);
  }
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  struct vr_view verified = {};
  vm_offset_t verifiedStorage = 0;
  vm_size_t verifiedStorageBytes = 0;
  bool configureVerification ();
#endif
public:
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  bool authenticatesVolume (const char *uuid, uint8_t *manifestDigest = nullptr) const;
  bool signedVolumeUuid (char out[37]) const;
#endif
  const char *windowLabel () const { return label; }
  bool configure (const char *name, uint64_t absoluteOffset, uint64_t size);
  bool start (IOService *provider) override;
  void free () override;
  IOReturn doEjectMedia () override { return kIOReturnUnsupported; }
  IOReturn doFormatMedia (UInt64) override { return kIOReturnNotWritable; }
  UInt32 doGetFormatCapacities (UInt64 *, UInt32) const override { return 0; }
  char *getVendorString () override { return const_cast<char *> ("Native"); }
  char *getProductString () override { return label; }
  char *getRevisionString () override { return const_cast<char *> ("1.0"); }
  char *getAdditionalDeviceInfoString () override { return const_cast<char *> ("UFS root image window, read-only"); }
  IOReturn reportBlockSize (UInt64 *value) override { *value = 512; return kIOReturnSuccess; }
  IOReturn reportEjectability (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportMaxValidBlock (UInt64 *value) override { *value = bytes / 512 - 1; return kIOReturnSuccess; }
  IOReturn reportMediaState (bool *present, bool *changed) override {
    *present = online; if (changed) *changed = false; return kIOReturnSuccess;
  }
  IOReturn reportRemovability (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportWriteProtection (bool *value) override { *value = true; return kIOReturnSuccess; }
  IOReturn doSynchronizeCache () override {
    if (!online) return kIOReturnNotReady;
    return kIOReturnSuccess;
  }
  IOReturn doSynchronize (UInt64, UInt64, IOOptionBits) override { return doSynchronizeCache (); }
  IOReturn getWriteCacheState (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn setWriteCacheState (bool) override { return kIOReturnUnsupported; }
  IOReturn doAsyncReadWrite (IOMemoryDescriptor *, UInt64, UInt64, IOStorageAttributes *, IOStorageCompletion *) override;
  // One window read, start to completion (the caller's thread, or a read worker with native-ufs-async).
  __attribute__((noinline)) BlockIOResult transfer (IOMemoryDescriptor *buffer, UInt64 block, UInt64 count, UInt64 requestStart);
  // native-ufs-direct: the read straight into the buffer's pages; false (nothing read) when it does not qualify. *held: a command of
  // it may still be live on a quarantined transport (the request must then never be completed).
  bool readDirect (IOMemoryDescriptor *buffer, UInt64 block, UInt64 count, UfsWindowResult *outcome, bool *held);
};
OSDefineMetaClassAndStructors (NativeUfsBlock, IOBlockStorageDevice)

#if defined(NATIVE_UFS_SOURCE_API) && NATIVE_UFS_SOURCE_API
// The source runtime owns registration and attachment after IOStorageFamily
// has loaded. No second IOKit personality starts this service in that mode.
extern "C" IOService *native_ufs_source_create (void)
{
  return new NativeUfs;
}
#endif

extern "C" {
volatile uint32_t native_ufs_blocks_published = 0;
volatile uint64_t native_ufs_block_reads = 0;
volatile uint64_t native_ufs_bytes_read = 0;   // the root and Data windows' bytes handed up (native-ufs-iolog)
volatile uint64_t native_ufs_block_failures = 0;
}

static char gRootDiagnosticText[2500];
static char gRootMediaText[1000];
// Passive diagnostic reader: cached software values only. It must remain safe
// when called from an IRQ while the transport is busy: no locks, allocations,
// MMIO reads, queue resets, or changes to the command/trust state. Fields can
// represent adjacent updates; this is explicitly not an atomic HW snapshot.
extern "C" void native_ufs_progress_text (char *out, size_t size)
{
  UfsRootDiagnostics sample = gRootDiagnostic;
  sample.published = native_ufs_blocks_published;
  sample.reads = native_ufs_block_reads;
  sample.failures = native_ufs_block_failures;
  formatUfsRootDiagnostics (out, size, sample, "cached values; not a new HW fault sample", "UFS CACHED SNAPSHOT");
}

static void rootDiagnosticFailure (const char *reason)
{
  // Kept even when the panic diagnostic is off, so the boot page can say why nothing was published.
  native_ufs_root_failure = reason;
  IOLog ("NativeUfs: FAILED at %s: %s\n", gRootDiagnostic.stage ? gRootDiagnostic.stage : "?", reason ? reason : "?");
  if (!gRootDiagnosticEnabled) return;
  gRootDiagnostic.published = native_ufs_blocks_published;
  gRootDiagnostic.reads = native_ufs_block_reads;
  gRootDiagnostic.failures = native_ufs_block_failures;
  formatUfsRootDiagnostics (gRootDiagnosticText, sizeof (gRootDiagnosticText), gRootDiagnostic, reason);
  strlcat (gRootDiagnosticText, gRootMediaText, sizeof (gRootDiagnosticText));
  IOLog ("%s\n", gRootDiagnosticText);   // UniXNU-piano: the panic text does not reach the pstore mailbox yet
  IOSleep (200);
  panic ("%s", gRootDiagnosticText);
}

bool NativeUfsBlock::configure (const char *name, uint64_t absoluteOffset, uint64_t size)
{
  if (!name || !ufsWindowGeometry (absoluteOffset, size)) {
    return false;
  }
  strlcpy (label, name, sizeof (label));
  absolute = absoluteOffset;
  bytes = size;
  windowLock = IOLockAlloc ();
  if (!windowLock) return false;
  const unsigned wanted = gReadWorkers > 4 ? (gReadWorkers < kBounces ? gReadWorkers : kBounces) : 4;
  unsigned big = 0;
  for (unsigned k = 0; k < wanted; ++k) {
    if (!allocBounce (k)) {
      if (!k) return false;
      break;
    }
    if (bounceBytes[k] > kDataMax) ++big;
    bounceFree |= 1U << k;
  }
  if (gReadWorkers || gBounceBytes > kDataMax || gPerf)
    IOLog ("NativeUfs: %s window: %u bounces, %u of them %u KiB (physically contiguous), the others %u KiB\n", label,
           static_cast<unsigned> (__builtin_popcount (bounceFree)), big, gBounceBytes >> 10, kDataMax >> 10);
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  // Reads are served only after each 4096-byte integrity block verifies against the owner-signed
  // policy; without a matching policy the device is never published.
  return configureVerification ();
#else
  return true;
#endif
}

// Data objects of the root image (version 2 manifest), recorded by startRoot before windows are configured.
static RootWindow gRootObject[4];
static uint32_t gRootObjects;
static uint64_t gRootObjectBase;

#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
volatile uint64_t native_ufs_verified_blocks = 0;

// Read the hash table of a header-only policy from the root image object "<window>.vroot" into `table`.
// The bytes are untrusted here; vr_open checks them against the digest in the signed header.
static bool readPolicyTable (const char *window, uint8_t *table, uint64_t tableBytes)
{
  char name[32];
  if (snprintf (name, sizeof (name), "%s.vroot", window) >= static_cast<int> (sizeof (name))) return false;
  const RootWindow *object = nullptr;
  for (unsigned i = 0; i < gRootObjects; ++i)
    if (!strcmp (gRootObject[i].name, name)) object = &gRootObject[i];
  if (!object || object->size != tableBytes) return false;
  uint64_t lba = (gRootObjectBase + object->offset) / 4096, done = 0;
  while (done < tableBytes) {
    uint64_t left = tableBytes - done;
    uint32_t blocks = static_cast<uint32_t> (left >= kDataMax ? kDataMax / 4096 : (left + 4095) / 4096);
    if (hostRead4k (0, lba, blocks, gScratch) != kIOReturnSuccess) return false;
    uint64_t take = left < blocks * 4096ULL ? left : blocks * 4096ULL;
    memcpy (table + done, gScratch, take);
    done += take;
    lba += blocks;
  }
  return true;
}
volatile uint32_t native_ufs_integrity_failures = 0;

bool NativeUfsBlock::configureVerification ()
{
  rootStage ("policy selection");
  gRootDiagnostic.windowBytes = bytes;
  gRootDiagnostic.policyCount = verified_root_policy_count;
  gRootDiagnostic.verify = 0xffffffff;
  // Select the one policy whose signed image size equals this window; two matches are refused.
  const uint8_t *manifest = nullptr;
  uint64_t manifestBytes = 0;
  if (!verified_root_policy_count || verified_root_policy_count > 16) {
    rootStage ("policy count invalid");
    return false;
  }
  for (uint64_t index = 0; index < verified_root_policy_count; ++index) {
    const NativeVerifiedBlockPolicy &policy = verified_root_policies[index];
    if (!policy.manifest || policy.manifestBytes < VR_HEADER_BYTES + VR_SIGNATURE_BYTES) {
      rootStage ("policy envelope invalid");
      return false;
    }
    uint64_t imageBytes = 0;
    for (unsigned i = 0; i < 8; ++i) {
      imageBytes |= static_cast<uint64_t> (policy.manifest[24 + i]) << (8 * i);
    }
    if (imageBytes != bytes) {
      continue;
    }
    if (manifest) {
      rootStage ("duplicate capacity-matching policy");
      return false;
    }
    manifest = policy.manifest;
    manifestBytes = policy.manifestBytes;
  }
  if (!manifest) {
    rootStage ("no capacity-matching policy");
    return false;
  }
  // A header-only policy carries its hash table in the root image instead of the boot image.
  const bool headerOnly = manifestBytes == VR_HEADER_BYTES + VR_SIGNATURE_BYTES;
  uint64_t hashBytes = 0;
  if (headerOnly) {
    uint64_t count = 0;
    for (unsigned i = 0; i < 8; ++i) count |= static_cast<uint64_t> (manifest[32 + i]) << (8 * i);
    if (!count || count > (UINT64_MAX - manifestBytes) / 32) {
      rootStage ("policy header block count");
      return false;
    }
    hashBytes = count * 32;
    manifestBytes += hashBytes;
  }
  rootStage ("policy storage");
  vm_size_t tableBytes = round_page (static_cast<vm_size_t> (manifestBytes));
  if (tableBytes < manifestBytes || tableBytes > UINT64_MAX - 4096) {
    rootStage ("policy size overflow");
    return false;
  }
  verifiedStorageBytes = tableBytes + 4096;
  rootStage ("policy allocation");
  if (kmem_alloc (kernel_map, &verifiedStorage, verifiedStorageBytes,
                  static_cast<kma_flags_t> (KMA_KOBJECT | KMA_DATA), VM_KERN_MEMORY_SECURITY) != KERN_SUCCESS) {
    return false;
  }
  if (headerOnly) {
    memcpy (reinterpret_cast<void *> (verifiedStorage), manifest, VR_HEADER_BYTES + VR_SIGNATURE_BYTES);
    rootStage ("policy table object read");
    if (!readPolicyTable (label, reinterpret_cast<uint8_t *> (verifiedStorage) + VR_HEADER_BYTES + VR_SIGNATURE_BYTES,
                          hashBytes)) {
      return false;
    }
  } else {
    memcpy (reinterpret_cast<void *> (verifiedStorage), manifest, manifestBytes);
  }
  uint8_t *key = reinterpret_cast<uint8_t *> (verifiedStorage + tableBytes);
  memcpy (key, verified_root_key, VR_KEY_BYTES);
  rootStage ("policy read-only protection");
  if (mach_vm_protect (kernel_map, verifiedStorage, verifiedStorageBytes,
                       TRUE, VM_PROT_READ) != KERN_SUCCESS) {
    return false;
  }
  rootStage ("owner signature and hash table");
  int status = vr_open (reinterpret_cast<const uint8_t *> (verifiedStorage), manifestBytes, key, 1,
                        &vr_xnu_crypto, &verified);
  gRootDiagnostic.verify = static_cast<uint32_t> (status);
  return status == VR_OK && verified.image_bytes == bytes;
}

bool NativeUfsBlock::authenticatesVolume (const char *uuid, uint8_t *manifestDigest) const
{
  if (!uuid || !online || !verifiedStorage || !verified.hashes) {
    return false;
  }
  static const char hex[] = "0123456789ABCDEF";
  char expected[37];
  unsigned at = 0;
  for (unsigned i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      expected[at++] = '-';
    }
    expected[at++] = hex[verified.volume_uuid[i] >> 4];
    expected[at++] = hex[verified.volume_uuid[i] & 15];
  }
  expected[at] = 0;
  if (strcmp (uuid, expected)) {
    return false;
  }
  if (manifestDigest) {
    // Hash only the authenticated envelope, excluding allocation padding and the key.
    const uint64_t envelope = VR_HEADER_BYTES + VR_SIGNATURE_BYTES + verified.block_count * 32;
    SHA384_CTX context;
    SHA384_Init (&context);
    SHA384_Update (&context, reinterpret_cast<const void *> (verifiedStorage), envelope);
    SHA384_Final (manifestDigest, &context);
  }
  return true;
}

bool NativeUfsBlock::signedVolumeUuid (char out[37]) const
{
  if (!verifiedStorage || !verified.hashes) {
    return false;
  }
  static const char hex[] = "0123456789ABCDEF";
  unsigned at = 0;
  for (unsigned i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      out[at++] = '-';
    }
    out[at++] = hex[verified.volume_uuid[i] >> 4];
    out[at++] = hex[verified.volume_uuid[i] & 15];
  }
  out[at] = 0;
  return true;
}

// Called from the root authorization query in NativeVirtioBlock: -1 when `provider` is not a
// UFS window, otherwise 1 if its signed volume UUID equals `uuid`, else 0.
extern "C" int native_ufs_block_authenticates (IOService *provider, const char *uuid, uint8_t *digest)
{
  NativeUfsBlock *block = OSDynamicCast (NativeUfsBlock, provider);
  if (!block) {
    return -1;
  }
  return block->authenticatesVolume (uuid, digest) ? 1 : 0;
}
#endif

extern "C" volatile uint64_t native_ufs_async_queued = 0;

// One bounce of the window: today's kDataMax from IOMalloc, or with native-ufs-bounce one physically contiguous, DMA-reachable buffer
// of gBounceBytes (hostRead4k then reads it with one zero-copy command); a refusal falls back to kDataMax.
bool NativeUfsBlock::allocBounce (unsigned k)
{
  if (gBounceBytes > kDataMax) {
    IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithOptions (
      kernel_task, static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) |
      static_cast<IOOptionBits> (kIOMemoryMapperNone), gBounceBytes, 4096);
    if (md) {
      uint8_t *va = static_cast<uint8_t *> (md->getBytesNoCopy ());
      IOByteCount contiguous = 0;
      const uint64_t pa = md->getPhysicalSegment (0, &contiguous, kIOMemoryMapperNone);
      if (va && pa && !(pa & 4095) && !(reinterpret_cast<uintptr_t> (va) & 4095) && contiguous >= gBounceBytes &&
          hostDmaAddress (va) == pa && hostDmaAddress (va + gBounceBytes - 4096) == pa + gBounceBytes - 4096) {
        bounces[k] = va;
        bounceBytes[k] = gBounceBytes;
        bounceMd[k] = md;
        return true;
      }
      md->release ();
    }
  }
  bounces[k] = static_cast<uint8_t *> (IOMalloc (kDataMax));
  bounceBytes[k] = kDataMax;
  return bounces[k] != nullptr;
}

bool NativeUfsBlock::start (IOService *provider)
{
  controller = OSDynamicCast (NativeUfs, provider);
  if (controller) controller->retain ();
  if (!controller || !bounceFree || !windowLock || !IOBlockStorageDevice::start (provider)) {
    return false;
  }
  markInternalStorage (this, "UFS");
  online = true;
  // native-ufs-maxio=KiB: the read size the layers above may send (IOBlockStorageDriver, the BSD client's DKIOCGETMAXBYTECOUNTREAD that
  // sizes the file systems' clusters); set before registerService, which starts IOBlockStorageDriver. Write keys stay absent.
  if (gMaxIoBytes) {
    setProperty (kIOMaximumByteCountReadKey, gMaxIoBytes, 64);
    setProperty (kIOMaximumBlockCountReadKey, gMaxIoBytes / 512, 64);
  }
  registerService ();
  return true;
}

IOReturn NativeUfsBlock::doAsyncReadWrite (IOMemoryDescriptor *buffer, UInt64 block, UInt64 count,
                                           IOStorageAttributes *, IOStorageCompletion *completion)
{
  if (!buffer || !completion || !completion->action || !count || block >= bytes / 512 ||
      count > bytes / 512 - block || buffer->getLength () < count * 512) {
    return kIOReturnBadArgument;
  }
  if (!online) {
    return kIOReturnNotReady;
  }
  if (buffer->getDirection () != kIODirectionIn) {
    return kIOReturnNotWritable;
  }
  // native-ufs-perf: the request's size and alignment on the 4 KiB device blocks, and its time from here to its completion.
  const uint64_t requestStart = hostPerfNow ();
  if (requestStart) {
    const uint64_t length = count * 512;
    unsigned bucket = 0;
    while (bucket < kPerfSizeBuckets - 1 && length > (4096ULL << bucket)) ++bucket;
    __atomic_fetch_add (&gPerfSize[bucket], 1, __ATOMIC_RELAXED);
    if (((absolute + block * 512) | length) & 4095) __atomic_fetch_add (&gPerfUnaligned, 1, __ATOMIC_RELAXED);
    perfDepth (gPerfRequests, 1);
  }
  const IOReturn result = controller->reads.submit(this, buffer, block, count, *completion, requestStart);
  if (result == kIOReturnSuccess) __atomic_fetch_add (&native_ufs_async_queued, 1, __ATOMIC_RELAXED);
  else if (requestStart) perfDepth (gPerfRequests, -1);
  return result;
}

BlockIOResult NativeUfsBlock::transfer (IOMemoryDescriptor *buffer, UInt64 block, UInt64 count, UInt64 requestStart)
{
  hostPerfSpan (kUfsPerfQueue, requestStart, 0);
  struct Operations {
    IOMemoryDescriptor *buffer;
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
    const vr_view *view;
#endif
    void lock () {}     // the request's own bounce buffer holds its snapshot
    void unlock () {}
    IOReturn read (uint64_t lba, uint32_t blocks, void *out) {
      uint64_t t0 = timerTicks ();
      IOReturn r = hostRead4k (0, lba, blocks, out);
      __atomic_fetch_add (&native_ufs_read_ticks, timerTicks () - t0, __ATOMIC_RELAXED);
      return r;
    }
    IOReturn verify (uint64_t index, const void *data, size_t length) {
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
      uint64_t t0 = timerTicks ();
      int status = vr_verify_block (view, index, data, length, &vr_xnu_crypto);
      __atomic_fetch_add (&native_ufs_verify_ticks, timerTicks () - t0, __ATOMIC_RELAXED);
      if (status != VR_OK) {
        rootStage ("read block integrity");
        gRootDiagnostic.verify = static_cast<uint32_t> (status);
        __atomic_fetch_add (&native_ufs_integrity_failures, 1, __ATOMIC_RELAXED);
        return kIOReturnNotPrivileged;
      }
      __atomic_fetch_add (&native_ufs_verified_blocks, 1, __ATOMIC_RELAXED);
#if defined(NATIVE_UFS_SOURCE_API) && NATIVE_UFS_SOURCE_API
      boot_progress_poll ();
#else
      if (boot_progress_poll) boot_progress_poll ();
#endif
#else
      (void) index; (void) data; (void) length;
#endif
      return kIOReturnSuccess;
    }
    uint64_t copy (uint64_t offset, const void *data, uint64_t length) {
      const uint64_t copyStart = hostPerfNow ();
      uint64_t copied = buffer->writeBytes (offset, data, length);
      hostPerfSpan (kUfsPerfCopy, copyStart, length);
      if (copied == length) {
        __atomic_fetch_add (&native_ufs_block_reads, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add (&native_ufs_bytes_read, length, __ATOMIC_RELAXED);
      }
      return copied;
    }
  } operations = { buffer
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
    , &verified
#endif
  };
  UfsWindowResult outcome;
  bool held = false;
  if (!gDirect || !readDirect (buffer, block, count, &outcome, &held)) {
    const unsigned bounceIndex = takeBounce ();
    outcome = ufsReadWindow (operations, absolute, bytes, block, count, bounces[bounceIndex], bounceBytes[bounceIndex]);
    giveBounce (bounceIndex);
  }
  IOReturn result = outcome.status;
  uint64_t done = outcome.done;
  if (held) {
    // A direct command timed out or met a fatal status: the controller may still write these pages. The request is never completed
    // and its descriptor stays retained and prepared, so the client cannot drop the pages under that DMA (review N2, 2026-11-14).
    __atomic_fetch_add (&native_ufs_block_failures, 1, __ATOMIC_RELAXED);
    gRootDiagnostic.result = static_cast<uint32_t> (result);
    IOLog ("NativeUfs: %s: direct read of %llu sectors at %llu held: the transport is quarantined with its command possibly live; "
           "the request is never completed (its pages stay the controller's)\n", label, count, block);
    if (requestStart) perfDepth (gPerfRequests, -1);
    rootDiagnosticFailure ("root window read failed (direct, held)");
    return {result, done, true};
  }
  if (result != kIOReturnSuccess) {
    __atomic_fetch_add (&native_ufs_block_failures, 1, __ATOMIC_RELAXED);
    gRootDiagnostic.result = static_cast<uint32_t> (result);
    rootDiagnosticFailure ("root window read failed");
  }
  if (requestStart) {
    hostPerfSpan (kUfsPerfRequest, requestStart, done);
    perfDepth (gPerfRequests, -1);
  }
  return {result, done};
}

// native-ufs-direct=1 (UniXNU-piano, 2026-11-14): the request's device blocks DMA'd into the client's own pages. The buffer is prepared
// (wired) for the read and completed after it; the whole request is checked before the first command (whole device blocks, every
// segment page aligned, whole pages, within the stream's reach, at most kMaxPrds entries per 1 MiB), so a request either goes
// entirely this way or entirely through a bounce. Each command's pages are cleaned and invalidated before it and invalidated after it
// (nothing writes them meanwhile: a read is in flight into them). A failed piece ends the read with its error and the bytes of the pieces
// before it, never a short success (review N1): a quarantine by another command shows as the next piece's refusal. A piece whose own
// command was rung and did not complete (a timeout or a transfer error: the controller may still own its pages) sets *held: the
// buffer stays prepared and the driver withholds completion (review N2). Since review H1 (2026-11-14) only that: a piece
// refused before its doorbell (another command's quarantine, a fatal status seen first) or completed with a bad response fails
// with its error like any other, even when it is the one that quarantined the transport.
bool NativeUfsBlock::readDirect (IOMemoryDescriptor *buffer, UInt64 block, UInt64 count, UfsWindowResult *outcome, bool *held)
{
  *held = false;
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  (void) buffer; (void) block; (void) count; (void) outcome;
  return false;
#else
  // The window's geometry and the request's bounds, as the bounce path's ufsReadWindow checks them (review N3): a refusal here sends the
  // request there, which answers kIOReturnBadArgument.
  if (!ufsWindowGeometry (absolute, bytes) || !count || block >= bytes / 512 || count > bytes / 512 - block) return false;
  const uint64_t start = absolute + block * 512, length = count * 512;
  if (((start | length) & 4095) || !gDmaLimit) return false;
  if (buffer->prepare (kIODirectionIn) != kIOReturnSuccess) return false;
  struct Segments {
    IOMemoryDescriptor *buffer;
    uint64_t operator() (uint64_t at, uint64_t *length) {
      IOByteCount segment = 0;
      const addr64_t address = buffer->getPhysicalSegment (at, &segment, kIOMemoryMapperNone);
      *length = segment;
      return address;
    }
  } segments = { buffer };
  UfsPrd prd[kMaxPrds];
  for (uint64_t at = 0; at < length; at += kXferMax) {
    const uint64_t piece = length - at < kXferMax ? length - at : kXferMax;
    if (!hostPrdsFromSegments (segments, at, piece, prd, gDmaLimit)) {
      buffer->complete (kIODirectionIn);
      return false;
    }
  }
  const uint64_t directStart = hostPerfNow ();
  UfsWindowResult result = { kIOReturnSuccess, 0 };
  for (uint64_t at = 0; at < length; at += kXferMax) {
    const uint64_t piece = length - at < kXferMax ? length - at : kXferMax;
    const unsigned prds = hostPrdsFromSegments (segments, at, piece, prd, gDmaLimit);
    if (!prds) { result.status = kIOReturnIOError; break; }   // checked above; the buffer is wired and cannot change
    hostFlushPhys (prd, prds);
    bool live = false;
    const uint64_t t0 = timerTicks ();
    result.status = hostReadPrd (0, (start + at) / 4096, static_cast<uint32_t> (piece / 4096), prd, prds, &live);
    __atomic_fetch_add (&native_ufs_read_ticks, timerTicks () - t0, __ATOMIC_RELAXED);
    if (result.status != kIOReturnSuccess && live) {
      *held = true;   // this command may still be live: no CPU access to its pages, the buffer stays prepared
      break;
    }
    hostFlushPhys (prd, prds);
    if (result.status != kIOReturnSuccess) break;   // the error and the pieces before it
    result.done += piece;
    __atomic_fetch_add (&native_ufs_block_reads, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add (&native_ufs_bytes_read, piece, __ATOMIC_RELAXED);
  }
  if (result.status == kIOReturnSuccess && result.done != length) result.status = kIOReturnIOError;   // never a short success
  if (!*held) buffer->complete (kIODirectionIn);
  hostPerfSpan (kUfsPerfDirect, directStart, result.done);
  *outcome = result;
  return true;
#endif
}

void NativeUfsBlock::free ()
{
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
  if (verifiedStorage) {
    kmem_free (kernel_map, verifiedStorage, verifiedStorageBytes);
    verifiedStorage = 0;
  }
#endif
  for (unsigned k = 0; k < kBounces; ++k) {
    if (bounceMd[k]) bounceMd[k]->release ();
    else if (bounces[k]) IOFree (bounces[k], kDataMax);
    bounceMd[k] = nullptr;
    bounces[k] = nullptr;
    bounceBytes[k] = 0;
  }
  bounceFree = 0;
  if (windowLock) {
    IOLockFree (windowLock);
    windowLock = nullptr;
  }
  if (controller) controller->release ();
  IOBlockStorageDevice::free ();
}

// Ordered publication of the root windows. The original owner-trust code resolves the SystemOS
// volume by UUID immediately after the root is mounted, so SystemOS must already have published its
// volume media by then; the OS window (whose volume is the root being waited for) goes last.
static NativeUfsBlock *gPendingDevice[4];
static unsigned gPending;
static bool gPendingAttached[4];
static char gPendingUuid[4][37];
static UfsRootPlan gPublicationPlan;
static NativeUfs *gPendingProvider;

static bool mediaWithUuidExists (const char *uuid, NativeUfsBlock *window)
{
  OSDictionary *matching = IOService::serviceMatching ("IOMedia");
  OSDictionary *properties = OSDictionary::withCapacity (1);
  OSString *wanted = OSString::withCString (uuid);
  bool found = false;
  if (matching && properties && wanted && properties->setObject ("UUID", wanted) &&
      matching->setObject ("IOPropertyMatch", properties)) {
    OSIterator *iterator = IOService::getMatchingServices (matching);
    if (iterator) {
      for (unsigned matches = 0; matches < 64 && !found; ++matches) {
        IORegistryEntry *media = OSDynamicCast (IORegistryEntry, iterator->getNextObject ());
        if (!media) break;
        IORegistryIterator *parents = IORegistryIterator::iterateOver (
          media, gIOServicePlane, kIORegistryIterateRecursively | kIORegistryIterateParents);
        if (parents) {
          found = ufsMediaHasAncestor (*parents, window);
          parents->release ();
        }
      }
      iterator->release ();
    }
  }
  OSSafeReleaseNULL (wanted);
  OSSafeReleaseNULL (properties);
  OSSafeReleaseNULL (matching);
  return found;
}

// What sits below the window in the service plane, matched or not (getMatchingServices lists only services whose matching has
// finished, so media held up in matching would not show): each entry's class, BSD name, busy count and whether its matching is done.
static void captureMissingMedia (const char *uuid, IOService *window)
{
  int used = snprintf (gRootMediaText, sizeof (gRootMediaText), "Waiting for signed UUID %s\n", uuid);
  IORegistryIterator *children = window ? IORegistryIterator::iterateOver (window, gIOServicePlane, kIORegistryIterateRecursively) : nullptr;
  unsigned count = 0;
  while (children && used < int (sizeof (gRootMediaText)) - 160 && count++ < 8) {
    IOService *entry = OSDynamicCast (IOService, children->getNextObject ());
    if (!entry) break;
    OSString *id = OSDynamicCast (OSString, entry->getProperty ("UUID"));
    OSString *bsd = OSDynamicCast (OSString, entry->getProperty (kIOBSDNameKey));
    used += snprintf (gRootMediaText + used, sizeof (gRootMediaText) - used, "%.32s %.12s busy=%u matched=%u uuid=%.36s\n",
                      entry->getMetaClass ()->getClassName (), bsd ? bsd->getCStringNoCopy () : "-", entry->getBusyState (),
                      entry->isInactive () ? 2u : (entry->getState () & kIOServiceMatchedState) ? 1u : 0u,
                      id ? id->getCStringNoCopy () : "-");
  }
  OSSafeReleaseNULL (children);
}

// Used only for objects that were never started/published. Started objects
// retain their owner references even on a later failure; clients can have I/O.
static void discardPendingWindow (unsigned index)
{
  NativeUfsBlock *device = gPendingDevice[index];
  if (!device) return;
  if (gPendingAttached[index]) device->detach (gPendingProvider);
  gPendingAttached[index] = false;
  gPendingDevice[index] = nullptr;
  device->release ();
}

static void publishThread (void *, wait_result_t)
{
  // UniXNU-piano (2026-11-11): publish no window before IOResources has matched IOBSD. Otherwise AppleAPFSContainer::start can run on
  // a window first: it takes APFS's module lock and waits for that matching, which itself waits in com_apple_filesystems_apfs::start
  // for the lock (the same deadlock NativeRamBlock's publishWhenBSDMatched avoids). Seen on the tablet as "!BSD", both windows busy
  // for 30 s and no root, whenever the windows came up before IOBSD (a slower display start or an accelerator shifted the timing).
  // The same match as IOKitBSDInit's "!BSD" wait: IOResources once its matching for the IOBSD resource has finished.
  if (OSDictionary *matching = IOService::serviceMatching ("IOResources")) {
    if (const OSSymbol *bsd = OSSymbol::withCString (kIOBSDKey)) { matching->setObject ("IOResourceMatched", bsd); bsd->release (); }
    rootStage ("waiting for IOBSD");
    if (IOService *resources = IOService::waitForMatchingService (matching, 60ULL * kSecondScale)) resources->release ();
    else IOLog ("NativeUfs: IOBSD not matched after 60 s; publishing anyway\n");
    matching->release ();
  }
  struct Operations {
    bool start (unsigned index) {
      NativeUfsBlock *device = gPendingDevice[index];
      rootStage ("root window service start");
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Start);
      gRootDiagnostic.publicationWindow = index;
      if (!device->start (gPendingProvider)) return false;
      native_ufs_blocks_published = native_ufs_blocks_published + 1;
      IOLog ("NativeUfs: published %s\n", device->windowLabel ());
      return true;
    }
    bool wait (unsigned index) {
      NativeUfsBlock *device = gPendingDevice[index];
      const char *uuid = gPendingUuid[index];
      rootStage ("media publication");
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Media);
      gRootDiagnostic.publicationWindow = index;
      bool ready = false;
#if defined(NATIVE_UFS_UNVERIFIED_ROOT) && NATIVE_UFS_UNVERIFIED_ROOT && !(defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK)
      if (!uuid[0]) {
        unsigned tick = 0;
        for (; tick < 300 && (tick < 5 || device->getBusyState ()); ++tick) IOSleep (100);
        IOLog ("NativeUfs: %s matched after %u ms (busy %u, unverified)\n", device->windowLabel (), tick * 100, device->getBusyState ());
        return true;
      }
#endif
      // Diagnostic mode affects reporting only, never the dependency gate.
      for (unsigned tick = 0; tick <= 300; ++tick) {
        ready = mediaWithUuidExists (uuid, device);
        if (ready || tick == 300) break;
        if (tick && tick % 50 == 0) {
          // Every 5 s: what the IOKit side has published so far, and whether the window's own matching is still busy.
          captureMissingMedia (uuid, device);
          IOLog ("NativeUfs: %s volume %s still missing after %u s, window busy %u\n%s", device->windowLabel (), uuid,
                 tick / 10, device->getBusyState (), gRootMediaText);
        }
        IOSleep (100);
      }
      IOLog ("NativeUfs: %s volume %s %s\n", device->windowLabel (), uuid, ready ? "ready" : "not ready");
      if (!ready) {
        captureMissingMedia (uuid, device);
        IOLog ("NativeUfs: media at timeout, window busy %u\n%s", device->getBusyState (), gRootMediaText);
      }
      return ready;
    }
    void discard (unsigned index) { discardPendingWindow (index); }
  } operations;
  UfsRootPublicationResult result = ufsPublishRootWindows (operations, gPublicationPlan);
  if (result.phase != UfsRootPhase::Complete) {
    gRootDiagnostic.result = result.phase == UfsRootPhase::Start ? kIOReturnIOError : kIOReturnTimeout;
    const char *reason = result.phase == UfsRootPhase::Start ? "root window service start failed" :
      (!strcmp (gPendingDevice[result.index]->windowLabel (), "SystemOS") ?
       "SystemOS signed volume not found" : "signed root window volume not found");
    IOLog ("NativeUfs: root publisher stopped at window %u; published=%u\n", result.index, result.published);
    // Start failures have already released their unpublished object; do not
    // dereference it here. The media-failure object is deliberately retained.
    rootDiagnosticFailure (reason);
  }
  gPendingProvider->release ();  // Balanced with successful thread dispatch.
}

// Memory snapshot (native-ufs-probe=13): root mode as usual, then, after a delay, the kernel's own
// page counters on the panic screen. Observation only.
extern "C" {
extern unsigned int vm_page_free_count, vm_page_active_count, vm_page_inactive_count,
  vm_page_wire_count, vm_page_speculative_count, vm_page_purgeable_count;
extern uint32_t vm_page_pages;
extern unsigned int memorystatus_available_pages;
extern int nprocs;
}

// native-ufs-iolog=S (UniXNU-piano, 2026-11-14, the boot-time question): for S seconds after NativeUfs starts, one line a second with
// the reads and MiB handed up in that second, so a boot log tells an I/O-bound stretch (launchd's 40 s before its first line) from
// a CPU-bound one. Off by default; nothing else changes.
// native-ufs-perf=1: two lines after each iolog second with reads in it (UniXNU-piano, 2026-11-14). Times in microseconds.
//   perf N s: req R (K KiB) avg A us max M us, queue Q us, copy C us/MiB; qd D max X busy B%; sizes s4K/8K/16K/32K/64K/128K/256K/512K/
//             1M/more, unaligned U, bounce waits W
//   perf N s: cmd Z zc + S slot (K KiB) avg A us; dev avg D us max M us, F MB/s busy; clean C inval I slotcopy P us/MiB; take T us;
//             qd D max X busy B%
// req: window reads handed to NativeUfs (from doAsyncReadWrite to the completion; queue: waiting for a read worker); cmd: the UFS
// READ(10) commands (zc straight into the bounce, slot through the slot's 128 KiB data area); dev: doorbell to completion seen;
// qd/busy: the time-weighted number in flight and the share of the second with at least one.
static uint64_t perfMicros (uint64_t ticks)
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds (ticks, &ns);
  return ns / 1000;
}
static UfsPerfSum perfTake (unsigned kind)
{
  UfsPerfSum &sum = gPerfSum[kind];
  UfsPerfSum out;
  out.count = __atomic_exchange_n (&sum.count, 0, __ATOMIC_RELAXED);
  out.ticks = __atomic_exchange_n (&sum.ticks, 0, __ATOMIC_RELAXED);
  out.bytes = __atomic_exchange_n (&sum.bytes, 0, __ATOMIC_RELAXED);
  out.maxTicks = __atomic_exchange_n (&sum.maxTicks, 0, __ATOMIC_RELAXED);
  return out;
}
static UfsPerfDepth perfDepthTake (UfsPerfDepth &depth, uint64_t now)
{
  IOSimpleLockLock (gPerfLock);
  if (depth.last && now > depth.last) {
    depth.area += (now - depth.last) * depth.now;
    if (depth.now) depth.busy += now - depth.last;
  }
  depth.last = now;
  UfsPerfDepth out = depth;
  depth.area = depth.busy = 0;
  depth.max = depth.now;
  IOSimpleLockUnlock (gPerfLock);
  return out;
}
static uint64_t perfAvg (const UfsPerfSum &sum) { return sum.count ? perfMicros (sum.ticks) / sum.count : 0; }
static uint64_t perfPerMiB (const UfsPerfSum &sum) { return sum.bytes ? perfMicros (sum.ticks) * 1048576 / sum.bytes : 0; }

// The kernel's native 4K code-signing counters (k27, XNU_NATIVE_CS_HASH_CACHE, bsd/kern/ubc_subr.c): on 4 KiB pages a signature with
// 16 KiB hash pages is authenticated when it is added (ubc_cs_blob_add -> cs_native4k_prepare): the whole signed range is read with
// vn_rdwr 16 KiB at a time, each 16 KiB block hashed against the signature and its four 4 KiB pages hashed again for the fault-time
// table. full_blocks counts those 16 KiB blocks, ready_blobs the signatures done, page_checks the 4 KiB fault validations against the
// table. Read only, for the third perf line: whether the root windows' bytes in a second are a signature's pre-hash.
extern "C" {
extern unsigned long cs_native4k_full_blocks, cs_native4k_page_checks, cs_native4k_ready_blobs, cs_validate_page_bad_hash;
}
static unsigned long gCsSeen[4];
static void perfCsTake (unsigned long out[4])
{
  const unsigned long now[4] = { __atomic_load_n (&cs_native4k_full_blocks, __ATOMIC_RELAXED),
                                 __atomic_load_n (&cs_native4k_ready_blobs, __ATOMIC_RELAXED),
                                 __atomic_load_n (&cs_native4k_page_checks, __ATOMIC_RELAXED),
                                 __atomic_load_n (&cs_validate_page_bad_hash, __ATOMIC_RELAXED) };
  for (unsigned i = 0; i < 4; ++i) {
    out[i] = now[i] - gCsSeen[i];
    gCsSeen[i] = now[i];
  }
}

static void perfLines (unsigned second, uint64_t windowTicks, bool print)
{
  if (!gPerf || !gPerfLock || !windowTicks) return;
  const uint64_t now = mach_absolute_time ();
  unsigned long cs[4];
  perfCsTake (cs);
  const UfsPerfSum req = perfTake (kUfsPerfRequest), queue = perfTake (kUfsPerfQueue), copy = perfTake (kUfsPerfCopy),
                   bounce = perfTake (kUfsPerfBounceWait), take = perfTake (kUfsPerfTake), clean = perfTake (kUfsPerfClean),
                   dev = perfTake (kUfsPerfDevice), inval = perfTake (kUfsPerfInval), slotCopy = perfTake (kUfsPerfSlotCopy),
                   cmdSlot = perfTake (kUfsPerfCommand), cmdZc = perfTake (kUfsPerfCommandZc),
                   cmdDirect = perfTake (kUfsPerfCommandDirect), direct = perfTake (kUfsPerfDirect), flush = perfTake (kUfsPerfFlush);
  uint64_t size[kPerfSizeBuckets];
  for (unsigned i = 0; i < kPerfSizeBuckets; ++i) size[i] = __atomic_exchange_n (&gPerfSize[i], 0, __ATOMIC_RELAXED);
  const uint64_t unaligned = __atomic_exchange_n (&gPerfUnaligned, 0, __ATOMIC_RELAXED);
  const UfsPerfDepth rq = perfDepthTake (gPerfRequests, now), cq = perfDepthTake (gPerfCommands, now);
  const uint64_t rqx10 = rq.area * 10 / windowTicks, cqx10 = cq.area * 10 / windowTicks;
  const uint64_t busyUs = perfMicros (cq.busy);
  const uint64_t cmds = cmdSlot.count + cmdZc.count + cmdDirect.count, cmdBytes = cmdSlot.bytes + cmdZc.bytes + cmdDirect.bytes;
  const uint64_t cmdAvg = cmds ? perfMicros (cmdSlot.ticks + cmdZc.ticks + cmdDirect.ticks) / cmds : 0;
  if (!print) return;
  IOLog ("NativeUfs: perf %u s: req %llu (%llu KiB) avg %llu us max %llu us, queue %llu us, copy %llu us/MiB; qd %llu.%llu max %u busy "
         "%llu%%; sizes %llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu, unaligned %llu, bounce waits %llu, direct %llu\n",
         second, req.count, req.bytes >> 10, perfAvg (req), perfMicros (req.maxTicks), perfAvg (queue), perfPerMiB (copy),
         rqx10 / 10, rqx10 % 10, rq.max, rq.busy * 100 / windowTicks, size[0], size[1], size[2], size[3], size[4], size[5], size[6],
         size[7], size[8], size[9], unaligned, bounce.count, direct.count);
  IOLog ("NativeUfs: perf %u s: cmd %llu zc + %llu slot + %llu direct (%llu KiB) avg %llu us; dev avg %llu us max %llu us, %llu MB/s "
         "busy; clean %llu inval %llu slotcopy %llu flush %llu us/MiB; take %llu us; qd %llu.%llu max %u busy %llu%%\n",
         second, cmdZc.count, cmdSlot.count, cmdDirect.count, cmdBytes >> 10, cmdAvg, perfAvg (dev), perfMicros (dev.maxTicks),
         busyUs ? dev.bytes / busyUs : 0, perfPerMiB (clean), perfPerMiB (inval), perfPerMiB (slotCopy), perfPerMiB (flush),
         perfAvg (take), cqx10 / 10, cqx10 % 10, cq.max, cq.busy * 100 / windowTicks);
  IOLog ("NativeUfs: perf %u s: cs native4k: %lu 16K blocks (%lu MiB) pre-hashed, %lu signatures ready, %lu 4K page checks, %lu bad hashes\n",
         second, cs[0], cs[0] >> 6, cs[1], cs[2], cs[3]);
}

// native-ufs-perf=1, once after the bring-up (no command is in flight then): the link as the boot firmware left it (UniPro PA
// attributes through DME_GET), the slots and the DMA reach.
static void perfLinkLine (void)
{
  static const uint16_t kAttr[] = { 0x1568, 0x1560, 0x1561, 0x1583, 0x1580, 0x1581, 0x1571, 0x156a, 0x1569, 0x1584 };
  uint32_t v[sizeof (kAttr) / sizeof (kAttr[0])];
  for (unsigned i = 0; i < sizeof (kAttr) / sizeof (kAttr[0]); ++i)
    if (!native_ufs_dme_get (kAttr[i], 0, &v[i])) v[i] = 0xffffffffU;
  IOLog ("NativeUfs: perf link: tx gear %u lanes %u of %u, rx gear %u lanes %u of %u, pwrmode %02x (rx<<4|tx: 1 fast, 2 slow, 4 fastauto,"
         " 5 slowauto), hs series %u (1 A, 2 B), termination tx %u rx %u; ahit %08x; slots %u, list mode %u, zero copy %d, dma limit %llx\n",
         v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], read32 (gHost.hc, 0x18), native_ufs_slots, native_ufs_list_mode,
         gZeroCopy ? 1 : 0, static_cast<unsigned long long> (gDmaLimit));
}

static void ioLogThread (void *argument, wait_result_t)
{
  unsigned seconds = static_cast<unsigned> (reinterpret_cast<uintptr_t> (argument));
  uint64_t lastReads = native_ufs_block_reads, lastBytes = native_ufs_bytes_read, totalBytes = 0;
  uint64_t lastTick = mach_absolute_time ();
  for (unsigned s = 1; s <= seconds; s++) {
    IOSleep (1000);
    uint64_t reads = native_ufs_block_reads, bytes = native_ufs_bytes_read;
    uint64_t dr = reads - lastReads, db = bytes - lastBytes;
    totalBytes += db;
    if (dr) IOLog ("NativeUfs: iolog %u s: %llu reads, %llu KiB (%llu MiB so far)\n", s, dr, db >> 10, totalBytes >> 20);
    const uint64_t tick = mach_absolute_time ();
    perfLines (s, tick - lastTick, dr != 0);   // a second without reads: its sums are taken and dropped
    lastTick = tick;
    lastReads = reads;
    lastBytes = bytes;
  }
  IOLog ("NativeUfs: iolog ends after %u s: %llu MiB read in it\n", seconds, totalBytes >> 20);
}

// ---- System sleep: the power tree (UniXNU-piano, native-ufs-suspend=1; RootPower.h has the sequence) ----------------------------
// native-ufs-suspend=1 joins NativeUfs to the power tree once the root windows are prepared (startRoot), so IOPMrootDomain takes it
// to off before a system sleep and back on after; the Data disk (NativeRamBlock) joins as its power child, so it is held and synced
// before the link goes down and released after the link is back. 0 (the default): not in the power tree at all, as before.
static uint32_t gPowerArg = 0;
// native-ufs-gdsc-sleep=1 (default 0): after gating the 9 GCC UFS branch clocks in Hibern8, also gate tcsr_ufs_clkref_en
// and collapse gcc_ufs_mem_phy_gdsc / gcc_ufs_phy_gdsc (with RETAIN_FF_ENABLE preserved) so VDD_CX can collapse.
static uint32_t gGdscSleepArg = 0;
// native-ufs-suspend-cancel=1 (2026-11-12, default 0; docs/power.md §3.7): a suspend NativeUfs had to abort for a state the system
// must not sleep in (RootPower.h ufsCancelWanted: the Data store not synced, I/O in flight, the cache not synced, a link that cannot
// enter Hibern8) asks the kernel to cancel the whole sleep (pianopower::cancelSystemSleep; honoured by k27 0064 with
// piano-sleep-cancel=1, else refused and the sleep goes on with UFS up, as before).
static uint32_t gCancelArg = 0;
static uint32_t gCancels = 0, gCancelRefusals = 0;
// native-ufs-suspend-abort-test=N (a test's switch, default 0): suspend N is aborted as "I/O in flight" before anything is held or
// touched (no hold, no drain, no sync, no UIC command), so an unattended run proves the cancel path with the link never in Hibern8.
static uint32_t gAbortTest = 0;
static volatile int gPowerJoin = 0;   // 0 root start still running, 1 joined, -1 not taking part
static NativeUfs *gPowerOwner = nullptr;
// UEFI's UFS clocks and power domains, read only, for the log: NativeUfs holds none of them and never writes GCC (GccUfs.h).
static OSSharedPtr<IOMemoryMap> gPowerGccMap, gPowerPhyGdscMap, gPowerTcsrMap;
static uintptr_t gPowerGcc = 0, gPowerPhyGdsc = 0, gPowerTcsr = 0;
static ufs_sleep_clocks::State gPowerClockState;

#if defined(NATIVE_UFS_SM8750) && NATIVE_UFS_SM8750
namespace {
static void ufsMmioWrite (uintptr_t base, uint32_t off, uint32_t v)
{
  __asm__ volatile ("dsb sy" ::: "memory");
  write32 (base, off, v);
  __asm__ volatile ("dsb sy" ::: "memory");
}
static ufs_sleep_clocks::Io hostPowerClockIo (void)
{
  return {
    nullptr, gPowerGcc != 0, gPowerPhyGdsc != 0, gPowerTcsr != 0,
    [] (void *, uint32_t off) { return read32 (gPowerGcc, off); },
    [] (void *, uint32_t off, uint32_t v) { ufsMmioWrite (gPowerGcc, off, v); },
    [] (void *, uint32_t off) { return read32 (gPowerPhyGdsc, off); },
    [] (void *, uint32_t off, uint32_t v) { ufsMmioWrite (gPowerPhyGdsc, off, v); },
    [] (void *) { return read32 (gPowerTcsr, TCSR_UFS_CLKREF_OFF); },
    [] (void *, uint32_t v) { ufsMmioWrite (gPowerTcsr, TCSR_UFS_CLKREF_OFF, v); },
    [] (void *, uint32_t us) { IODelay (us); },
  };
}
static bool hostPowerGateClocks (const char **why, uint32_t *gatedCount)
{
  const bool ok = ufs_sleep_clocks::gate (hostPowerClockIo (), gPowerClockState, gGdscSleepArg == 1, why);
  *gatedCount = ok ? ufs_sleep_clocks::gatedCount (gPowerClockState) : 0;
  if (!ok) IOLog ("NativeUfs: clock gate failed on %s (reg=%08x): %s\n", gPowerClockState.failedName, gPowerClockState.failedReg, why && *why ? *why : "error");
  return ok;
}
static bool hostPowerRestoreClocks (const char **why)
{
  const bool ok = ufs_sleep_clocks::ungate (hostPowerClockIo (), gPowerClockState, why);
  if (!ok) IOLog ("NativeUfs: clock restore failed on %s (reg=%08x): %s\n", gPowerClockState.failedName, gPowerClockState.failedReg, why && *why ? *why : "error");
  return ok;
}
static bool hostPowerClocksUp (void)
{
  return !gPowerClockState.active && !gPowerClockState.gatedMask && !gPowerClockState.memPhyCollapsed && !gPowerClockState.phyGdscCollapsed;
}
}
#endif

static void powerClockLine (const char *when)
{
  if (!gPowerGcc) return;
  const auto r = [] (unsigned offset) { return read32 (gPowerGcc, offset - 0x77000); };
  IOLog ("NativeUfs: %s: UFS clocks/GDSCs (gated %u, gdsc-sleep=%u): GDSC %08x/%08x, PHY GDSC %08x/%08x, AXI %08x, "
         "AHB %08x, UniPro %08x, ICE %08x, TX symbol 0 %08x, RX symbol 0/1 %08x/%08x, PHY aux %08x, aggre AXI %08x\n", when,
         ufs_sleep_clocks::gatedCount (gPowerClockState), gGdscSleepArg == 1 ? 1u : 0u,
         r (GCC_UFS_PHY_GDSCR), r (GCC_UFS_PHY_GDSCR + 4),
         gPowerPhyGdsc ? read32 (gPowerPhyGdsc, 0) : 0, gPowerPhyGdsc ? read32 (gPowerPhyGdsc, 4) : 0,
         r (GCC_UFS_PHY_AXI_ENABLE), r (GCC_UFS_PHY_AHB_ENABLE),
         r (GCC_UFS_PHY_UNIPRO_CORE_ENABLE), r (GCC_UFS_PHY_ICE_CORE_ENABLE), r (GCC_UFS_PHY_TX_SYMBOL0_ENABLE),
         r (GCC_UFS_PHY_RX_SYMBOL0_ENABLE), r (GCC_UFS_PHY_RX_SYMBOL1_ENABLE), r (GCC_UFS_PHY_PHY_AUX_ENABLE),
         r (GCC_AGGRE_UFS_PHY_AXI_ENABLE));
}

void NativeUfs::joinPower (void)
{
#if defined(NATIVE_UFS_SM8750) && NATIVE_UFS_SM8750
  gPowerGcc = mapPhys (GCC_BASE + 0x77000, 0x1000, gPowerGccMap);
  gPowerPhyGdsc = mapPhys (GCC_BASE + GCC_UFS_MEM_PHY_GDSCR, 0x1000, gPowerPhyGdscMap);
  if (gGdscSleepArg == 1) gPowerTcsr = mapPhys (TCSR_UFS_CLKREF_PAGE, 0x1000, gPowerTcsrMap);
  const IOReturn r = pianopower::join (this);
  if (r != kIOReturnSuccess) {
    IOLog ("NativeUfs: power: native-ufs-suspend=1 but registerPowerDriver failed (%#x): no part in a system sleep\n", r);
    PMstop ();
    gPowerJoin = -1;
    return;
  }
  fPowerJoined = true;
  gPowerOwner = this;
  __atomic_store_n (&gPowerJoin, 1, __ATOMIC_RELEASE);   // after gPowerOwner: native_ufs_power_parent reads them in that order
  IOLog ("NativeUfs: power: native-ufs-suspend=1: in the power tree; a system sleep holds and drains the queue, syncs the cache, "
         "turns auto-hibernate off and puts the link into Hibern8; any failure first undoes it and %s\n",
         gCancelArg ? "the kernel is asked to cancel the sleep (native-ufs-suspend-cancel=1)" : "the sleep goes on with UFS up");
  powerClockLine ("power");
#else
  IOLog ("NativeUfs: power: native-ufs-suspend=1 needs the SM8750 link handling; no part in a system sleep\n");
  gPowerJoin = -1;
#endif
}

IOReturn NativeUfs::setPowerState (unsigned long state, IOService *)
{
#if defined(NATIVE_UFS_SM8750) && NATIVE_UFS_SM8750
  if (!fPowerJoined) return kIOPMAckImplied;
  if (state != pianopower::kOff) {
    fPowerSeenOn = true;   // IOKit's initial change is to on (the root domain supplies it): nothing to undo then
    hostResume ();
  } else if (!fPowerSeenOn) {
    IOLog ("NativeUfs: power: an off before the first on (not a system sleep): ignored\n");
  } else if (gAbortTest && gPower.state == UfsPower::On && gPower.suspends + 1 == gAbortTest) {
    ++gPower.suspends;
    ++gPower.aborts;
    gPower.abortKind = UfsAbort::InFlight;
    gPower.lastStep = "test";
    gPower.lastWhy = "native-ufs-suspend-abort-test";
    IOLog ("NativeUfs: power: suspend %u ABORTED by native-ufs-suspend-abort-test=%u (as I/O in flight; nothing held or touched)\n",
           gPower.suspends, gAbortTest);
    cancelSleep ();
  } else if (hostSuspend ()) {
    powerClockLine ("suspended");
  } else if (gPower.state != UfsPower::Failed && ufsCancelWanted (gPower.abortKind)) {
    cancelSleep ();
  }
#else
  (void) state;
#endif
  return kIOPMAckImplied;
}

#if defined(NATIVE_UFS_SM8750) && NATIVE_UFS_SM8750
// The abort just made is one a sleep must not happen in (ufsCancelWanted): native-ufs-suspend-cancel=1 asks the kernel to cancel it.
void NativeUfs::cancelSleep (void)
{
  if (!gCancelArg) {
    IOLog ("NativeUfs: power: suspend %u aborted (%s): a sleep that should not happen; native-ufs-suspend-cancel=1 would ask the "
           "kernel to cancel it\n", gPower.suspends, ufsAbortName (gPower.abortKind));
  } else {
    char why[96];
    snprintf (why, sizeof (why), "%s (%s: %s)", ufsAbortName (gPower.abortKind), gPower.lastStep, gPower.lastWhy);
    const IOReturn r = pianopower::cancelSystemSleep ("NativeUfs", why);
    if (r == kIOReturnSuccess) ++gCancels;
    else ++gCancelRefusals;
    IOLog ("NativeUfs: power: suspend %u aborted (%s): asked the kernel to cancel this sleep (native-ufs-suspend-cancel=1): %s "
           "(%u cancelled, %u refused)\n", gPower.suspends, why,
           r == kIOReturnSuccess ? "cancelled, nothing is suspended" : r == kIOReturnUnsupported ?
           "refused (piano-sleep-cancel=0, no piano-sleep, or a kernel before k27 0064): the sleep goes on with UFS up" :
           r == kIOReturnNotReady ? "no system sleep in progress" : "too late", gCancels, gCancelRefusals);
  }
}
#endif

// For NativeRamBlock: the power parent of the Data disk (waits up to 10 s for the root start to decide); nullptr when
// native-ufs-suspend is off or the join failed: the Data disk then takes no part either.
extern "C" IOService *native_ufs_power_parent (void)
{
  for (unsigned i = 0; i < 100 && __atomic_load_n (&gPowerJoin, __ATOMIC_ACQUIRE) == 0; ++i) IOSleep (100);
  return __atomic_load_n (&gPowerJoin, __ATOMIC_ACQUIRE) == 1 ? gPowerOwner : nullptr;
}

// From a power child's off (NativeRamBlock: its store's cache sync failed): the next suspend leaves the link up and says who.
extern "C" void native_ufs_power_veto (const char *who)
{
#if defined(NATIVE_UFS_SM8750) && NATIVE_UFS_SM8750
  gPowerVeto = who ? who : "a power child";
#else
  (void) who;
#endif
}

bool NativeUfs::start (IOService *provider)
{
  unsigned rootMode = 0;
  PE_parse_boot_argn ("native-ufs-root", &rootMode, sizeof (rootMode));
  if (!PE_parse_boot_argn ("native-ufs-suspend", &gPowerArg, sizeof (gPowerArg)) || gPowerArg != 1) gPowerArg = 0;
  if (!PE_parse_boot_argn ("native-ufs-gdsc-sleep", &gGdscSleepArg, sizeof (gGdscSleepArg)) || gGdscSleepArg != 1) gGdscSleepArg = 0;
  if (!PE_parse_boot_argn ("native-ufs-suspend-cancel", &gCancelArg, sizeof (gCancelArg)) || gCancelArg != 1) gCancelArg = 0;
  if (!PE_parse_boot_argn ("native-ufs-suspend-abort-test", &gAbortTest, sizeof (gAbortTest))) gAbortTest = 0;
  if (!gPowerArg) gPowerJoin = -1;
  IOLog ("NativeUfs: start on %s root=%u root-part=%s\n", provider ? provider->getName () : "?", rootMode, kRootName);
  // Default: match for observability only, never touch the controller. Hardware work runs once,
  // from the root-device personality; the ufshc nub match stays observation-only.
  if (!rootMode || !OSDynamicCast (IOPlatformExpertDevice, provider)) {
    return false;
  }
  if (!gScratch) {
    gScratch = static_cast<uint8_t *> (IOMallocAligned (kDataMax, 4096));
    if (!gScratch) {
      gPowerJoin = -1;
      return false;
    }
    bzero (gScratch, kDataMax);
  }
  // Select the worker count independently of the optional performance tuning.
  {
    uint32_t fast = 0, perf = 0, workers = 4, bounceKiB = 0, maxioKiB = 0, nap = 0, napSpin = 30, direct = 0;
    PE_parse_boot_argn ("native-ufs-fast", &fast, sizeof (fast));
    fast = fast == 1;
    if (fast) { workers = 8; bounceKiB = 1024; maxioKiB = 1024; nap = 25; }
    PE_parse_boot_argn ("native-ufs-perf", &perf, sizeof (perf));
    PE_parse_boot_argn ("native-ufs-async", &workers, sizeof (workers));
    PE_parse_boot_argn ("native-ufs-bounce", &bounceKiB, sizeof (bounceKiB));
    PE_parse_boot_argn ("native-ufs-maxio", &maxioKiB, sizeof (maxioKiB));
    PE_parse_boot_argn ("native-ufs-nap", &nap, sizeof (nap));
    PE_parse_boot_argn ("native-ufs-nap-spin", &napSpin, sizeof (napSpin));
    PE_parse_boot_argn ("native-ufs-direct", &direct, sizeof (direct));
#if !(defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK)
    gDirect = direct == 1;
#endif
    gPerf = perf == 1;
    if (gPerf && !(gPerfLock = IOSimpleLockAlloc ())) gPerf = false;
    if (gPerf) {
      unsigned long before[4];
      perfCsTake (before);   // the code-signing counters from here on
      IOLog ("NativeUfs: perf: cs native4k before the root: %lu 16K blocks pre-hashed, %lu signatures ready\n", before[0], before[1]);
    }
    if (!workers) workers = 4;
    if (workers > kSlots) workers = kSlots;
    gBounceBytes = bounceKiB > kDataMax / 1024 ? (bounceKiB >= kXferMax / 1024 ? kXferMax : (bounceKiB * 1024) & ~(kDataMax - 1)) : kDataMax;
    gMaxIoBytes = maxioKiB >= 64 && maxioKiB <= 16384 ? maxioKiB * 1024 : 0;
    gNapSpinUs = napSpin <= 1000 ? napSpin : 1000;
    nanoseconds_to_absolutetime (uint64_t (gNapSpinUs) * 1000, &gNapSpinTicks);
    gReadWorkers = reads.start(workers, "NativeUfs.read");
    if (!gReadWorkers) return false;
    for (unsigned i = 0; i < gReadWorkers; ++i)
      __atomic_store_n (&gReadThread[i], reads.threadAt(i), __ATOMIC_RELAXED);
    __atomic_store_n (&gReadThreads, gReadWorkers, __ATOMIC_RELEASE);
    gNapUs = gReadWorkers && nap >= 1 && nap <= 1000 ? nap : 0;
    if (fast || gPerf || workers || gBounceBytes != kDataMax || gMaxIoBytes || gNapUs || gDirect)
      IOLog ("NativeUfs: read path: fast %u, async %u of %u workers, bounce %u KiB, maxio %u KiB, nap %u us after %u us, direct %u, "
             "perf %u\n", fast, gReadWorkers, workers, gBounceBytes >> 10, gMaxIoBytes >> 10, gNapUs, gNapSpinUs, gDirect ? 1 : 0,
             gPerf ? 1 : 0);
  }
  unsigned iolog = 0;
  if ((PE_parse_boot_argn ("native-ufs-iolog", &iolog, sizeof (iolog)) && iolog) || (gPerf && (iolog = 120))) {
    if (iolog > 600) iolog = 600;
    thread_t thread = nullptr;
    if (kernel_thread_start (ioLogThread, reinterpret_cast<void *> (static_cast<uintptr_t> (iolog)), &thread) == KERN_SUCCESS) {
      thread_deallocate (thread);
    }
  }
  unsigned diagnostic = 0;
  PE_parse_boot_argn ("native-ufs-diagnostics", &diagnostic, sizeof (diagnostic));
  gRootDiagnosticEnabled = diagnostic == 1;
  const bool started = startRoot (provider);
  if (gPowerJoin == 0) gPowerJoin = -1;
  if (!started) { reads.stop(); __atomic_store_n (&gReadThreads, 0, __ATOMIC_RELEASE); }
  return started;
}

// Boot the root image's windows as block devices. Soft-fails (logs, publishes nothing).
bool NativeUfs::startRoot (IOService *provider)
{
  const char *why = "";
  native_ufs_root_step = 1;
  if (!hostBringUp (&why)) {
    rootDiagnosticFailure (why);
    IOLog ("NativeUfs: root bring-up failed: %s\n", why);
    return false;
  }
  native_ufs_root_step = 2;
  if (gPerf) perfLinkLine ();
  RootLayout *layout = static_cast<RootLayout *> (IOMalloc (sizeof (RootLayout)));
  if (!layout || !findRootLayout (layout, &why)) {
    rootDiagnosticFailure (layout ? why : "root layout allocation failed");
    IOLog ("NativeUfs: root layout failed: %s\n", why);
    if (layout) IOFree (layout, sizeof (RootLayout));
    return false;
  }
  native_ufs_root_step = 3;
  if (layout->manifestStatus != 0) {
    rootDiagnosticFailure ("root manifest rejected");
    IOLog ("NativeUfs: no valid root manifest in macos_root (status %u, magic %08x %08x)\n",
           layout->manifestStatus, layout->magic0, layout->magic1);
    IOFree (layout, sizeof (RootLayout));
    return false;
  }
  gAllowedData = layout->data;
  gStoreGeometry = { layout->gptEntriesLba,
                     layout->gptHeaderCrc, layout->gptEntriesCrc, layout->gptEntryCount };
  __atomic_store_n (&gLayoutReady, true, __ATOMIC_RELEASE);
  gRootObjects = layout->objects;
  for (unsigned i = 0; i < layout->objects; ++i) gRootObject[i] = layout->object[i];
  gRootObjectBase = layout->rootFirst * 4096ULL;
  const char *names[4] = {};
  for (unsigned i = 0; i < layout->windows; ++i) names[i] = layout->window[i].name;
  if (!ufsBuildRootPlan (names, layout->windows, gPublicationPlan)) {
    rootDiagnosticFailure ("root windows require distinct OS and SystemOS");
    IOFree (layout, sizeof (RootLayout));
    return false;
  }
  if (!IOService::start (provider)) {
    rootDiagnosticFailure ("root IOService start failed");
    IOFree (layout, sizeof (RootLayout));
    return false;
  }
  // Prepare all windows or publish none. Diagnostics never decide policy.
  gPending = 0;
  gPendingProvider = this;
  struct Operations {
    NativeUfs *owner;
    RootLayout *layout;
    bool prepare (unsigned index) {
      rootStage ("root window allocation/configuration");
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Prepare);
      gRootDiagnostic.publicationWindow = index;
      gRootDiagnostic.windowBytes = layout->window[index].size;
      NativeUfsBlock *device = OSTypeAlloc (NativeUfsBlock);
      gPendingDevice[index] = device;
      gPendingAttached[index] = false;
      gPendingUuid[index][0] = 0;
      uint64_t absolute = layout->rootFirst * 4096ULL + layout->window[index].offset;
      if (!device || !device->init (static_cast<OSDictionary *> (nullptr)) ||
          !device->configure (layout->window[index].name, absolute, layout->window[index].size)) return false;
      rootStage ("root window attachment");
      if (!device->attach (owner)) return false;
      gPendingAttached[index] = true;
      ++gPending;
      gRootDiagnostic.prepared = gPending;
      return true;
    }
    bool validate () {
      rootStage ("signed window identities");
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Identity);
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
      for (unsigned i = 0; i < gPending; ++i) {
        gRootDiagnostic.publicationWindow = i;
        if (!gPendingDevice[i]->signedVolumeUuid (gPendingUuid[i])) return false;
        for (unsigned j = 0; j < i; ++j) if (!strcmp (gPendingUuid[i], gPendingUuid[j])) return false;
      }
      return true;
#elif defined(NATIVE_UFS_UNVERIFIED_ROOT) && NATIVE_UFS_UNVERIFIED_ROOT
      // UniXNU-piano development build: the windows are published unverified, as k27's NativeVirtioBlock disks are in the VM.
      // No identity: wait() takes the window's own matching as its readiness. Owner-signed policies replace this before release.
      IOLog ("NativeUfs: UNVERIFIED development root: %u windows published without owner policies\n", gPending);
      return true;
#else
      return false; // Root publication requires owner verification in every build.
#endif
    }
    bool schedule () {
      rootStage ("root publisher thread");
      gRootDiagnostic.publicationPhase = static_cast<unsigned> (UfsRootPhase::Schedule);
      gRootDiagnostic.publicationWindow = 0xffffffff;
      thread_t thread = nullptr;
      owner->retain ();
      if (kernel_thread_start (publishThread, nullptr, &thread) != KERN_SUCCESS) {
        owner->release ();
        return false;
      }
      thread_deallocate (thread);
      return true;
    }
    void discard (unsigned index) { discardPendingWindow (index); }
  } operations = { this, layout };
  UfsRootPublicationResult result = ufsPrepareRootWindows (operations, layout->windows);
  IOFree (layout, sizeof (RootLayout));
  if (result.phase != UfsRootPhase::Complete) {
    gPending = 0;
    gRootDiagnostic.result = result.phase == UfsRootPhase::Identity ? kIOReturnNotPrivileged :
      result.phase == UfsRootPhase::Schedule ? kIOReturnNoResources : kIOReturnError;
    IOLog ("NativeUfs: root preparation failed phase=%u window=%u; nothing published\n",
           static_cast<unsigned> (result.phase), result.index);
    IOService::stop (provider);
    rootDiagnosticFailure (result.phase == UfsRootPhase::Schedule ? "root publisher thread creation failed" :
                          result.phase == UfsRootPhase::Identity ? "signed window identities rejected" :
                          "root window preparation failed");
    return false;
  }
  if (gPowerArg) joinPower ();   // UniXNU-piano: native-ufs-suspend=1, once the windows are prepared
  return true;
}

void NativeUfs::stop (IOService *provider)
{
  if (fPowerJoined) {
    PMstop ();
    fPowerJoined = false;
  }
  reads.stop();
  __atomic_store_n (&gReadThreads, 0, __ATOMIC_RELEASE);
  IOService::stop (provider);
}

void NativeUfs::free ()
{
  reads.destroy();
  IOService::free ();
}
