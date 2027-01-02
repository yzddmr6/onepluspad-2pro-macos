// SPDX-License-Identifier: BSD-2-Clause-Patent
// The memory of a virtual machine, and what becomes of it when the machine does not come up: GunyahMachine.cpp itself, against a
// kernel whose physical memory is a set of pages that can be pinned, and a resource manager (RM) that refuses what it is told to.
// Whatever a machine takes, each page and each handle, is back in the end, or is the RM's and stays out of XNU's hands.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <strings.h>

#include <IOKit/IOMemoryDescriptor.h>
#include <mach/mach_vm.h>

#include "GunyahRm.h"
#include "GunyahMachine.h"

// What GunyahMachine.cpp has only for arm64: the barrier that boot() ends its cache maintenance with.
#define asm
#define volatile(...)
#include "GunyahMachine.cpp"
#undef volatile
#undef asm

using namespace gunyah;
using host::kFirstFrame;
using host::kPages;
using host::state;

static constexpr uint64_t KiB = 1 << 10, MiB = 1 << 20;

// ------------------------------------------------------------------------------------------------------------------------ kernel
extern "C" kern_return_t mach_make_memory_entry_64(vm_map_t, memory_object_size_t *size, memory_object_offset_t, vm_prot_t,
                                                   ipc_port_t *port, ipc_port_t)
{
  if (state.makeEntryResult) return state.makeEntryResult;
  *port = new HostEntry{*size, {}};
  state.live.insert(*port);
  ++state.entries;
  return KERN_SUCCESS;
}

// The lowest run of free pages that is long enough, as the allocator of contiguous memory takes it.
extern "C" kern_return_t mach_memory_entry_populate_contiguous(ipc_port_t entry, memory_object_offset_t offset, vm_size_t size,
                                                               ppnum_t *first)
{
  assert(size % 4096 == 0 && offset % 4096 == 0 && offset + size <= entry->bytes && !entry->blocks.count(offset));
  const uint32_t pages = uint32_t(size >> 12);
  for (uint32_t at = 0; at + pages <= kPages; ++at) {
    uint32_t n = 0;
    while (n < pages && !state.used[at + n]) ++n;
    if (n < pages) {
      at += n;
      continue;
    }
    memset(state.used + at, true, pages);
    entry->blocks[offset] = {at, size};
    ++state.populated;
    state.requests.push_back({size, true});
    *first = kFirstFrame + at;
    return KERN_SUCCESS;
  }
  state.requests.push_back({size, false});
  return KERN_NO_SPACE;
}

extern "C" void mach_memory_entry_port_release(ipc_port_t entry)
{
  for (const auto &block : entry->blocks)
    for (uint32_t i = 0; i < block.second.second >> 12; ++i) {
      state.retained += host::held(uint64_t(kFirstFrame + block.second.first + i) << 12);
      assert(state.used[block.second.first + i]);
      state.used[block.second.first + i] = false;
    }
  state.live.erase(entry);
  delete entry;
  --state.entries;
}

extern "C" kern_return_t mach_vm_wire_level_monitor(int64_t) { return state.wireResult; }

extern "C" kern_return_t mach_vm_map(vm_map_t, mach_vm_offset_t *, mach_vm_size_t, mach_vm_offset_t, int, ipc_port_t,
                                     memory_object_offset_t, boolean_t, vm_prot_t, vm_prot_t, vm_inherit_t)
{
  return state.mapResult;
}

// ---------------------------------------------------------------------------------------------------------------------------- RM
namespace {

constexpr uint32_t kNoResource = 2;   // the error the RM answers with when its heap is full, enum gunyah_rm_error of rsc_mgr.h

struct Parcel {
  std::vector<MemEntry> runs;
};

// A request that the RM answers with an error, or whose answer is lost: the `nth` request of this message.
struct Fault {
  uint32_t message;
  unsigned nth;
  bool lost;
};

struct FakeRm {
  std::map<uint32_t, Parcel> parcels;
  std::vector<MemEntry> orphans;   // what it has of the parcels that it forgot
  std::set<uint16_t> vmids;
  std::map<uint32_t, unsigned> seen;
  std::vector<Fault> faults;
  uint32_t maxRuns;              // what its heap holds, of all the parcels
  bool forgetsParcelOnRefusal;   // the parcel that a request was refused for is gone, and no handle is any good
  bool refusesReclaim;
  uint32_t next;

  void reset() { *this = FakeRm{{}, {}, {}, {}, {}, ~0u, false, false, 0x100}; }
  uint32_t runs() const
  {
    uint32_t n = 0;
    for (const auto &p : parcels) n += uint32_t(p.second.runs.size());
    return n;
  }
  uint64_t pages() const
  {
    uint64_t n = 0;
    for (const auto &p : parcels)
      for (const MemEntry &r : p.second.runs) n += r.bytes >> 12;
    for (const MemEntry &r : orphans) n += r.bytes >> 12;
    return n;
  }
};
FakeRm fake;
IOLock stateLock;

}  // namespace

bool host::held(uint64_t pa)
{
  for (const auto &p : fake.parcels)
    for (const MemEntry &r : p.second.runs)
      if (pa >= r.base && pa < r.base + r.bytes) return true;
  for (const MemEntry &r : fake.orphans)
    if (pa >= r.base && pa < r.base + r.bytes) return true;
  return false;
}

Rm gunyah::rm = {3, &stateLock, nullptr};

Line *Rm::line(uint32_t virq)
{
  static Line line;
  line.intid = virq;
  line.used = true;
  return &line;
}

IOReturn Rm::transact(uint32_t message, const void *payload, size_t bytes, void *answer, size_t answerBytes)
{
  if (bytes > kMaxRequest) return kIOReturnMessageTooLarge;
  const unsigned nth = ++fake.seen[message];
  bool lost = false, refused = false;
  for (const Fault &f : fake.faults)
    if (f.message == message && f.nth == nth) (f.lost ? lost : refused) = true;
  if (refused) return kIOReturnIOError;   // as Rm::transact does for an error of the RM: it is logged, and nothing else comes of it

  const uint8_t *in = static_cast<const uint8_t *>(payload);
  auto word = [&](size_t at) {
    uint32_t v;
    assert(at + 4 <= bytes);
    memcpy(&v, in + at, sizeof v);
    return v;
  };
  auto add = [&](uint32_t handle, size_t at, uint32_t count) {   // false: the heap is full
    assert(at + count * sizeof(MemEntry) <= bytes);
    Parcel &p = fake.parcels[handle];
    const size_t was = p.runs.size();
    p.runs.resize(was + count);
    memcpy(p.runs.data() + was, in + at, count * sizeof(MemEntry));
    if (fake.runs() <= fake.maxRuns) return true;
    if (fake.forgetsParcelOnRefusal) {
      fake.orphans.insert(fake.orphans.end(), p.runs.begin(), p.runs.begin() + long(was));
      fake.parcels.erase(handle);
    } else {
      p.runs.resize(was);
      if (!was) fake.parcels.erase(handle);
    }
    return false;
  };
  uint8_t reply[sizeof(uint32_t) + sizeof(HypResource)] = {};
  size_t replyBytes = 0;
  switch (message) {
    case kMemLend:
    case kMemShare: {
      const uint32_t handle = fake.next++, acls = word(8), at = 12 + 4 * acls;
      fake.parcels[handle];
      if (!add(handle, at + 4, word(at))) return kIOReturnIOError;
      memcpy(reply, &handle, sizeof handle);
      replyBytes = sizeof handle;
      break;
    }
    case kMemAppend:
      if (!fake.parcels.count(word(0)) || !add(word(0), 12, word(8))) return kIOReturnIOError;
      break;
    case kMemReclaim:
      if (fake.refusesReclaim || !fake.parcels.erase(word(0))) return kIOReturnIOError;
      break;
    case kVmAllocVmid: {
      const uint32_t id = uint32_t(fake.vmids.size() + 40);
      fake.vmids.insert(uint16_t(id));
      memcpy(reply, &id, sizeof id);
      replyBytes = sizeof id;
      break;
    }
    case kVmConfigImage:
    case kVmInit:
    case kVmStart:
      break;
    case kVmGetHypResources: {
      const uint32_t count = 1;
      const HypResource vcpu = {kVcpu, 0, 0, 1, 0, 7, 0, 960, 0, 0};
      memcpy(reply, &count, sizeof count);
      memcpy(reply + sizeof count, &vcpu, sizeof vcpu);
      replyBytes = sizeof reply;
      break;
    }
    case kVmStop:
    case kVmReset:
      for (Machine *m = rm.machines; m; m = m->next)
        if (m->vmid == (word(0) & 0xffff)) m->setStatus(message == kVmStop ? kExited : kReset);   // its notification
      break;
    case kVmDeallocVmid:
      assert(fake.vmids.erase(uint16_t(word(0))));
      break;
    default:
      abort();
  }
  if (lost) return kIOReturnIPCError;   // done, and not told
  assert(answerBytes <= replyBytes);
  if (answer) memcpy(answer, reply, answerBytes);
  return kIOReturnSuccess;
}

// ----------------------------------------------------------------------------------------------------------------------- helpers
namespace {

uint32_t pinned;

void beginNamed(const char *test)
{
  puts(test);
  fflush(stdout);
  state.reset();
  fake.reset();
  pinned = 0;
}

#define begin() beginNamed(__func__)

// One page of every `period` pages is in use by somebody else: what is free comes in runs of `at` pages, and `period - at - 1`.
void fragment(uint32_t period, uint32_t at, uint32_t from = 0)
{
  for (uint32_t i = from + at; i < kPages; i += period) {
    assert(!state.used[i]);
    state.used[i] = true;
    ++pinned;
  }
}

// With blocks of this size free, and nothing bigger: holes of `block` and one page less between the pages in use.
void holes(uint64_t block, uint32_t from = 0) { fragment(uint32_t(2 * (block >> 12)), uint32_t(block >> 12), from); }

// What Sm8750GunyahClient::create() and begin() do with a machine.
IOReturn create(Machine &m, uint64_t bytes)
{
  IOReturn rc = m.ram.allocate(bytes);
  if (rc == kIOReturnSuccess) rc = m.ram.map(nullptr, 0x100000000);
  if (rc != kIOReturnSuccess) m.takeDown();
  return rc;
}

IOReturn start(Machine &m)
{
  IOReturn rc = m.image.allocate(SM8750_GUNYAH_CHUNK);
  if (rc != kIOReturnSuccess) {
    m.image.free();
    m.image = {};
    return rc;
  }
  rc = m.boot(0x1000, 0x1000);
  if (rc != kIOReturnSuccess) m.takeDown();
  return rc;
}

uint32_t freePages() { return state.freePages(); }

// Nothing is left of a machine that is down: its pages are free, or the RM has them and XNU has not let go of them; the RM has no
// handle that is not kept on purpose; and the kernel has no allocation of it.
void gone(bool back)
{
  assert(state.heap.empty() && !state.descriptors);
  assert(!state.retained);
  assert(fake.vmids.empty());
  if (back) {
    assert(fake.parcels.empty() && fake.orphans.empty() && !state.entries);
    assert(freePages() == kPages - pinned);
  } else {
    assert((!fake.parcels.empty() || !fake.orphans.empty()) && state.entries);
    assert(freePages() <= kPages - pinned - fake.pages());   // the RM's pages are not free, whatever else is not
    assert(state.log.find("the RM kept memory") != std::string::npos);
  }
}

// What the ladder did: a block is smaller than the one before only after that was refused, and then never bigger again.
void ladder()
{
  for (size_t i = 1; i < state.requests.size(); ++i) {
    assert(state.requests[i].first <= state.requests[i - 1].first);
    assert((state.requests[i].first < state.requests[i - 1].first) == !state.requests[i - 1].second);
  }
}

void runsOf(const Machine &m, uint64_t expected)
{
  uint64_t bytes = 0;
  for (uint32_t i = 0; i < m.ram.count; ++i) bytes += m.ram.runs[i].bytes;
  assert(bytes == m.ram.bytes && m.ram.count == expected);
}

// -------------------------------------------------------------------------------------------------------------------------- tests

// Memory that is free in big pieces comes in them, and is one run when they lie together.
void bigBlocksFirst()
{
  begin();
  Machine m = {};
  assert(create(m, 8 * MiB) == kIOReturnSuccess);
  assert(state.requests.size() == 4 && state.requests[3].first == 2 * MiB && state.requests[3].second);
  runsOf(m, 1);
  assert(m.takeDown());
  gone(true);
}

// What is free is a big piece and then only small ones: the big piece goes first, whatever comes after.
void bigThenSmall()
{
  begin();
  Machine m = {};
  holes(64 * KiB, kPages / 2);
  assert(create(m, 144 * MiB) == kIOReturnSuccess);
  for (int i = 0; i < 64; ++i) assert(state.requests[i].first == 2 * MiB && state.requests[i].second);
  assert(m.ram.runs[0].bytes >= 128 * MiB);   // the first hole lies right after them
  ladder();
  assert(m.takeDown());
  gone(true);
}

// The blocks of 64 KiB are gone, and what is free comes in 32 KiB, then in 16 KiB: every size down from 2 MiB is asked for once, and
// each block after it is of the size that was last met.
void smallBlocks(uint64_t block, uint64_t bytes)
{
  begin();
  Machine m = {};
  holes(block);
  assert(create(m, bytes) == kIOReturnSuccess);
  ladder();
  size_t refused = 0;
  for (uint64_t size = 2 * MiB; size > block; size /= 2, ++refused)
    assert(state.requests[refused].first == size && !state.requests[refused].second);
  assert(state.requests.size() == refused + bytes / block);
  for (size_t i = refused; i < state.requests.size(); ++i) assert(state.requests[i] == std::make_pair(block, true));
  runsOf(m, bytes / block);
  assert(m.takeDown());
  gone(true);
}

// More than the holes of 32 KiB have: the rest is of 16 KiB, which the leftovers of the holes have.
void bothSizes()
{
  begin();
  Machine m = {};
  holes(32 * KiB);
  const uint64_t big = uint64_t(kPages / 16) * 32 * KiB;   // all the holes of 32 KiB
  assert(create(m, big + 12 * MiB) == kIOReturnSuccess);
  ladder();
  runsOf(m, big / (32 * KiB) + 12 * MiB / (16 * KiB));
  assert(m.takeDown());
  gone(true);
}

// More than there is of it, in holes of this size or none: the machine does not come up, and every page that it had taken is free.
void outOfMemory(uint64_t block, uint64_t bytes)
{
  begin();
  Machine m = {};
  if (block) holes(block);
  assert(create(m, bytes) == kIOReturnNoMemory);
  assert(!m.ram.bytes && freePages() == kPages - pinned);   // takeDown() has run
  gone(true);
}

void creatingFails()
{
  begin();
  Machine m = {};
  state.makeEntryResult = 5;
  assert(create(m, 4 * MiB) == kIOReturnNoMemory);
  gone(true);

  begin();
  m = {};
  state.wireResult = 5;
  assert(create(m, 4 * MiB) == kIOReturnNoResources);
  gone(true);

  begin();
  m = {};
  state.descriptorFails = true;
  assert(create(m, 4 * MiB) == kIOReturnNoMemory);
  gone(true);

  begin();
  m = {};
  state.mapResult = 5;
  assert(create(m, 4 * MiB) == kIOReturnVMError);
  gone(true);
}

// The image has no room: the RAM is still there for the client to free.
void imageFails()
{
  begin();
  Machine m = {};
  assert(create(m, 256 * MiB) == kIOReturnSuccess);
  assert(start(m) == kIOReturnNoMemory && !m.image.bytes && !m.image.runs && !m.image.entry);
  assert(m.takeDown());
  gone(true);
}

void runs(uint64_t block)
{
  // A machine whose memory is in runs of one size, each with a page in use between it and the next: the most runs that it can have.
  begin();
  Machine m = {};
  holes(block);
  const uint64_t ram = 36 * MiB;
  assert(create(m, ram) == kIOReturnSuccess);
  runsOf(m, ram / block);
  assert(m.ram.count > kMaxMemEntries || block > 64 * KiB);
  // It boots, and everything that it took is back when it is down.
  assert(start(m) == kIOReturnSuccess);
  assert(fake.parcels.size() == 2 && fake.runs() == m.ram.count + m.image.count);
  assert(m.takeDown());
  gone(true);
}

// The RM's heap holds this many runs of all parcels. It is full, and a request is refused for it: where, in the first request of a
// parcel or in one that appends, or whether the RM forgets the parcel or keeps it open, the machine does not come up, and the pages
// that the RM can give back are free.
void limited(uint64_t block, uint32_t room, bool forgets)
{
  begin();
  Machine m = {};
  holes(block);
  assert(create(m, 36 * MiB) == kIOReturnSuccess);
  assert(m.image.allocate(SM8750_GUNYAH_CHUNK) == kIOReturnSuccess);
  const uint32_t needed = m.ram.count + m.image.count, imageRuns = m.image.count;
  const uint32_t first = m.ram.count < kMaxMemEntries ? m.ram.count : kMaxMemEntries;
  m.image.free();
  m.image = {};
  fake.maxRuns = needed - room;
  fake.forgetsParcelOnRefusal = forgets;
  const IOReturn rc = start(m);
  assert(rc == kIOReturnIOError);
  assert(!m.ram.bytes && !m.vmid);   // the machine is down
  // A parcel that the RM forgot cannot be reclaimed: the RM has its pages, and XNU must not. Only a parcel that has a request that
  // appends to it, and is refused, is forgotten with what it held.
  gone(!(forgets && fake.maxRuns >= imageRuns + first));
}

void limitReached(uint64_t block)
{
  // Exactly as many runs as the heap holds: it comes up.
  begin();
  Machine m = {};
  holes(block);
  assert(create(m, 36 * MiB) == kIOReturnSuccess);
  assert(m.image.allocate(SM8750_GUNYAH_CHUNK) == kIOReturnSuccess);
  fake.maxRuns = m.ram.count + m.image.count;
  m.image.free();
  m.image = {};
  assert(start(m) == kIOReturnSuccess);
  assert(m.takeDown());
  gone(true);
  // And a machine after it, in the memory that it gave back.
  Machine next = {};
  assert(create(next, 36 * MiB) == kIOReturnSuccess);
  assert(next.takeDown());
  gone(true);
}

void vmRefused(uint32_t message)
{
  begin();
  Machine m = {};
  assert(create(m, 4 * MiB) == kIOReturnSuccess);
  fake.faults.push_back({message, 1, false});
  assert(start(m) == kIOReturnIOError);
  gone(true);
}

void lostReply()
{
  // The RAM was taken, and the handle that says so is not known: the RM keeps it, and XNU leaves it be.
  begin();
  Machine m = {};
  assert(create(m, 4 * MiB) == kIOReturnSuccess);
  fake.faults.push_back({kMemShare, 1, true});
  assert(start(m) == kIOReturnIPCError);
  gone(false);
  assert(fake.parcels.size() == 1 && freePages() == kPages - 4 * MiB / 4096);
}

void reclaimRefused()
{
  begin();
  Machine m = {};
  assert(create(m, 4 * MiB) == kIOReturnSuccess);
  assert(start(m) == kIOReturnSuccess);
  fake.refusesReclaim = true;
  assert(!m.takeDown());
  gone(false);
  assert(fake.parcels.size() == 2 && freePages() == kPages - pinned - fake.pages());
}

void lifeCycle()
{
  begin();
  Machine m = {};
  assert(create(m, 4 * MiB) == kIOReturnSuccess);
  assert(start(m) == kIOReturnSuccess && m.status == kRunning && m.vcpuCount == 1);
  assert(m.takeDown());
  gone(true);
}

}  // namespace

int main()
{
  bigBlocksFirst();
  bigThenSmall();
  outOfMemory(0, 258 * MiB);
  smallBlocks(32 * KiB, 20 * MiB);
  smallBlocks(16 * KiB, 20 * MiB);
  smallBlocks(16 * KiB, 128 * MiB);   // all of the holes: as many runs as there is room for
  bothSizes();
  outOfMemory(16 * KiB, 130 * MiB);
  creatingFails();
  imageFails();
  vmRefused(kVmAllocVmid);
  vmRefused(kVmConfigImage);
  vmRefused(kVmInit);
  vmRefused(kVmStart);
  vmRefused(kMemLend);
  lostReply();
  reclaimRefused();
  lifeCycle();
  for (uint64_t block : {64 * KiB, 32 * KiB, 16 * KiB}) {
    runs(block);
    limitReached(block);
    for (bool forgets : {false, true})
      for (uint32_t room : {1u, 2u, 40u, 600u}) limited(block, room, forgets);
  }
  state.reset();   // of what an RM kept, on purpose
  puts("gunyah-memory: all good");
}
