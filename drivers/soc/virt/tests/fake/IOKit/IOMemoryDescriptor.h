// SPDX-License-Identifier: BSD-2-Clause-Patent
// What GunyahMachine.cpp takes from XNU and IOKit, for a host program: physical memory that is a set of pages, memory entries that
// fill from it, and a count of everything that is allocated, to see that nothing stays after a machine is gone.
#pragma once
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <set>
#include <string>
#include <vector>

typedef int kern_return_t;
typedef int IOReturn;
typedef uint32_t IOOptionBits, ppnum_t, UInt32;
typedef uint64_t memory_object_size_t, memory_object_offset_t, mach_vm_offset_t, mach_vm_size_t, vm_size_t, mach_vm_address_t;
typedef int vm_prot_t, vm_inherit_t, boolean_t;
typedef void *vm_map_t, *task_t, *event_t;
typedef struct HostEntry *ipc_port_t;

#define IPC_PORT_NULL ((ipc_port_t) nullptr)
#define THREAD_UNINT 0

constexpr kern_return_t KERN_SUCCESS = 0, KERN_NO_SPACE = 3, KERN_ABORTED = 14;
constexpr IOReturn kIOReturnSuccess = 0, kIOReturnError = 0x2bc, kIOReturnNoMemory = 0x2bd, kIOReturnBadArgument = 0x2c2,
                   kIOReturnNoResources = 0x2be, kIOReturnAborted = 0x2eb, kIOReturnBusy = 0x2d5, kIOReturnNotReady = 0x2d0,
                   kIOReturnVMError = 0x2c9, kIOReturnIPCError = 0x2c5, kIOReturnIOError = 0x2ca, kIOReturnNoInterrupt = 0x2cf,
                   kIOReturnOverrun = 0x2e8, kIOReturnMessageTooLarge = 0x2d8;
constexpr int MAP_MEM_NAMED_CREATE = 0x20000, VM_PROT_READ = 1, VM_PROT_WRITE = 2, VM_FLAGS_FIXED = 0, VM_FLAGS_OVERWRITE = 0x4000,
              VM_INHERIT_NONE = 2;
constexpr IOOptionBits kIODirectionOut = 2, kIODirectionInOut = 3, kIOMemoryMapperNone = 0x800, kIOMemoryIncoherentIOFlush = 3,
                       kIOMapAnywhere = 1, kIOMapReadOnly = 0x1000;

struct IOAddressRange {
  uint64_t address, length;
};

struct HostEntry;

namespace host {

constexpr uint32_t kPages = 65536;   // 256 MiB of 4 KiB pages
constexpr uint32_t kFirstFrame = 0x100000;

// Physical memory that the kernel hands out, and what it is told to refuse.
struct State {
  bool used[kPages];
  std::map<void *, size_t> heap;   // what IONew and IONewData gave out
  int descriptors;                 // IOMemoryDescriptor objects alive
  int entries;                     // memory entries alive
  std::set<HostEntry *> live;      // them: the ones that an RM keeps are never given back, and go when the next test starts
  int populated;                   // blocks that mach_memory_entry_populate_contiguous gave out
  std::vector<std::pair<uint64_t, bool>> requests;   // each request for a block, in order: its size, and whether it was met
  int makeEntryResult, wireResult, mapResult;
  bool descriptorFails;
  uint64_t retained;               // pages that an entry gave up while the RM held them
  std::string log;

  void reset();
  uint32_t freePages() const
  {
    uint32_t n = 0;
    for (bool u : used) n += !u;
    return n;
  }
};
inline State state;

// Whether the RM has this page: set by the fake RM, asked when an entry gives its pages back.
bool held(uint64_t pa);

}  // namespace host

struct HostEntry {
  uint64_t bytes;
  std::map<uint64_t, std::pair<uint32_t, uint64_t>> blocks;   // offset: first page, bytes
};

inline void host::State::reset()
{
  assert(heap.empty() && !descriptors);
  for (HostEntry *e : live) delete e;
  live.clear();
  memset(used, 0, sizeof used);
  entries = populated = 0;
  requests.clear();
  makeEntryResult = wireResult = mapResult = 0;
  descriptorFails = false;
  retained = 0;
  log.clear();
}

inline int page_shift = 12;
inline vm_map_t kernel_map;
inline task_t kernel_task;
inline vm_map_t get_task_map(task_t) { return nullptr; }

inline void IOLog(const char *format, ...)
{
  host::state.log += format;
  host::state.log += '\n';
}

inline void *hostAllocate(size_t bytes)
{
  void *p = calloc(1, bytes);
  host::state.heap[p] = bytes;
  return p;
}
inline void hostRelease(void *p, size_t bytes)
{
  const auto it = host::state.heap.find(p);
  assert(it != host::state.heap.end() && it->second == bytes);   // released as what it was allocated as
  host::state.heap.erase(it);
  free(p);
}
#define IONew(type, count) static_cast<type *>(hostAllocate(sizeof(type) * (count)))
#define IODelete(pointer, type, count) hostRelease(pointer, sizeof(type) * (count))
#define IONewData(type, count) IONew(type, count)
#define IODeleteData(pointer, type, count) IODelete(pointer, type, count)

struct IOLock {};
inline void IOLockLock(IOLock *) {}
inline void IOLockUnlock(IOLock *) {}
inline IOReturn IOLockSleep(IOLock *, void *, UInt32) { abort(); }   // a wait that nothing would end
inline void thread_wakeup(event_t) {}

struct IOMemoryMap {
  void release() { delete this; }
  uint64_t getVirtualAddress() { return 0; }
};

struct IOMemoryDescriptor {
  std::vector<IOAddressRange> ranges;
  static IOMemoryDescriptor *withAddressRanges(IOAddressRange *list, uint32_t count, IOOptionBits, task_t)
  {
    if (host::state.descriptorFails) return nullptr;
    auto *d = new IOMemoryDescriptor;
    d->ranges.assign(list, list + count);
    ++host::state.descriptors;
    return d;
  }
  void release()
  {
    --host::state.descriptors;
    delete this;
  }
  uint64_t getLength() const
  {
    uint64_t n = 0;
    for (const IOAddressRange &r : ranges) n += r.length;
    return n;
  }
  IOReturn prepare(IOOptionBits) { return kIOReturnSuccess; }
  IOReturn complete(IOOptionBits) { return kIOReturnSuccess; }
  IOMemoryMap *createMappingInTask(task_t, mach_vm_address_t, IOOptionBits) { return new IOMemoryMap; }
  uint64_t writeBytes(uint64_t, const void *, uint64_t length) { return length; }
  IOReturn performOperation(IOOptionBits, uint64_t, uint64_t) { return kIOReturnSuccess; }
};
#define OSSafeReleaseNULL(object) \
  do {                            \
    if (object) (object)->release(); \
    (object) = nullptr;           \
  } while (0)

extern "C" kern_return_t mach_make_memory_entry_64(vm_map_t map, memory_object_size_t *size, memory_object_offset_t offset,
                                                   vm_prot_t permission, ipc_port_t *port, ipc_port_t parent);
extern "C" kern_return_t mach_vm_map(vm_map_t map, mach_vm_offset_t *address, mach_vm_size_t size, mach_vm_offset_t mask, int flags,
                                     ipc_port_t object, memory_object_offset_t offset, boolean_t copy, vm_prot_t current,
                                     vm_prot_t maximum, vm_inherit_t inherit);
extern "C" kern_return_t mach_memory_entry_populate_contiguous(ipc_port_t entry, memory_object_offset_t offset, vm_size_t size,
                                                               ppnum_t *first);
extern "C" void mach_memory_entry_port_release(ipc_port_t entry);
extern "C" kern_return_t mach_vm_wire_level_monitor(int64_t pages);
