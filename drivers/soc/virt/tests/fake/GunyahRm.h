// SPDX-License-Identifier: BSD-2-Clause-Patent
// The resource manager (RM) connection, for a host program: GunyahMachine.cpp asks it what it asks the real one, and memory_host.cpp
// answers. Stands in for drivers/soc/virt/GunyahRm.h, whose hypercalls are arm64 only.
#pragma once
#include <IOKit/IOMemoryDescriptor.h>

#include "GunyahAbi.h"

namespace gunyah {

struct Line {
  uint32_t intid;
  bool used;
  unsigned kicks;
  void kick() { ++kicks; }
};

struct Machine;

struct Rm {
  uint16_t self;
  IOLock *state;
  Machine *machines;

  IOReturn transact(uint32_t message, const void *payload, size_t bytes, void *answer = nullptr, size_t answerBytes = 0);
  Line *line(uint32_t virq);
};
extern Rm rm;

}  // namespace gunyah

inline void armcpu_spi_set_enabled(uint32_t, bool) {}
