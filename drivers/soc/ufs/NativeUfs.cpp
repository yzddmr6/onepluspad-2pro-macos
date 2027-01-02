// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro @ 2438556c77c90c22c7b76e57eb8b40c44b35f1af, package/NativeUfs/NativeUfs.cpp
// leozhang, 2026-11-18: video: dispose output surface references without stopping the task client
// SM8750 UFS: the store of the system disk on the macos partition. Hardware access is enabled by native-ufs-root=1.
#include <IOKit/IOService.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/crypto/sha2.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>
/* Newer XNU keeps the kernel memory and map protection interfaces in these headers. */
#if __has_include(<vm/vm_kern_xnu.h>)
#include <vm/vm_kern_xnu.h>
#endif
#include <mach/mach_vm.h>
#include <sys/param.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSIterator.h>
#include <IOKit/IOBSD.h>
#include <sys/sysctl.h>
#include <sys/errno.h>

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
#include <LogLine.h>
#include <Sm8750Bandwidth.h>
#include <Sm8750CpuQos.h>
#include <Sm8750PowerContract.h>   // UniXNU-piano: native-ufs-suspend=1 (RootPower.h)
#include "Erhai.h"
#include "../../../boot/guard/boot_guard.h"
#include "UfsSleepClocks.h"
#include "RootUnmap.h"
#include "TransferPoll.h"
#include "UfsAsyncQueue.h"
#include "UfsReset.h"
#include "SmmuTakeover.h"
#include <Sm8750SmmuLock.h>

extern "C" {
int sm8750_cpuidle_latency_hold (uint32_t max_exit_us);
void sm8750_cpuidle_latency_release (int handle);
void sm8750_cpu_storage_boost (bool busy);
void sm8750_cpu_storage_submit (void);
}

static const char *gRootStage = "not started";
static uint32_t gSense;   // the last failed command's sense key, ASC and ASCQ, for the log
// Every bring-up stage also goes to the console, so a stall shows where it is.
static inline void rootStage (const char *stage)
{
  gRootStage = stage;
  IOLog ("NativeUfs: stage %s\n", stage);
}

static void rootFailure (const char *reason);

extern "C" {
// The last soft-failure reason of the root start (a static string), for the boot page.
const char *volatile native_ufs_root_failure = nullptr;
}

namespace {
#include "RootTransportLayout.h"
}
class NativeUfs : public IOService {
  OSDeclareDefaultStructors (NativeUfs)
  bool startRoot (IOService *provider);
  bool fPowerJoined = false;   // UniXNU-piano: in the power tree (native-ufs-suspend=1, RootPower.h)
  bool fPowerSeenOn = false;   // the first setPowerState(on) came (an off before it is no system sleep)
  void joinPower (void);
public:
  IOService *probe (IOService *provider, SInt32 *score) override;
  bool start (IOService *provider) override;
  void stop (IOService *provider) override;
  IOReturn setPowerState (unsigned long state, IOService *device) override;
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
  if (OSDynamicCast (IOPlatformExpertDevice, provider)) {
    // Second personality (KernelConfigTables: IOMatchCategory NativeUfsRoot): attaches to the
    // root device, which starts before the platform expert publishes IOResources, so the
    // hardware probes run before the original AMFI (whose start panics without a PMGR).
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
  // the 512 level-1 blocks. Block: AttrIndx 0 (write-back), AP=01, inner shareable, AF, nG.
  constexpr uint64_t block = 0xf41;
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
    if (plan.error) {
      gRootStage = "SMMU planning";
      rootFailure (plan.error);
      panic ("NATIVE_UFS smmu: %s slot=%u smr=%x s2cr=%x idr0=%x idr1=%x idr2=%x", plan.error, plan.slot, plan.smr, plan.s2cr,
             read32 (smmu, 0x20), read32 (smmu, 0x24), read32 (smmu, 0x28));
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
    if (!failure) failure = prepareUfsCoherentCbar (plan, readGr, writeGr);
    cbar = readGr (0x1000 + 4 * bank);
    sctlr = read32 (cb, 0);
    if (failure) {
      gRootStage = "SMMU readback";
      rootFailure (failure);
      panic ("NATIVE_UFS smmu: %s idx=%u bank=%u cbar=%x cba2r=%x", failure, index, bank,
             cbar, readGr (0x1800 + 4 * bank));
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
    const uint32_t ttbr0Lo = static_cast<uint32_t> (tablePhys);
    const uint32_t ttbr0Hi = ufsSmmuTtbr0Hi (tablePhys, bank);
    const uint32_t ttbr1Hi = ufsSmmuTtbr1Hi (bank);
    put (0x20, ttbr0Lo);                                  // TTBR0, 8-bit ASID = bank (TCR2.AS=0)
    put (0x24, ttbr0Hi);
    put (0x28, 0);
    put (0x2c, ttbr1Hi);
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
    if (sctlr != 0x67 || read32 (cb, 0x30) != tcr || read32 (cb, 0x20) != ttbr0Lo ||
        read32 (cb, 0x24) != ttbr0Hi || read32 (cb, 0x2c) != ttbr1Hi) {
      panic ("NATIVE_UFS smmu: identity context readback sctlr=%x tcr=%x ttbr0=%x/%x ttbr1hi=%x",
             sctlr, read32 (cb, 0x30), read32 (cb, 0x20), read32 (cb, 0x24), read32 (cb, 0x2c));
    }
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
  }
  IOLog ("NativeUfs: stage-1 active SID=%x slot=%u bank=%u asid=%u sctlr=%x\n", stream, index, bank, ufsSmmuAsid (bank), sctlr);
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
  bool down = false;
  uintptr_t smmu = 0, cb = 0;
};
UfsHost gHost = { OSSharedPtr<IOMemoryMap> (), OSSharedPtr<IOMemoryMap> (), 0, nullptr, nullptr, 0, 0, nullptr, false };
// SM8750 ufs_mem_hc@1d84000 declares dma-coherent in sm8750.dtsi and its SMMU stage-1
// identity map uses Normal WB-RWA ISH, so hardware maintains DMA cache coherency.
// Match Linux arm64 dma_wmb() / dma_rmb() (arch/arm64/include/asm/barrier.h):
// outer-shareable barriers order CPU stores before ringing the doorbell and CPU loads
// after observing completion without per-I/O cache maintenance.
static inline void ufsDmaWmb (void)
{
#if defined(__aarch64__)
  __asm__ volatile ("dmb oshst" ::: "memory");
#else
  __atomic_thread_fence (__ATOMIC_RELEASE);
#endif
}

static inline void ufsDmaRmb (void)
{
#if defined(__aarch64__)
  __asm__ volatile ("dmb oshld" ::: "memory");
#else
  __atomic_thread_fence (__ATOMIC_ACQUIRE);
#endif
}

static void hostWrite (unsigned offset, uint32_t value)
{
  __asm__ volatile ("dsb sy" ::: "memory");
  write32 (gHost.hc, offset, value);
  __asm__ volatile ("dsb sy" ::: "memory");
}

static void hostManualHibern8Notify (bool on);
#include "RootQueue.h"

// Completion interrupt, async engine, and CPU QoS hooks of RootCommands.h / RootPower.h; defined after them.
struct UfsSlot;
struct UfsPrd;
static uint64_t gDmaLimit = 0;
static bool hostInterruptMode (void);
static bool hostAsyncSubmit (const UfsSlot &slot, uint64_t deadline, UfsAsyncCallback cb, void *ctx);
static bool hostAsyncSubmitDirect (const UfsSlot &slot, uint64_t deadline);
static void hostAsyncWaitDirect (unsigned slotIndex, int *status, uint32_t *ocs, bool *live);
static void hostAsyncDisarmTimeout (void);
static bool hostAsyncDown (void);
static uint32_t hostOutstandingMask (void);
static uint64_t hostDmaAddress (const void *va);
static void hostCpuQosBegin (void);
static void hostCpuQosEnd (void);
static void hostCpuQosQuiesce (void);
static void hostCpuQosResume (void);
static void hostAccountStoreOp (bool write, uint64_t t0);
static uint32_t hostFatalStatusMask (void);
static void hostAutoHibern8Notify (bool on);
// The error handler (after RootPower.h).
static bool hostAsyncRecovering (void);
static bool hostRecoverOwner (void);
static bool hostRecoverFault (const char *reason);
static bool hostRecoverRun (const char *reason);
static void hostRequeueLater (unsigned slotIndex);
static uint64_t hostMicros (uint64_t ticks)
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds (ticks, &ns);
  return ns / 1000;
}
#include "RootCommands.h"

// The power contract's UFS side (RootPower.h: native-ufs-suspend=1, runtime Auto-Hibern8) and its port.
static void hostPowerLog (const char *format, ...) __attribute__((format(printf, 1, 2)));
static void hostPowerLog (const char *format, ...)
{
  va_list ap;
  va_start (ap, format);
  erhai_log::vlogf ("NativeUfs: ", format, ap);
  va_end (ap);
}
// The root disk cannot come back: say so on the console first (the mailbox keeps it), then a panic rather than a system that hangs on
// its next file access.
static void hostPowerPanic (const char *text)
{
  erhai_log::logLine ("NativeUfs: ", text);
  IOSleep (200);
  panic ("NativeUfs: %s", text);
}
static void hostPowerGateClocks (void);
static bool hostPowerRestoreClocks (const char **why);
static bool hostPowerClocksUp (void);
#include "RootPower.h"

// ---- Completion interrupt and async queue --------------------------------------------------------------------------
// The controller's interrupt (GIC SPI 265, level high) with UTRCS and fatal error bits enabled (Linux ufshcd_intr /
// ufshcd_transfer_req_compl). Completions are reaped in primary IRQ context and callbacks delivered on threads of their own;
// a fatal status or a missed deadline runs the error handler (hostRecoverRun) on a thread_call.
extern "C" IOReturn armcpu_spi_attach (uint32_t, bool, void (*) (void *), void *, uint32_t *, uint64_t *);
extern "C" IOReturn armcpu_spi_set_enabled (uint32_t, bool);
constexpr uint32_t kUfsIrq = kUfsSpi + 32;
static bool gIrqMode = false;

static IOSimpleLock *gIrqLock = nullptr;
static IOInterruptState gIrqSavedState = false;
// The delivery is the interrupt's second half, so its threads have a preemption thread's fixed priority: 93, BASEPRI_PREEMPT_HIGH.
// The thread_call group of that priority runs one call at a time (thread_call.c), the parallel one waits its turn at 81.
static constexpr unsigned kDeliveryThreads = 4;
static constexpr integer_t kDeliveryImportance = 93 - 81;   // over the kernel task's BASEPRI_KERNEL
static unsigned gDeliveryThreads = 0;
static char gDelivery;                                      // what they wait on
static thread_call_t gTimeoutCall = nullptr;
static IOLock *gTimeoutLock = nullptr;
static thread_call_t gRecoverCall = nullptr;
static thread_call_t gRequeueCalls[kSlots] = {};   // a BUSY command's queue delay, per slot

// Per-slot direct primary-IRQ waiter state (zero thread_call hop for synchronous callers).
struct UfsDirectWait {
  volatile uint32_t done;
  int status;
  uint32_t ocs;
  bool live;
};
static UfsDirectWait gDirectWait[kSlots];

static Sm8750CpuQos gCpuQos;
static Sm8750UfsBwGate gUfsBwGate;
static IOSimpleLock *gCpuQosLock = nullptr;
static thread_call_t gCpuQosCall = nullptr;

// Each DRAM channel's, for HS-G5 rate B on two lanes: Linux ufs-qcom.c ufs_qcom_bw_table, mem_bw.
static constexpr uint32_t kUfsMemoryKbps = 5836800;
// Runtime Auto-Hibern8 idle timer: 15 ms lets the HS-G5 link enter Hibern8 between scattered idle ops
// (~36 ms average interval) without interrupting sustained bursts.
static constexpr uint32_t kUfsRuntimeAhitMs = 15;

struct XnuCpuQosPort {
  uint64_t now () { return mach_absolute_time (); }
  uint64_t ticks (uint32_t us) {
    uint64_t abs = 0;
    clock_interval_to_absolutetime_interval (us, kMicrosecondScale, &abs);
    return abs;
  }
  int hold (uint32_t limitUs) {
    const int handle = sm8750_cpuidle_latency_hold (limitUs);
    if (handle >= 0) {
      sm8750UfsBwOnHoldLocked (gUfsBwGate);
      sm8750_cpu_storage_boost (true);
    }
    return handle;
  }
  void release (int handle) {
    sm8750_cpu_storage_boost (false);
    sm8750UfsBwOnReleaseLocked (gUfsBwGate, [] { sm8750_bandwidth (SM8750_BANDWIDTH_STORAGE, 0, 0); });
    sm8750_cpuidle_latency_release (handle);
  }
  bool wanted () { return hostInterruptMode (); }
  void arm (uint64_t delayTicks) {
    if (gCpuQosCall) thread_call_enter_delayed (gCpuQosCall, mach_absolute_time () + delayTicks);
  }
  void cancel () {
    if (gCpuQosCall) thread_call_cancel (gCpuQosCall);
  }
  void lock () { IOSimpleLockLock (gCpuQosLock); }
  void unlock () { IOSimpleLockUnlock (gCpuQosLock); }
};
static XnuCpuQosPort gCpuQosPort;

static void hostCpuQosTimerFn (thread_call_param_t, thread_call_param_t)
{
  if (gCpuQosLock) sm8750CpuQosTimer (gCpuQosPort, gCpuQos);
}
static void hostCpuQosBegin (void)
{
  if (!gCpuQosLock) return;
  sm8750CpuQosBegin (gCpuQosPort, gCpuQos);
  if (__atomic_load_n (&gCpuQos.handle, __ATOMIC_ACQUIRE) >= 0) {
    sm8750_cpu_storage_submit ();
    sm8750UfsBwMaybePromote (gCpuQosPort, gCpuQos, gUfsBwGate, [] {
      sm8750_bandwidth (SM8750_BANDWIDTH_STORAGE, 0, kUfsMemoryKbps);
    });
  }
}
static void hostCpuQosEnd (void)
{
  if (gCpuQosLock) sm8750CpuQosEnd (gCpuQosPort, gCpuQos);
}
static void hostCpuQosQuiesce (void)
{
  if (gCpuQosLock) sm8750CpuQosQuiesce (gCpuQosPort, gCpuQos);
}
static void hostCpuQosResume (void)
{
  if (gCpuQosLock) sm8750CpuQosResume (gCpuQosPort, gCpuQos);
}

struct XnuUfsMmio {
  uint32_t read32 (unsigned offset) {
    const uint32_t v = ::read32 (gHost.hc, offset);
    // Match Linux arm64 readl() / __iormb() (arch/arm64/include/asm/io.h):
    // order subsequent coherent UTRD OCS loads after Device-memory MMIO reads (UTRLDBR 0x58).
    __asm__ volatile ("dmb oshld" ::: "memory");
    return v;
  }
  void write32 (unsigned offset, uint32_t value) {
    __asm__ volatile ("dsb sy" ::: "memory");
    ::write32 (gHost.hc, offset, value);
    __asm__ volatile ("dsb sy" ::: "memory");
  }
};
static XnuUfsMmio gUfsMmio;
static UfsSdbQueue<XnuUfsMmio> gUfsQueue = { gUfsMmio };

struct XnuUfsAsyncPort {
  void lockIrq () { gIrqSavedState = IOSimpleLockLockDisableInterrupt (gIrqLock); }
  void unlockIrq () {
    const IOInterruptState s = gIrqSavedState;
    IOSimpleLockUnlockEnableInterrupt (gIrqLock, s);
  }
  uint64_t now () { return mach_absolute_time (); }
  uint32_t readOcs (unsigned slotIndex) {
    const UfsSlot &slot = gSlotGeom[slotIndex];
    ufsDmaRmb ();
    return *reinterpret_cast<volatile uint32_t *> (slot.utrd + 8) & 0xff;
  }
  void wakeDirect (unsigned slotIndex, int status, uint32_t ocs, bool live) {
    UfsDirectWait &w = gDirectWait[slotIndex];
    w.status = status;
    w.ocs = ocs;
    w.live = live;
    __atomic_store_n (&w.done, 1U, __ATOMIC_SEQ_CST);
    thread_wakeup_prim (reinterpret_cast<event_t> (&w), TRUE, THREAD_AWAKENED);
  }
  void scheduleDelivery (unsigned count) {
    if (count >= kDeliveryThreads) thread_wakeup (reinterpret_cast<event_t> (&gDelivery));
    else while (count--) thread_wakeup_one (reinterpret_cast<event_t> (&gDelivery));
  }
  void prepareDeliveryWait () { assert_wait (reinterpret_cast<event_t> (&gDelivery), THREAD_UNINT); }
  void deliveryWait () { thread_block (THREAD_CONTINUE_NULL); }
  void armTimeout (uint64_t deadline) {
    if (gTimeoutCall) thread_call_enter_delayed (gTimeoutCall, deadline);
  }
  void cancelTimeout () {
    if (gTimeoutCall) thread_call_cancel (gTimeoutCall);
  }
  void lockTimeout () { IOLockLock (gTimeoutLock); }
  void unlockTimeout () { IOLockUnlock (gTimeoutLock); }
  void scheduleRecovery () { if (gRecoverCall) thread_call_enter (gRecoverCall); }
  void prepareRequeue (unsigned slotIndex) { hostPrepareRequeue (slotIndex); }
};
static XnuUfsAsyncPort gUfsAsyncPort;
static UfsAsyncEngine<UfsSdbQueue<XnuUfsMmio>, XnuUfsAsyncPort> gAsyncEngine (gUfsQueue, gUfsAsyncPort);

static bool hostInterruptMode (void) { return gIrqMode && !hostRecoverOwner (); }
static uint32_t hostFatalStatusMask (void)
{
  return ufsFatalStatusMask (gAsyncEngine.isAutoHibern8 (), gAsyncEngine.isManualHibern8 ());
}
static void hostAutoHibern8Notify (bool on)
{
  if (gIrqLock) gAsyncEngine.setAutoHibern8 (on, gIrqMode);
  else gAsyncEngine.setAutoHibern8Unlocked (on);
}
static void hostManualHibern8Notify (bool on)
{
  if (gIrqLock) gAsyncEngine.setManualHibern8 (on, gIrqMode);
  else gAsyncEngine.setManualHibern8Unlocked (on);
}
static bool hostAsyncSubmit (const UfsSlot &slot, uint64_t deadline, UfsAsyncCallback cb, void *ctx)
{
  return gAsyncEngine.submit (slot.index, slot.entry, deadline, cb, ctx);
}
static bool hostAsyncSubmitDirect (const UfsSlot &slot, uint64_t deadline)
{
  UfsDirectWait &w = gDirectWait[slot.index];
  w.status = kUfsAsyncIoError;
  w.ocs = kUfsOcsInvalid;
  w.live = false;
  __atomic_store_n (&w.done, 0U, __ATOMIC_SEQ_CST);
  return gAsyncEngine.submitDirect (slot.index, slot.entry, deadline);
}
static void hostAsyncWaitDirect (unsigned slotIndex, int *status, uint32_t *ocs, bool *live)
{
  UfsDirectWait &w = gDirectWait[slotIndex];
  while (!__atomic_load_n (&w.done, __ATOMIC_ACQUIRE)) {
    assert_wait (reinterpret_cast<event_t> (&w), THREAD_UNINT);
    if (__atomic_load_n (&w.done, __ATOMIC_ACQUIRE)) {
      clear_wait (current_thread (), THREAD_AWAKENED);
      break;
    }
    thread_block (THREAD_CONTINUE_NULL);
  }
  *status = w.status;
  *ocs = w.ocs;
  *live = w.live;
}
static void hostAsyncDisarmTimeout (void) { if (gIrqLock && gTimeoutLock) gAsyncEngine.disarmTimeout (); }
static bool hostAsyncDown (void) { return gAsyncEngine.isDown (); }
static uint32_t hostOutstandingMask (void)
{
  return gAsyncEngine.outstandingMask () | __atomic_load_n (&gPolledOutstanding, __ATOMIC_ACQUIRE);
}

static void hostDeliveryThread (void *, wait_result_t)
{
  for (;;) {
    gAsyncEngine.drainCompletions ();
    gAsyncEngine.waitForCompletions ();
  }
}

static bool hostStartDelivery (void)
{
  while (gDeliveryThreads < kDeliveryThreads) {
    thread_t thread = nullptr;
    if (kernel_thread_start (hostDeliveryThread, nullptr, &thread) != KERN_SUCCESS) return false;
    thread_extended_policy_data_t fixed = { FALSE };
    thread_precedence_policy_data_t precedence = { kDeliveryImportance };
    thread_policy_set (thread, THREAD_EXTENDED_POLICY, reinterpret_cast<thread_policy_t> (&fixed), THREAD_EXTENDED_POLICY_COUNT);
    thread_policy_set (thread, THREAD_PRECEDENCE_POLICY, reinterpret_cast<thread_policy_t> (&precedence), THREAD_PRECEDENCE_POLICY_COUNT);
    thread_set_thread_name (thread, "NativeUfs delivery");
    thread_deallocate (thread);
    ++gDeliveryThreads;
  }
  return true;
}

static void hostTimeoutWatchdog (thread_call_param_t, thread_call_param_t)
{
  gAsyncEngine.checkTimeouts (mach_absolute_time ());
}

// ---- The error handler (Linux ufshcd_err_handler; UfsReset.h has the reset) ---------------------------------------------
static thread_t gRecoverOwner = nullptr;
static ufs_reset::Snapshot gLinkSnapshot;
static bool hostAsyncRecovering (void) { return gAsyncEngine.isRecovering (); }
static bool hostRecoverOwner (void) { return gRecoverOwner && gRecoverOwner == current_thread (); }

struct XnuResetPort {
  UfsSlot slot;
  uint32_t read32 (unsigned offset) { return ::read32 (gHost.hc, offset); }
  void write32 (unsigned offset, uint32_t value) { hostWrite (offset, value); }
  void delayUs (unsigned us) { IODelay (us); }
  void sleepMs (unsigned ms) { IOSleep (ms); }
  bool waitRegister (unsigned offset, uint32_t mask, uint32_t value, unsigned ms) { return hostWaitRegister (offset, mask, value, ms); }
  // One UIC command: UCCS with a zero result, then `follow` (UPMS for a power mode change) with HCS.UPMCRS = PWR_LOCAL. 500 ms each:
  // Linux UIC_CMD_TIMEOUT_DEFAULT.
  bool uic (uint32_t command, uint32_t arg1, uint32_t arg3, uint32_t *value, uint32_t follow, const char **why)
  {
    if (!hostWaitRegister (0x30, 8, 8, 500)) { *why = "UIC not ready"; return false; }
    hostWrite (0x20, ufs_reset::kIsUccs | follow);
    hostWrite (0x94, arg1);
    hostWrite (0x98, 0);
    hostWrite (0x9c, arg3);
    hostWrite (0x90, command);
    bool done = hostWaitRegister (0x20, ufs_reset::kIsUccs, ufs_reset::kIsUccs, 500);
    const uint32_t result = ::read32 (gHost.hc, 0x98) & 0xff;
    if (done && !result && follow && !(::read32 (gHost.hc, 0x20) & kUfsFatalStatus)) done = hostWaitRegister (0x20, follow, follow, 500);
    const uint32_t is = ::read32 (gHost.hc, 0x20);
    if (value) *value = ::read32 (gHost.hc, 0x9c);
    hostWrite (0x20, ufs_reset::kIsUccs | follow);
    if (!done) { *why = "UIC command timed out"; return false; }
    if (result) { *why = "UIC command refused"; return false; }
    if (is & kUfsFatalStatus) { *why = "fatal status during a UIC command"; return false; }
    if (follow && ((::read32 (gHost.hc, 0x30) >> 8) & 7) != 1) { *why = "power mode change not PWR_LOCAL"; return false; }
    return true;
  }
  bool startQueue (const char **why) { return hostStartQueue (why); }
  bool nop (uint32_t timeoutUs) { return hostNopOn (slot, timeoutUs) == kIOReturnSuccess; }
  bool query (uint8_t opcode, uint8_t idn, uint32_t *value) { return hostQueryOn (slot, opcode, idn, value) == kIOReturnSuccess; }
  // The bring-up's timeout for these (START STOP UNIT).
  int scsi (uint8_t lun, const uint8_t *cdb, unsigned length, uint32_t *status)
  {
    const IOReturn r = hostScsiDir (slot, lun, cdb, length, 0, 0, 500000, status);
    return r == kIOReturnSuccess ? 0 : *status != 0xffff ? 1 : -1;
  }
  void failed (unsigned attempt, const char *step, const char *why)
  {
    hostPowerLog ("recover: host reset attempt %u of %u FAILED at %s: %s (IS %08x HCS %08x HCE %08x)", attempt, ufs_reset::kHostResets,
                  step, why, ::read32 (gHost.hc, 0x20), ::read32 (gHost.hc, 0x30), ::read32 (gHost.hc, 0x34));
  }
};

// Run by the engine's thread call, by hostRecoverFault and by the wake; the first of them resets the controller, the others wait for it
// and return its result. Under gHost.lock: one UIC command at a time, and a system sleep's link steps wait for it.
static bool hostRecoverRun (const char *reason)
{
  const uint64_t t0 = mach_absolute_time ();
  IOLockLock (gHost.lock);
  if (!hostPowerClocksUp ()) {
    // The controller went to sleep first: its clocks are off, so the wake runs this (hostResume).
    IOLockUnlock (gHost.lock);
    hostPowerLog ("recover: %s: the controller sleeps; the wake resets it", reason);
    return false;
  }
  if (!gAsyncEngine.takeReset ()) {
    const bool up = !gHost.down;
    IOLockUnlock (gHost.lock);
    return up;
  }
  const uint32_t is = read32 (gHost.hc, 0x20), hcs = read32 (gHost.hc, 0x30), db = read32 (gHost.hc, 0x58);
  uint32_t uec[5];
  for (unsigned i = 0; i < 5; ++i) uec[i] = read32 (gHost.hc, 0x38 + 4 * i);   // read clears them
  gRecoverOwner = current_thread ();
  const UfsSlot slot = hostRecoverySlot ();
  // With a single slot, its held command is saved around the handler's own commands.
  alignas (64) static uint8_t saved[32 + kUcdStride];
  if (gSlotPool.count == 1) { memcpy (saved, slot.utrd, 32); memcpy (saved + 32, slot.ucd, kUcdStride); }
  XnuResetPort port { slot };
  const char *step = "", *why = "";
  bool stopped = false;
  unsigned attempts = 0;
  if (gIrqLock) gAsyncEngine.setAutoHibern8 (false, false);
  else gAsyncEngine.setAutoHibern8Unlocked (false);
  const bool ok = ufs_reset::resetAndRestore (port, gLinkSnapshot, &step, &why, &stopped, &attempts);
  bool ahitRestored = false;
  if (ok && gPower.ahitRuntime) {
    hostWrite (0x20, kUfsHibern8Status);
    hostWrite (0x18, gPower.ahitRuntime);
    ahitRestored = read32 (gHost.hc, 0x18) == gPower.ahitRuntime;
    if (!ahitRestored) hostWrite (0x18, 0);
  }
  if (gIrqLock) gAsyncEngine.setAutoHibern8 (ahitRestored, false);
  else gAsyncEngine.setAutoHibern8Unlocked (ahitRestored);
  if (gSlotPool.count == 1) {
    memcpy (slot.utrd, saved, 32);
    memcpy (slot.ucd, saved + 32, kUcdStride);
    ufsDmaWmb ();
  }
  gRecoverOwner = nullptr;
  if (!ok) {
    gHost.down = true;
    gHost.ready = false;
  }
  IOLockUnlock (gHost.lock);
  const unsigned rung = gAsyncEngine.finishRecovery (ok, stopped);
  if (ok)
    hostPowerLog ("recover: %s (IS %08x HCS %08x DB %08x UIC errors %08x/%08x/%08x/%08x/%08x): host reset in %u attempt(s), %llu us; "
                  "%u commands rung again (%llu timeouts, %llu fatal so far)", reason, is, hcs, db, uec[0], uec[1], uec[2], uec[3], uec[4],
                  attempts, (unsigned long long) hostMicros (mach_absolute_time () - t0), rung,
                  (unsigned long long) gAsyncEngine.timeouts, (unsigned long long) gAsyncEngine.fatalCount);
  else
    hostPowerLog ("recover: %s (IS %08x HCS %08x DB %08x UIC errors %08x/%08x/%08x/%08x/%08x): NOT recovered after %u host resets "
                  "(%s: %s); the controller %s; every held command failed, the transport is down", reason, is, hcs, db, uec[0],
                  uec[1], uec[2], uec[3], uec[4], attempts, step, why, stopped ? "is stopped" : "did not stop");
  return ok;
}

static void hostRecoverCall (thread_call_param_t, thread_call_param_t)
{
  hostRecoverRun ("a fatal status or a command timeout");
}

// A fault found in thread context. With a recovery already running this joins it.
static bool hostRecoverFault (const char *reason)
{
  gAsyncEngine.startRecovery ();
  return hostRecoverRun (reason);
}

static void hostRequeueCall (thread_call_param_t slot, thread_call_param_t)
{
  hostStoreAsyncRetry (&gAsyncStoreReqs[reinterpret_cast<uintptr_t> (slot)]);
}
static void hostRequeueLater (unsigned slotIndex)
{
  uint64_t deadline = 0;
  clock_interval_to_deadline (kUfsQueueDelayMs, kMillisecondScale, &deadline);
  thread_call_enter_delayed (gRequeueCalls[slotIndex], deadline);
}

static void hostInterrupt (void *)
{
  gAsyncEngine.handleInterrupt ();
}

// Zero copy (RootCommands.h): a kernel page's physical address, if the storage stream can reach it (gDmaLimit, from the SMMU's
// bypass width and the controller's 64-bit addressing, set at bring-up; 0 until then, so no zero copy).
static uint64_t hostDmaAddress (const void *va)
{
  const uint64_t address = ml_vtophys (reinterpret_cast<vm_offset_t> (va));
  return address && address < gDmaLimit && gDmaLimit - address >= 4096 ? address : 0;
}

static void hostEnableInterrupt (void)
{
  if (gIrqMode) return;
  if (!gIrqLock) gIrqLock = IOSimpleLockAlloc ();
  if (!gCpuQosLock) gCpuQosLock = IOSimpleLockAlloc ();
  if (!gCpuQosCall) gCpuQosCall = thread_call_allocate_with_priority (hostCpuQosTimerFn, nullptr, THREAD_CALL_PRIORITY_KERNEL);
  if (!gTimeoutCall) gTimeoutCall = thread_call_allocate_with_priority (hostTimeoutWatchdog, nullptr, THREAD_CALL_PRIORITY_KERNEL);
  if (!gTimeoutLock) gTimeoutLock = IOLockAlloc ();
  if (!gRecoverCall) gRecoverCall = thread_call_allocate_with_priority (hostRecoverCall, nullptr, THREAD_CALL_PRIORITY_KERNEL);
  for (uintptr_t i = 0; i < kSlots; ++i)
    if (!gRequeueCalls[i])
      gRequeueCalls[i] = thread_call_allocate_with_priority (hostRequeueCall, reinterpret_cast<thread_call_param_t> (i),
                                                             THREAD_CALL_PRIORITY_KERNEL);
  if (!gIrqLock || !gTimeoutLock || !gCpuQosLock || !gCpuQosCall || !gTimeoutCall || !gRecoverCall) return;
  for (unsigned i = 0; i < kSlots; ++i) {
    if (!gRequeueCalls[i]) return;
  }
  gAsyncEngine.reset (gSlotPool.count);
  if (!hostStartDelivery ()) return;
  uint32_t readback = 0;
  uint64_t router = 0;
  if (armcpu_spi_attach (kUfsIrq, false, hostInterrupt, nullptr, &readback, &router) != kIOReturnSuccess) return;
  hostWrite (0x20, kUfsIrqUtrcs);
  gUfsQueue.enableInterrupts ();
  if (armcpu_spi_set_enabled (kUfsIrq, true) != kIOReturnSuccess) {
    gUfsQueue.maskInterrupts ();
    return;
  }
  gIrqMode = true;
  IOLog ("NativeUfs: interrupt mode enabled (INTID %u, IE %08x, %u data slots + 1 recovery slot, %u delivery threads, cpu qos %u us)\n",
         kUfsIrq, kUfsIrqEnableMask, gSlotPool.poolCount (), gDeliveryThreads, kSm8750CpuQosLimitUs);
}

// The request list on a coherent cacheable page of its own (RootTransportLayout.h): every entry serves a slot, and region A's slots
// use entries 0..n-1. With 32 entries and region A's 16 slots, region B adds slots 16..31. Any refusal (allocation, address beyond the
// stream's bypass width or 32 bits without 64-bit addressing) keeps region A's list and entries 0, 2, ...
static IOBufferMemoryDescriptor *gListDma, *gRegionB;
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
static IOBufferMemoryDescriptor *hostContiguous (uint32_t bytes, bool wide, uint8_t **virt, uint64_t *phys)
{
  IOBufferMemoryDescriptor *dma = IOBufferMemoryDescriptor::inTaskWithOptions (
    kernel_task, static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) |
    static_cast<IOOptionBits> (kIOMemoryMapperNone), bytes, 4096);
  if (!dma) return nullptr;
  IOByteCount contiguous = 0;
  *virt = static_cast<uint8_t *> (dma->getBytesNoCopy ());
  *phys = dma->getPhysicalSegment (0, &contiguous, kIOMemoryMapperNone);
  if (!*virt || !*phys || (*phys & 4095) || contiguous < bytes || !hostReachable (*phys, bytes, wide)) {
    dma->release ();
    return nullptr;
  }
  bzero (*virt, bytes);
  ufsDmaWmb ();
  return dma;
}
static void hostSlotsUpgrade (unsigned regionSlots, unsigned entries, bool wide)
{
  if (gListDma || regionSlots < 2 || entries < regionSlots) return;
  uint8_t *listVirt = nullptr; uint64_t listPhys = 0;
  IOBufferMemoryDescriptor *list = hostContiguous (4096, wide, &listVirt, &listPhys);
  if (!list) return;
  gListDma = list; gUtrlPhys = listPhys;
  for (unsigned e = 0; e < 32; ++e) gEntrySlot[e] = -1;
  for (unsigned s = 0; s < regionSlots; ++s)
    hostSlotGeometry (s, listVirt + 32 * s, s, gHost.virt + ufsSlotUcdOffset (s), gHost.phys + ufsSlotUcdOffset (s),
                      gHost.virt + ufsSlotDataOffset (s), gHost.phys + ufsSlotDataOffset (s));
  unsigned total = regionSlots;
  uint8_t *b = nullptr; uint64_t bPhys = 0;
  if (regionSlots == kRegionSlots && entries >= kSlots && (gRegionB = hostContiguous (kRegionBBytes, wide, &b, &bPhys))) {
    for (unsigned k = 0; k < kRegionSlots; ++k)
      hostSlotGeometry (kRegionSlots + k, listVirt + 32 * (kRegionSlots + k), kRegionSlots + k, b + k * kUcdStride,
                        bPhys + k * kUcdStride, b + kRegionBDataOffset + k * kDataMax, bPhys + kRegionBDataOffset + k * kDataMax);
    total = kSlots;
  }
  hostSlotsInit (total, gHost.lock);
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
  if (gHost.down) {
    *why = "transport down";
    return false;
  }
  if (gHost.ready) {
    return true;
  }
  if (!gSlotPrds) {
    *why = "slot PRDT allocation";
    return false;
  }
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
  rootStage ("controller map");
  gHost.hc = mapPhys (UFS_HC_BASE, UFS_HC_SIZE, gHost.hcMap);
  if (!gHost.hc) {
    *why = "controller map";
    return false;
  }
  IOLog ("NativeUfs: HC cap=%08x ver=%08x hcs=%08x hce=%08x is=%08x\n", read32 (gHost.hc, 0x00), read32 (gHost.hc, 0x08),
         read32 (gHost.hc, 0x30), read32 (gHost.hc, 0x34), read32 (gHost.hc, 0x20));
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
  IOLog ("NativeUfs: slots initialised (%u)\n", gSlotPool.count);
  bzero (gHost.virt, gHost.dmaBytes);
  ufsDmaWmb ();
  IOLog ("NativeUfs: DMA region cleared\n");
  uint32_t report[3] = { 0, 0, 0 };
  rootStage ("SMMU and request list");
  if (!hostStopQueue (why)) return false;
  configureStorageStream (kUfsStream, gHost.smmuMap, report, gHost.phys, gHost.dmaBytes);
  gHost.smmu = gHost.smmuMap->getVirtualAddress ();
  uint32_t idr1 = read32 (gHost.smmu, 0x24);
  gHost.cb = gHost.smmu + ((1U << (((idr1 >> 28) & 7) + 1)) + (report[0] >> 16)) * 4096;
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
      // What a host reset restores (UfsReset.h): taken with the link as the boot firmware left it and AHIT 0 (hostWakeLink).
      XnuResetPort port { ufsSlot (0) };
      gLinkSnapshot = ufs_reset::take (port);
      IOLog ("NativeUfs: link snapshot for the error handler: %u of %u local and %u of %u device attributes\n",
             unsigned (__builtin_popcount (gLinkSnapshot.localOk)), ufs_reset::kLocals, unsigned (__builtin_popcount (gLinkSnapshot.peerOk)),
             ufs_reset::kPeers);
      IOLog ("NativeUfs: WriteBooster: %u of 3 flags set\n", ufs_reset::enableWriteBooster (port));
      hostEnableInterrupt ();
      // Default 150 ms runtime Auto-Hibern8 (AHIT 0xc96, Linux drivers/ufs/core/ufshcd.c).
      hostAutoHibernateStart (kUfsRuntimeAhitMs);
      return true;
    }
    if (gHost.down) break;
    IOSleep (10);
  }
  gHost.ready = false;
  *why = "LUN 0 not ready";
  return false;
}
}

namespace {
#include "RootLayout.h"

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
  else if (!layoutReady () || !gHost.ready) reason = "no macos partition layout";
  else if (gStoreRegionBlocks) reason = "already open";
  else if (!gAllowedData.fits (blocks) || !ufsRangeFitsRead10 (gAllowedData.first, blocks)) reason = "the macos partition is smaller than the store";
  else {
    gStoreRegionFirst = gAllowedData.first;
    gStoreRegionBlocks = blocks;
    if (firstLba) *firstLba = gStoreRegionFirst;
    ok = 1;
  }
  if (why) *why = reason;
  return ok;
}

// The root start's outcome, decided once (rootDecide): 1 the macos partition is found, -1 it never will be (the start failed, or
// native-ufs-root=0). Published as the IOResources property NativeUfsRoot, which NativeRamBlock's Data disk waits for before
// opening its store; *why: the root start's failure (nullptr: native-ufs-root=0).
static volatile int gRootOutcome = 0;
extern "C" int native_ufs_store_result (const char **why)
{
  if (why) *why = native_ufs_root_failure;
  return __atomic_load_n (&gRootOutcome, __ATOMIC_ACQUIRE);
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
namespace {
static void hostAccountStoreOp (bool write, uint64_t t0)
{
  storeAccount (write ? &native_ufs_store_wr_ops : &native_ufs_store_rd_ops,
                write ? &native_ufs_store_wr_ticks : &native_ufs_store_rd_ticks, t0);
}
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

static int storeWrite (uint64_t rel, uint32_t blocks, const void *src, bool fua)
{
  if (storeMode () != 2 || !gStoreRegionBlocks || !src || !blocks || rel >= gStoreRegionBlocks ||
      blocks > gStoreRegionBlocks - rel) return 0;
  const uint64_t t0 = mach_absolute_time ();
  int ok = 1;
  while (blocks) {
    uint32_t chunk = blocks > kXferMax / 4096 ? static_cast<uint32_t> (kXferMax / 4096) : blocks;
    if (hostWrite4k (0, gStoreRegionFirst + rel, chunk, src, fua) != kIOReturnSuccess) { ok = 0; break; }
    src = static_cast<const uint8_t *> (src) + chunk * 4096ULL;
    rel += chunk;
    blocks -= chunk;
  }
  storeAccount (&native_ufs_store_wr_ops, &native_ufs_store_wr_ticks, t0);
  return ok;
}

// Forced unit access: durable on completion (used for store header and metadata).
extern "C" int native_ufs_store_write (uint64_t rel, uint32_t blocks, const void *src)
{
  return storeWrite (rel, blocks, src, true);
}

// Write-back data write (no FUA); durability is enforced by native_ufs_store_sync() (SYNCHRONIZE CACHE(10)).
extern "C" int native_ufs_store_write_cached (uint64_t rel, uint32_t blocks, const void *src)
{
  return storeWrite (rel, blocks, src, false);
}

// Non-blocking asynchronous store read/write (single command <= kXferMax); completion callback finishes the I/O.
// Returns: 1 submitted (callback will fire once), -1 refused before submission (caller may fall back to chunked
// sync I/O), 0 store/transport error.
extern "C" int native_ufs_store_read_async (uint64_t rel, uint32_t blocks, void *dst,
                                            void (*cb) (void *ctx, int ok, bool live), void *ctx)
{
  if (!cb || !gStoreRegionBlocks || !dst || !blocks || rel >= gStoreRegionBlocks || blocks > gStoreRegionBlocks - rel ||
      !gHost.ready || gHost.down || hostAsyncDown ()) return 0;
  if (blocks > kXferMax / 4096) return -1;
  const IOReturn r = hostStoreSubmitAsync (false, false, gStoreRegionFirst + rel, blocks, dst, cb, ctx);
  if (r != kIOReturnSuccess) return r == kIOReturnUnsupported ? -1 : 0;
  return 1;
}

extern "C" int native_ufs_store_write_async (uint64_t rel, uint32_t blocks, const void *src, int fua,
                                             void (*cb) (void *ctx, int ok, bool live), void *ctx)
{
  if (!cb || storeMode () != 2 || !gStoreRegionBlocks || !src || !blocks || rel >= gStoreRegionBlocks ||
      blocks > gStoreRegionBlocks - rel || !gHost.ready || gHost.down || hostAsyncDown ()) return 0;
  if (blocks > kXferMax / 4096) return -1;
  const IOReturn r = hostStoreSubmitAsync (true, fua != 0, gStoreRegionFirst + rel, blocks, const_cast<void *> (src), cb, ctx);
  if (r != kIOReturnSuccess) return r == kIOReturnUnsupported ? -1 : 0;
  return 1;
}

// Atomic all-or-nothing non-blocking zero-copy batch submission directly into client physical pages.
// Returns: -1 refused before any doorbell (fallback), 0 transport/bounds error, >0 sub-commands submitted.
extern "C" int native_ufs_store_submit_pages_batch_async (int write, int fua, uint64_t rel, uint32_t blocks,
                                                          void *mdPtr, uint64_t baseOffset,
                                                          void (*cb) (void *ctx, int ok, bool live), void *ctx)
{
  if (!cb || !mdPtr || !gStoreRegionBlocks || !blocks || rel >= gStoreRegionBlocks ||
      blocks > gStoreRegionBlocks - rel) return 0;
  if (write && storeMode () != 2) return 0;
  IOMemoryDescriptor *md = static_cast<IOMemoryDescriptor *> (mdPtr);
  struct Segments {
    IOMemoryDescriptor *md;
    uint64_t operator() (uint64_t at, uint64_t *length) {
      IOByteCount seg = 0;
      const addr64_t addr = md->getPhysicalSegment (at, &seg, kIOMemoryMapperNone);
      *length = seg;
      return addr;
    }
  } segments = { md };
  return hostStoreSubmitPagesBatchAsync (write != 0, fua != 0, gStoreRegionFirst + rel, blocks,
                                         segments, baseOffset, cb, ctx);
}

extern "C" int native_ufs_store_sync (void)
{
  if (storeMode () != 2 || !gStoreRegionBlocks) return 0;
  const uint64_t t0 = mach_absolute_time ();
  const int ok = hostSyncCache () == kIOReturnSuccess ? 1 : 0;
  storeAccount (&native_ufs_store_sync_ops, &native_ufs_store_sync_ticks, t0);
  return ok;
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
  else if (!layoutReady () || !gHost.ready) reason = "no macos partition layout";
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
               gSense, failures == 4 ? " (later failures are only counted by NativeRamBlock)" : "");
      return 0;
    }
    lba += chunk;
    blocks -= chunk;
  }
  return 1;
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
  if (!gHost.ready || !dst || lun > 5 || !ufsRangeFitsRead10 (lba, blocks)) return 0;
  while (blocks) {
    uint32_t chunk = blocks > kXferMax / 4096 ? static_cast<uint32_t> (kXferMax / 4096) : blocks;
    if (hostRead4k (static_cast<uint8_t> (lun), lba, chunk, dst) != kIOReturnSuccess) return 0;
    dst = static_cast<uint8_t *> (dst) + chunk * 4096ULL;
    lba += chunk;
    blocks -= chunk;
  }
  return 1;
}

// The boot guard slots (boot/guard/boot_guard.h) in macos_nvram: 4096-byte LBAs on LUN 0, one per slot. Each returns 1 on success, 0
// without the partition or on a transport error. A write stores the 64-byte record, then zeros, with forced unit access.
static bool nvramSlot (uint32_t slot, uint64_t *lba)
{
  if (!layoutReady () || !gHost.ready || slot >= BOOT_GUARD_SLOTS || !gAllowedNvram.fits (BOOT_GUARD_SLOTS)) return false;
  *lba = gAllowedNvram.first + slot;
  return true;
}

extern "C" int native_ufs_nvram_read (uint32_t slot, void *record)
{
  uint64_t lba;
  if (!record || !nvramSlot (slot, &lba)) return 0;
  uint8_t *block = static_cast<uint8_t *> (IOMalloc (BOOT_GUARD_SLOT_BYTES));
  if (!block) return 0;
  const int ok = hostRead4k (0, lba, 1, block) == kIOReturnSuccess;
  if (ok) memcpy (record, block, BOOT_GUARD_RECORD_BYTES);
  IOFree (block, BOOT_GUARD_SLOT_BYTES);
  return ok;
}

extern "C" int native_ufs_nvram_write (uint32_t slot, const void *record)
{
  uint64_t lba;
  if (!record || !nvramSlot (slot, &lba)) return 0;
  uint8_t *block = static_cast<uint8_t *> (IOMallocZero (BOOT_GUARD_SLOT_BYTES));
  if (!block) return 0;
  memcpy (block, record, BOOT_GUARD_RECORD_BYTES);
  const int ok = hostWrite4k (0, lba, 1, block, true) == kIOReturnSuccess;
  IOFree (block, BOOT_GUARD_SLOT_BYTES);
  return ok;
}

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

// Kept, so that the boot page can say why nothing was published.
static void rootFailure (const char *reason)
{
  native_ufs_root_failure = reason;
  IOLog ("NativeUfs: FAILED at %s: %s\n", gRootStage, reason ? reason : "?");
}

// ---- System sleep: the power tree (UniXNU-piano, native-ufs-suspend=1; RootPower.h has the sequence) ----------------------------
// native-ufs-suspend=1 joins NativeUfs to the power tree once the macos partition is found (startRoot), so IOPMrootDomain takes it
// to off before a system sleep and back on after; the Data disk (NativeRamBlock) joins as its power child, so it is held and synced
// before the link goes down and released after the link is back. 0 (the default): not in the power tree at all, as before.
static uint32_t gPowerArg = 0;
static volatile int gPowerJoin = 0;   // 0 root start still running, 1 joined, -1 not taking part
static void rootDecide (int outcome)
{
  if (__atomic_load_n (&gRootOutcome, __ATOMIC_ACQUIRE)) return;
  if (gPowerJoin == 0) gPowerJoin = -1;
  __atomic_store_n (&gRootOutcome, outcome, __ATOMIC_RELEASE);
  IOService::publishResource ("NativeUfsRoot", outcome > 0 ? kOSBooleanTrue : kOSBooleanFalse);
}
static NativeUfs *gPowerOwner = nullptr;
// GCC's UFS page, whose branch clocks a system sleep gates (UfsSleepClocks.h); the PHY's GDSC is only read, for the log.
static OSSharedPtr<IOMemoryMap> gPowerGccMap, gPowerPhyGdscMap;
static uintptr_t gPowerGcc = 0, gPowerPhyGdsc = 0;
static ufs_sleep_clocks::State gPowerClockState;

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
    nullptr, gPowerGcc != 0,
    [] (void *, uint32_t off) { return read32 (gPowerGcc, off); },
    [] (void *, uint32_t off, uint32_t v) { ufsMmioWrite (gPowerGcc, off, v); },
    [] (void *, uint32_t us) { IODelay (us); },
  };
}
static void hostPowerGateClocks (void) { ufs_sleep_clocks::gate (hostPowerClockIo (), gPowerClockState); }
static bool hostPowerRestoreClocks (const char **why)
{
  const bool ok = ufs_sleep_clocks::ungate (hostPowerClockIo (), gPowerClockState, why);
  if (!ok) IOLog ("NativeUfs: clock restore failed on %s (reg=%08x): %s\n", gPowerClockState.failedName, gPowerClockState.failedReg, why && *why ? *why : "error");
  return ok;
}
static bool hostPowerClocksUp (void)
{
  return !gPowerClockState.active && !gPowerClockState.gatedMask;
}
}

static void powerClockLine (const char *when)
{
  if (!gPowerGcc) return;
  const auto r = [] (unsigned offset) { return read32 (gPowerGcc, offset - 0x77000); };
  erhai_log::logf ("NativeUfs: ",
                   "%s: UFS clocks/GDSCs (gated %u): GDSC %08x/%08x, PHY GDSC %08x/%08x, AXI %08x, "
                   "AHB %08x, UniPro %08x, ICE %08x, TX symbol 0 %08x, RX symbol 0/1 %08x/%08x, PHY aux %08x, aggre AXI %08x", when,
                   ufs_sleep_clocks::gatedCount (gPowerClockState),
                   r (GCC_UFS_PHY_GDSCR), r (GCC_UFS_PHY_GDSCR + 4),
                   gPowerPhyGdsc ? read32 (gPowerPhyGdsc, 0) : 0, gPowerPhyGdsc ? read32 (gPowerPhyGdsc, 4) : 0,
                   r (GCC_UFS_PHY_AXI_ENABLE), r (GCC_UFS_PHY_AHB_ENABLE),
                   r (GCC_UFS_PHY_UNIPRO_CORE_ENABLE), r (GCC_UFS_PHY_ICE_CORE_ENABLE), r (GCC_UFS_PHY_TX_SYMBOL0_ENABLE),
                   r (GCC_UFS_PHY_RX_SYMBOL0_ENABLE), r (GCC_UFS_PHY_RX_SYMBOL1_ENABLE), r (GCC_UFS_PHY_PHY_AUX_ENABLE),
                   r (GCC_AGGRE_UFS_PHY_AXI_ENABLE));
}

void NativeUfs::joinPower (void)
{
  gPowerGcc = mapPhys (GCC_BASE + 0x77000, 0x1000, gPowerGccMap);
  gPowerPhyGdsc = mapPhys (GCC_BASE + GCC_UFS_MEM_PHY_GDSCR, 0x1000, gPowerPhyGdscMap);
  const IOReturn r = sm8750power::join (this);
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
         "turns auto-hibernate off and puts the link into Hibern8; any failure first undoes it and the sleep goes on with UFS up\n");
  powerClockLine ("power");
}

IOReturn NativeUfs::setPowerState (unsigned long state, IOService *)
{
  if (!fPowerJoined) return kIOPMAckImplied;
  if (state != sm8750power::kOff) {
    fPowerSeenOn = true;   // IOKit's initial change is to on (the root domain supplies it): nothing to undo then
    hostResume ();
  } else if (!fPowerSeenOn) {
    IOLog ("NativeUfs: power: an off before the first on (not a system sleep): ignored\n");
  } else if (hostSuspend ()) {
    powerClockLine ("suspended");
  }
  return kIOPMAckImplied;
}

// For NativeRamBlock, which asks once NativeUfsRoot is published: the power parent of the Data disk; nullptr when native-ufs-suspend
// is off or the join failed: the Data disk then takes no part either.
extern "C" IOService *native_ufs_power_parent (void)
{
  return __atomic_load_n (&gPowerJoin, __ATOMIC_ACQUIRE) == 1 ? gPowerOwner : nullptr;
}

// From a power child's off (NativeRamBlock: its store's cache sync failed): the next suspend leaves the link up and says who.
extern "C" void native_ufs_power_veto (const char *who)
{
  __atomic_store_n (&gPowerVeto, who ? who : "a power child", __ATOMIC_RELEASE);
}

// Test only (native-ufs-fault-test=1, machdep.native_ufs_fault_test): writing 1 holds and drains the queue, then runs the error
// handler's host reset as a fault would (hostRecoverFault), so the recovery path can be run on the device without a real fault.
// Not registered without the boot argument.
static int sysctlFaultTest (struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int value = 0;
  const int err = sysctl_handle_int (oidp, &value, 0, req);
  if (err || !req->newptr) return err;
  if (value != 1) return EINVAL;
  if (!gHost.ready || gHost.down || !gIrqMode || gPower.state != UfsPower::On) return EIO;
  hostHoldSet (true);
  uint32_t waited = 0;
  if (!hostDrain (kDrainMs, &waited)) {
    hostHoldSet (false);
    return EBUSY;
  }
  hostPowerLog ("fault test: queue drained in %u ms; host reset (machdep.native_ufs_fault_test, native-ufs-fault-test=1)", waited);
  const bool ok = hostRecoverFault ("test");
  hostHoldSet (false);
  return ok ? 0 : EIO;
}
static void registerFaultTest (void)
{
  static struct sysctl_oid oid;
  oid.oid_parent = &sysctl__machdep_children;
  oid.oid_number = OID_AUTO;
  oid.oid_kind = int (CTLTYPE_INT | CTLFLAG_WR | CTLFLAG_LOCKED | CTLFLAG_OID2);
  oid.oid_name = "native_ufs_fault_test";
  oid.oid_handler = sysctlFaultTest;
  oid.oid_fmt = "I";
  oid.oid_descr = "Test only (native-ufs-fault-test=1): 1 runs the UFS error handler's host reset with the queue drained";
  oid.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid (&oid);
}

bool NativeUfs::start (IOService *provider)
{
  unsigned rootMode = 0;
  PE_parse_boot_argn ("native-ufs-root", &rootMode, sizeof (rootMode));
  if (!PE_parse_boot_argn ("native-ufs-suspend", &gPowerArg, sizeof (gPowerArg)) || gPowerArg != 1) gPowerArg = 0;
  if (!gPowerArg) gPowerJoin = -1;
  if (!rootMode) rootDecide (-1);
  IOLog ("NativeUfs: start on %s root=%u system-part=%s\n", provider ? provider->getName () : "?", rootMode, kMacosName);
  // Default: match for observability only, never touch the controller. Hardware work runs once,
  // from the root-device personality; the ufshc nub match stays observation-only.
  if (!rootMode || !OSDynamicCast (IOPlatformExpertDevice, provider)) {
    return false;
  }
  if (!gScratch) {
    gScratch = static_cast<uint8_t *> (IOMallocAligned (kDataMax, 4096));
    if (!gScratch) {
      native_ufs_root_failure = "scratch allocation";
      rootDecide (-1);
      return false;
    }
    bzero (gScratch, kDataMax);
  }
  if (!gSlotPrds) {
    gSlotPrds = static_cast<UfsPrd (*)[kMaxPrds]> (IOMallocZero (kSlots * kMaxPrds * sizeof (UfsPrd)));
    if (!gSlotPrds) {
      native_ufs_root_failure = "slot PRDT allocation";
      rootDecide (-1);
      return false;
    }
  }
  const bool started = startRoot (provider);
  rootDecide (started ? 1 : -1);
  uint32_t faultTest = 0;
  if (started && PE_parse_boot_argn ("native-ufs-fault-test", &faultTest, sizeof (faultTest)) && faultTest == 1) registerFaultTest ();
  return started;
}

// Bring the controller up and find the macos partition, which holds the system disk's store (NativeRamBlock opens it and serves the
// disk). Soft-fails (logs; the store never opens).
bool NativeUfs::startRoot (IOService *provider)
{
  const char *why = "";
  if (!hostBringUp (&why)) {
    rootFailure (why);
    IOLog ("NativeUfs: bring-up failed: %s\n", why);
    return false;
  }
  StoreLayout layout;
  if (!findStoreLayout (&layout, &why)) {
    rootFailure (why);
    IOLog ("NativeUfs: system disk partition: %s\n", why);
    return false;
  }
  gAllowedData = layout.macos;
  gAllowedNvram = layout.nvram;
  gStoreGeometry = { layout.gptEntriesLba, layout.gptHeaderCrc, layout.gptEntriesCrc, layout.gptEntryCount };
  if (!IOService::start (provider)) {
    rootFailure ("IOService start failed");
    return false;
  }
  __atomic_store_n (&gLayoutReady, true, __ATOMIC_RELEASE);
  IOLog ("NativeUfs: system disk partition %s: LBA %llu..%llu\n", kMacosName, layout.macos.first, layout.macos.last);
  IOLog ("NativeUfs: boot guard partition %s: LBA %llu..%llu\n", BOOT_GUARD_PART_NAME, layout.nvram.first, layout.nvram.last);
  if (gPowerArg) joinPower ();   // UniXNU-piano: native-ufs-suspend=1
  return true;
}

void NativeUfs::stop (IOService *provider)
{
  hostCpuQosQuiesce ();
  hostAsyncDisarmTimeout ();
  if (fPowerJoined) {
    PMstop ();
    fPowerJoined = false;
  }
  IOService::stop (provider);
}

