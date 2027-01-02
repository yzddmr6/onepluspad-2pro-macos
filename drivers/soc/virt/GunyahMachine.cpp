// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "GunyahMachine.h"

#include <mach/mach_vm.h>

#include "Sm8750GunyahClient.h"

// osfmk/vm/vm_memory_entry_xnu.h
extern "C" kern_return_t mach_memory_entry_populate_contiguous(ipc_port_t entry, memory_object_offset_t offset, vm_size_t size,
                                                               ppnum_t *first);
extern "C" void mach_memory_entry_port_release(ipc_port_t entry);
// osfmk/vm/vm_pageout.h
extern "C" kern_return_t mach_vm_wire_level_monitor(int64_t pages);

namespace gunyah {

static IOReturn vmCall(uint32_t message, uint16_t vmid)
{
  const uint32_t request = vmid;
  return rm.transact(message, &request, sizeof request);
}

IOReturn Memory::allocate(uint64_t size)
{
  constexpr uint64_t kSmallest = 16 << 10;
  if (!size || size % SM8750_GUNYAH_CHUNK) return kIOReturnBadArgument;
  bytes = size;
  room = uint32_t(size / kSmallest);
  runs = IONew(MemEntry, room);
  memory_object_size_t made = size;
  if (!runs || mach_make_memory_entry_64(kernel_map, &made, 0, MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE, &entry,
                                         IPC_PORT_NULL) != KERN_SUCCESS)
    return kIOReturnNoMemory;
  // Blocks of the size the hypervisor maps with one stage 2 entry. Once those run out, smaller ones: 64 KiB, the size that GunyahVM
  // d3b352e has Linux use (packaging/usr/lib/tmpfiles.d/gunyahvm-memory.conf), and below it 32 and 16 KiB, for when every 64 KiB block
  // has a page in use (issue #1339). The RM maps every contiguous run separately, from a fixed heap. The large ones come first, so
  // they stay aligned in the guest too.
  for (uint64_t block = SM8750_GUNYAH_CHUNK, done = 0; done < size;) {
    // The limit of mlock(), for what is left: another machine may be taking memory too.
    if (mach_vm_wire_level_monitor(int64_t((size - done) >> page_shift)) != KERN_SUCCESS) return kIOReturnNoResources;
    ppnum_t first;
    const kern_return_t kr = mach_memory_entry_populate_contiguous(entry, done, block, &first);
    if (kr == KERN_NO_SPACE && block > kSmallest) {
      block /= 2;
      continue;
    }
    if (kr != KERN_SUCCESS) {
      IOLog("Sm8750Gunyah: memory: %d after %llu of %llu MiB\n", kr, done >> 20, size >> 20);
      return kr == KERN_ABORTED ? kIOReturnAborted : kIOReturnNoMemory;
    }
    const uint64_t pa = uint64_t(first) << page_shift;
    if (count && runs[count - 1].base + runs[count - 1].bytes == pa) runs[count - 1].bytes += block;
    else runs[count++] = {pa, block};
    done += block;
  }
  IOLog("Sm8750Gunyah: %llu MiB in %u runs\n", size >> 20, count);
  static_assert(sizeof(MemEntry) == sizeof(IOAddressRange));
  pages = IOMemoryDescriptor::withAddressRanges(reinterpret_cast<IOAddressRange *>(runs), count,
                                                IOOptionBits(kIODirectionInOut) | kIOMemoryMapperNone, nullptr);
  return pages ? kIOReturnSuccess : kIOReturnNoMemory;
}

// In place of whatever the task has there.
IOReturn Memory::map(task_t task, uint64_t address) const
{
  mach_vm_offset_t at = address;
  return mach_vm_map(get_task_map(task), &at, bytes, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, entry, 0, false,
                     VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE) == KERN_SUCCESS
             ? kIOReturnSuccess : kIOReturnVMError;
}

IOReturn Memory::write(IOMemoryDescriptor *from) const
{
  const uint64_t length = from->getLength();
  if (length > bytes) return kIOReturnBadArgument;
  IOReturn rc = from->prepare(kIODirectionOut);
  if (rc != kIOReturnSuccess) return rc;
  IOMemoryMap *seen = from->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly);
  rc = seen && pages->writeBytes(0, reinterpret_cast<const void *>(seen->getVirtualAddress()), length) == length ? kIOReturnSuccess
                                                                                                                 : kIOReturnVMError;
  OSSafeReleaseNULL(seen);
  from->complete(kIODirectionOut);
  return rc;
}

// The guest starts with its MMU off: neither its reads nor its writes may meet lines this side left in the caches, the zeroes of the
// allocation included. In pieces: from the size of the L2 cache on, IOKit flushes by set and way, which leaves the other CPUs' caches
// alone, and it stops at 4 GiB.
IOReturn Memory::flush() const
{
  IOReturn rc = kIOReturnSuccess;
  for (uint64_t at = 0; rc == kIOReturnSuccess && at < bytes; at += SM8750_GUNYAH_CHUNK)
    rc = pages->performOperation(kIOMemoryIncoherentIOFlush, at, SM8750_GUNYAH_CHUNK);
  return rc;
}

// What the RM has not given back keeps its pages for good.
void Memory::free()
{
  OSSafeReleaseNULL(pages);
  if (entry && !handed) mach_memory_entry_port_release(entry);
  if (runs) IODelete(runs, MemEntry, room);
}

IOReturn Machine::give(Memory &memory, bool share)
{
  uint8_t *request = IONewData(uint8_t, kMaxRequest);
  if (!request) return kIOReturnNoMemory;
  uint32_t n = memory.count < kMaxMemEntries ? memory.count : kMaxMemEntries;
  size_t length = encodeMemory(request, share ? SM8750_GUNYAH_RAM_LABEL : 0, vmid, kAclR | kAclW | kAclX, share ? &rm.self : nullptr,
                               memory.runs, n, n != memory.count);
  memory.handle = kNoMemHandle;   // which the RM refuses to give back, should the reply be lost
  IOReturn rc = rm.transact(share ? kMemShare : kMemLend, request, length, &memory.handle, sizeof memory.handle);
  memory.handed = rc == kIOReturnSuccess || rc == kIOReturnIPCError;   // the outcome is unknown: treat it as gone
  while (rc == kIOReturnSuccess && n < memory.count) {
    const uint32_t more = memory.count - n < kMaxMemEntries ? memory.count - n : kMaxMemEntries;
    length = encodeAppend(request, memory.handle, memory.runs + n, more, n + more == memory.count);
    rc = rm.transact(kMemAppend, request, length);
    n += more;
  }
  IODeleteData(request, uint8_t, kMaxRequest);
  return rc;
}

IOReturn Machine::resources()
{
  // The count first, to know how much of the reply there is to copy. The RM also lists what a client of this driver has no use for.
  const uint32_t request = vmid;
  uint32_t count = 0;
  IOReturn rc = rm.transact(kVmGetHypResources, &request, sizeof request, &count, sizeof count);
  if (rc != kIOReturnSuccess) return rc;
  const size_t bytes = sizeof count + size_t(count) * sizeof(HypResource);
  if (bytes > kMaxReceived) return kIOReturnOverrun;
  uint8_t *list = IONewData(uint8_t, bytes);
  if (!list) return kIOReturnNoMemory;
  rc = rm.transact(kVmGetHypResources, &request, sizeof request, list, bytes);
  for (uint32_t i = 0; rc == kIOReturnSuccess && i < count; ++i) {
    HypResource r;
    memcpy(&r, list + sizeof count + i * sizeof r, sizeof r);
    if (r.type == kVcpu && vcpuCount < kVcpus) {
      Line *line = rm.line(r.virq);
      if (!line) {
        rc = kIOReturnNoInterrupt;
        break;
      }
      IOLockLock(rm.state);   // a notification walks them
      vcpus[vcpuCount++] = {r.cap, line};
      IOLockUnlock(rm.state);
    } else if (r.type == kBellTx && bellCount < kBells) {
      bells[bellCount++] = {r.cap, r.label};
    }
  }
  IODeleteData(list, uint8_t, bytes);
  return rc == kIOReturnSuccess && !vcpuCount ? kIOReturnNoResources : rc;
}

IOReturn Machine::boot(uint64_t dtbOffset, uint64_t dtbBytes)
{
  IOReturn rc = ram.flush();
  if (rc == kIOReturnSuccess) rc = image.flush();
  if (rc != kIOReturnSuccess) return rc;
  asm volatile("dsb ish\n ic ialluis\n dsb ish\n isb");   // what these pages held before may have been code
  const uint32_t any = 0;
  uint32_t id = 0;
  rc = rm.transact(kVmAllocVmid, &any, sizeof any, &id, sizeof id);
  if (rc != kIOReturnSuccess) return rc;
  vmid = uint16_t(id);
  IOLockLock(rm.state);
  next = rm.machines;
  rm.machines = this;
  status = kLoad;
  IOLockUnlock(rm.state);

  rc = give(image, false);
  if (rc == kIOReturnSuccess) rc = give(ram, true);
  if (rc != kIOReturnSuccess) return rc;
  const ConfigImage config = {vmid, 0, image.handle, 0, 0, dtbOffset, dtbBytes};
  rc = rm.transact(kVmConfigImage, &config, sizeof config);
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

// The order of _gunyah_vm_put. False: the RM did not give everything back, and what it may still own stays allocated.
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
    Memory *const parcels[] = {&ram, &image};
    for (Memory *memory : parcels) {
      if (!memory->handed) continue;
      struct __attribute__((packed)) {
        uint32_t handle, flags;
      } const reclaim = {memory->handle, 0};
      if (rm.transact(kMemReclaim, &reclaim, sizeof reclaim) == kIOReturnSuccess) memory->handed = false;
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
  if (!back) IOLog("Sm8750Gunyah: the RM kept memory: RAM %u, image %u\n", ram.handed, image.handed);
  ram.free();
  image.free();
  bzero(this, sizeof *this);
  return back;
}

}  // namespace gunyah
