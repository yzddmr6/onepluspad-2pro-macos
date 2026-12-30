// SPDX-License-Identifier: BSD-2-Clause-Patent
// One virtual machine: its memory, vCPUs and doorbells, and its life cycle after vm_mgr.c of linux-sm8750 e870203,
// drivers/virt/gunyah.
#pragma once
#include <IOKit/IOBufferMemoryDescriptor.h>

#include "GunyahRm.h"

struct vm_page;

namespace gunyah {

struct Vcpu {
  uint64_t cap;
  Line *line;
};
struct Bell {
  uint64_t cap;
  uint32_t label;
};

// The physically contiguous runs of a region. The RM maps them one after the other in the guest.
struct Runs {
  MemEntry *list;
  uint32_t count, room;
  bool make(uint64_t most) { room = uint32_t(most); return (list = IONew(MemEntry, room)); }
  void add(uint64_t pa, uint64_t bytes)
  {
    if (count && list[count - 1].base + list[count - 1].bytes == pa) list[count - 1].bytes += bytes;
    else list[count++] = {pa, bytes};
  }
};

struct Machine {
  static constexpr unsigned kVcpus = 8, kBells = 8;   // as many vCPUs as the SM8750 has CPUs; a bell for each device
  Machine *next;
  volatile uint8_t status;
  uint16_t vmid;
  struct vm_page **blocks;
  uint32_t blockCount;
  IOMemoryDescriptor *guest;   // all of them, in the guest's order
  uint64_t reserved[2];        // of each region, counted in reservedBytes
  Runs runs[2];
  IOBufferMemoryDescriptor *shared;
  uint32_t handles[2];
  bool handed[2];
  Vcpu vcpus[kVcpus];
  Bell bells[kBells];
  unsigned vcpuCount, bellCount;

  IOReturn allocate(uint64_t bytes, uint64_t sharedBytes);
  IOReturn give(unsigned which);
  IOReturn boot(uint64_t dtbOffset, uint64_t dtbBytes);
  IOReturn resources();
  void setStatus(uint8_t value);
  uint8_t waitWhile(uint8_t value);
  bool takeDown();
};

// Kept from the driver's start on: see GunyahMachine.cpp.
extern IOBufferMemoryDescriptor *keptShared;
IOBufferMemoryDescriptor *makeShared(uint64_t bytes);

}  // namespace gunyah
