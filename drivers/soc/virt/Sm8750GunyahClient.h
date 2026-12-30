// SPDX-License-Identifier: BSD-2-Clause-Patent
// The user client of Sm8750Gunyah. One connection is one virtual machine; closing it, also by the death of the process, stops the
// machine and takes its memory back. Root only.
#pragma once
#include <stdint.h>

#define SM8750_GUNYAH_SERVICE "Sm8750Gunyah"
#define SM8750_GUNYAH_CHUNK (2ull << 20)       // guest memory and the shared region are multiples of this
#define SM8750_GUNYAH_SHARED (4ull << 20)      // the size of the shared region that the driver keeps ready
#define SM8750_GUNYAH_SHARED_LABEL 0x53484d31u // its qcom,label in the guest's device tree: "SHM1", as UniXNU-Gunyah

enum {
  // in: guest memory bytes, shared region bytes
  kSm8750GunyahCreate,
  // in: offset in guest memory; structure in: the bytes. Before start.
  kSm8750GunyahLoad,
  // in: device tree offset, bytes it may grow to in place; out: vCPUs
  kSm8750GunyahStart,
  // in: vCPU, the answer to the last event; out: event, address, width, value. Returns when the vCPU needs the caller.
  kSm8750GunyahRun,
  // in: label of a doorbell in the guest's device tree
  kSm8750GunyahRing,
  // Wakes every vCPU thread with kSm8750GunyahEventExit, waits for them, and takes the machine down.
  kSm8750GunyahStop,
  kSm8750GunyahMethods,
};

enum {
  kSm8750GunyahEventNone,   // run again, with the value of this one: an answer that the hypervisor has not taken yet
  kSm8750GunyahEventRead,
  kSm8750GunyahEventWrite,
  kSm8750GunyahEventExit,   // the machine is down
};

enum { kSm8750GunyahMemoryShared };
