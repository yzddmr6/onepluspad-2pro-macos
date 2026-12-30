// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "GunyahMachine.h"

#include "Sm8750GunyahClient.h"

// osfmk/vm/cpm_internal.h and vm_page.h: contiguous wired pages that nothing maps, as a list.
extern "C" kern_return_t cpm_allocate(vm_size_t size, struct vm_page **list, ppnum_t max, ppnum_t mask, boolean_t wire, int flags);
extern "C" struct vm_page *vm_page_get_next(struct vm_page *page);
extern "C" ppnum_t vm_page_get_phys_page(struct vm_page *page);
extern "C" void vm_page_free_unlocked(struct vm_page *page);

namespace gunyah {

static IOReturn vmCall(uint32_t message, uint16_t vmid)
{
  const uint32_t request = vmid;
  return rm.transact(message, &request, sizeof request);
}

static uint64_t reservedBytes;   // by all machines

// The RM refused a shared region of about 1000 runs, and a tablet that has been in use may not have 4 MiB in one piece: the driver
// keeps one region from its start on. Another machine, or one that starts while a process still maps it, gets its own.
IOBufferMemoryDescriptor *keptShared;

IOBufferMemoryDescriptor *makeShared(uint64_t bytes)
{
  return IOBufferMemoryDescriptor::inTaskWithOptions(
      kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone | kIOMemoryKernelUserShared, bytes,
      SM8750_GUNYAH_CHUNK);
}

static IOBufferMemoryDescriptor *takeShared(uint64_t bytes)
{
  IOLockLock(rm.state);
  const bool kept = keptShared && keptShared->getRetainCount() == 1 && keptShared->getLength() == bytes;
  if (kept) keptShared->retain();
  IOLockUnlock(rm.state);
  if (kept) {
    bzero(keptShared->getBytesNoCopy(), bytes);
    return keptShared;
  }
  IOBufferMemoryDescriptor *own = makeShared(bytes);
  if (!own) IOLog("Sm8750Gunyah: no contiguous memory for the shared region\n");
  return own;
}

IOReturn Machine::allocate(uint64_t bytes, uint64_t sharedBytes)
{
  const uint64_t chunk = SM8750_GUNYAH_CHUNK;
  if (!bytes || bytes % chunk || !sharedBytes || sharedBytes % chunk) return kIOReturnBadArgument;
  // The pages are wired without the system's limits: at most half of memory, for all machines together.
  if (bytes > max_mem / 2 || sharedBytes > max_mem / 2 - bytes) return kIOReturnNoResources;
  reserved[0] = bytes;
  reserved[1] = sharedBytes;
  if (__atomic_add_fetch(&reservedBytes, bytes + sharedBytes, __ATOMIC_RELAXED) > max_mem / 2) return kIOReturnNoResources;
  constexpr uint64_t kSmallest = 64 << 10;
  const IOOptionBits options = kIODirectionInOut | kIOMemoryMapperNone;
  if (!runs[0].make(bytes / kSmallest) || !runs[1].make(1)) return kIOReturnNoMemory;
  blocks = IONewZero(struct vm_page *, runs[0].room);
  shared = takeShared(sharedBytes);
  if (!blocks || !shared) return kIOReturnNoMemory;
  runs[1].add(shared->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone), sharedBytes);
  // Contiguous blocks of the size the hypervisor maps with one stage 2 entry. Once those run out, smaller ones down to 64 KiB, the
  // sizes that GunyahVM d3b352e has Linux use (packaging/usr/lib/tmpfiles.d/gunyahvm-memory.conf): the RM maps every contiguous run
  // separately, from a fixed heap. The large ones come first, so they stay aligned in the guest too.
  // Not from IOBufferMemoryDescriptor, which maps them in the kernel: its range for that, 2.6 GiB, is the other drivers' as well.
  constexpr int kZero = 0x80;   // KMA_ZERO, osfmk/vm/vm_kern_xnu.h
  for (uint64_t size = chunk, done = 0; done < bytes;) {
    struct vm_page *block = nullptr;
    if (size > bytes - done || cpm_allocate(size, &block, 0, ppnum_t(size / page_size - 1), true, kZero) != KERN_SUCCESS) {
      if (size == kSmallest) {
        IOLog("Sm8750Gunyah: no contiguous memory after %llu of %llu MiB\n", done >> 20, bytes >> 20);
        return kIOReturnNoMemory;
      }
      size /= 2;
      continue;
    }
    blocks[blockCount++] = block;
    runs[0].add(uint64_t(vm_page_get_phys_page(block)) << page_shift, size);
    done += size;
  }
  static_assert(sizeof(MemEntry) == sizeof(IOAddressRange));
  guest = IOMemoryDescriptor::withAddressRanges(reinterpret_cast<IOAddressRange *>(runs[0].list), runs[0].count, options, nullptr);
  return guest ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn Machine::give(unsigned which)
{
  const MemEntry *const list = runs[which].list;
  const uint32_t count = runs[which].count;
  const uint16_t host = rm.self;
  uint8_t *request = IONewData(uint8_t, kMaxRequest);
  if (!request) return kIOReturnNoMemory;
  uint32_t n = count < kMaxMemEntries ? count : kMaxMemEntries;
  size_t bytes = encodeMemory(request, which ? SM8750_GUNYAH_SHARED_LABEL : 0, vmid, which ? kAclR | kAclW : kAclR | kAclW | kAclX,
                              which ? &host : nullptr, list, n, n != count);
  IOReturn rc = rm.transact(which ? kMemShare : kMemLend, request, bytes, &handles[which], sizeof handles[which]);
  handed[which] = rc == kIOReturnSuccess || rc == kIOReturnIPCError;   // the outcome is unknown: treat it as gone
  while (rc == kIOReturnSuccess && n < count) {
    const uint32_t more = count - n < kMaxMemEntries ? count - n : kMaxMemEntries;
    bytes = encodeAppend(request, handles[which], list + n, more, n + more == count);
    rc = rm.transact(kMemAppend, request, bytes);
    n += more;
  }
  IODeleteData(request, uint8_t, kMaxRequest);
  return rc;
}

IOReturn Machine::resources()
{
  // The count first, to know how much of the reply there is to copy.
  struct __attribute__((packed)) List {
    uint32_t count;
    HypResource entry[kVcpus + kBells];
  } list;
  bzero(&list, sizeof list);
  uint32_t request = vmid;
  IOReturn rc = rm.transact(kVmGetHypResources, &request, sizeof request, &list.count, sizeof list.count);
  if (rc != kIOReturnSuccess) return rc;
  if (list.count > kVcpus + kBells) return kIOReturnOverrun;
  rc = rm.transact(kVmGetHypResources, &request, sizeof request, &list, sizeof list.count + list.count * sizeof(HypResource));
  if (rc != kIOReturnSuccess) return rc;
  for (uint32_t i = 0; i < list.count; ++i) {
    const HypResource &r = list.entry[i];
    if (r.type == kVcpu && vcpuCount < kVcpus) {
      Line *line = rm.line(r.virq);
      if (!line) return kIOReturnNoInterrupt;
      IOLockLock(rm.state);   // a notification walks them
      vcpus[vcpuCount++] = {r.cap, line};
      IOLockUnlock(rm.state);
    } else if (r.type == kBellTx && bellCount < kBells) {
      bells[bellCount++] = {r.cap, r.label};
    }
  }
  return vcpuCount ? kIOReturnSuccess : kIOReturnNoResources;
}

IOReturn Machine::boot(uint64_t dtbOffset, uint64_t dtbBytes)
{
  // The guest starts with its MMU off: neither its reads nor its writes may meet lines this side left in the caches, the zeroes of
  // the allocation included. In pieces: from the size of the L2 cache on, IOKit flushes by set and way, which leaves the other CPUs'
  // caches alone, and it stops at 4 GiB.
  for (uint64_t at = 0; at < guest->getLength(); at += SM8750_GUNYAH_CHUNK) {
    const IOReturn flushed = guest->performOperation(kIOMemoryIncoherentIOFlush, at, SM8750_GUNYAH_CHUNK);
    if (flushed != kIOReturnSuccess) return flushed;
  }
  const uint32_t any = 0;
  uint32_t id = 0;
  IOReturn rc = rm.transact(kVmAllocVmid, &any, sizeof any, &id, sizeof id);
  if (rc != kIOReturnSuccess) return rc;
  vmid = uint16_t(id);
  IOLockLock(rm.state);
  next = rm.machines;
  rm.machines = this;
  status = kLoad;
  IOLockUnlock(rm.state);

  rc = give(0);
  if (rc == kIOReturnSuccess) rc = give(1);
  if (rc != kIOReturnSuccess) return rc;
  const ConfigImage image = {vmid, 0, handles[0], 0, 0, dtbOffset, dtbBytes};
  rc = rm.transact(kVmConfigImage, &image, sizeof image);
  if (rc != kIOReturnSuccess) return rc;
  rc = vmCall(kVmInit, vmid);
  setStatus(rc == kIOReturnSuccess ? kVmReady : kInitFailed);
  if (rc == kIOReturnSuccess) rc = resources();
  if (rc != kIOReturnSuccess) return rc;
  setStatus(kRunning);   // before the request: its first notifications may overtake the reply
  rc = vmCall(kVmStart, vmid);
  if (rc != kIOReturnSuccess) setStatus(kVmReady);
  return rc;
}

void Machine::setStatus(uint8_t value)
{
  status = value;
  thread_wakeup((event_t)(uintptr_t)&status);
  for (unsigned i = 0; i < vcpuCount; ++i) vcpus[i].line->kick();
}

uint8_t Machine::waitWhile(uint8_t value)
{
  IOLockLock(rm.state);
  while (status == value) IOLockSleep(rm.state, (void *)(uintptr_t)&status, THREAD_UNINT);
  value = status;
  IOLockUnlock(rm.state);
  return value;
}

// The order of _gunyah_vm_put. False: the RM did not give everything back, and what it may still own is kept wired for good.
bool Machine::takeDown()
{
  bool back = true;
  if (vmid) {
    if (status == kRunning) {
      const StopRequest stop = {vmid, kStopForce, 0, kStopReasonForce};
      // A refusal means the machine is already on its way out; its notification ends the wait.
      (void)rm.transact(kVmStop, &stop, sizeof stop);
      waitWhile(kRunning);
    }
    IOLockLock(rm.state);
    for (unsigned i = 0; i < vcpuCount; ++i) {
      armcpu_spi_set_enabled(vcpus[i].line->intid, false);
      vcpus[i].line->used = false;
    }
    vcpuCount = 0;
    IOLockUnlock(rm.state);
    const uint8_t before = status;
    if (before == kExited || before == kVmReady || before == kInitFailed) {
      if (vmCall(kVmReset, vmid) == kIOReturnSuccess)
        for (uint8_t now = before; now != kReset && now != kResetFailed;) now = waitWhile(now);
      else back = false;
    }
    for (unsigned i = 0; i < 2; ++i) {
      if (!handed[i]) continue;
      struct __attribute__((packed)) {
        uint32_t handle, flags;
      } const reclaim = {handles[i], 0};
      if (rm.transact(kMemReclaim, &reclaim, sizeof reclaim) == kIOReturnSuccess) handed[i] = false;
      else back = false;
    }
    if (vmCall(kVmDeallocVmid, vmid) != kIOReturnSuccess) back = false;
    IOLockLock(rm.state);
    for (Machine **m = &rm.machines; *m; m = &(*m)->next)
      if (*m == this) {
        *m = next;
        break;
      }
    IOLockUnlock(rm.state);
    vmid = 0;
    status = kNoState;
  }
  OSSafeReleaseNULL(guest);
  for (uint32_t i = 0; !handed[0] && i < blockCount; ++i)
    for (struct vm_page *page = blocks[i], *after; page; page = after) {
      after = vm_page_get_next(page);
      vm_page_free_unlocked(page);
    }
  if (!handed[1]) OSSafeReleaseNULL(shared);
  if (blocks) IODelete(blocks, struct vm_page *, runs[0].room);
  for (Runs &r : runs)
    if (r.list) IODelete(r.list, MemEntry, r.room);
  for (unsigned i = 0; i < 2; ++i)
    if (!handed[i]) __atomic_sub_fetch(&reservedBytes, reserved[i], __ATOMIC_RELAXED);
  if (!back) IOLog("Sm8750Gunyah: the RM kept memory: guest %u, shared %u\n", handed[0], handed[1]);
  bzero(this, sizeof *this);
  return back;
}

}  // namespace gunyah
