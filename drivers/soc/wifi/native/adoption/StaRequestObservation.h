// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <IOKit/IOReturn.h>
#include <stdint.h>
#if defined(ERHAI_STA_ANSWERS)
#include "StaAnswers.h"
#endif

namespace erhai_sta_request_observation {

struct GetterCounts {
  uint32_t entered, succeeded, notReady;
};

struct Counters {
  uint32_t starts;
  uint32_t gateEntered, gateRejected, gateAllowedPower, gateAllowedOpMode;
  uint32_t rejectedCapabilities, rejectedState, rejectedOpMode;
  uint32_t rejectedDriverVersion, rejectedHardwareVersion, rejectedCountry, rejectedVirtualCreate;
  GetterCounts startupPower, power, opMode;
#if defined(ERHAI_STA_VERSION_INFO)
  GetterCounts driverVersion, hardwareVersion;
#endif
#if defined(ERHAI_STA_ANSWERS)
  GetterCounts capabilities, country;
  erhai_sta_answers::CommandTally rejectedTally;
#endif
#if defined(ERHAI_STA_STOCK_DEFAULTS)
  erhai_sta_answers::CommandTally allowedTally;
#endif
};

// Aggregate for this loaded experiment module. Starts identifies restarts or
// multiple controller instances without storing caller or interface identity.
extern Counters counters;

inline void bump(uint32_t &count) { __atomic_fetch_add(&count, 1u, __ATOMIC_RELAXED); }
inline uint32_t sample(const uint32_t &count) { return __atomic_load_n(&count, __ATOMIC_RELAXED); }

inline bool observeGate(int command, bool rejected)
{
  bump(counters.gateEntered);
#if defined(ERHAI_STA_STOCK_DEFAULTS)
  if (!rejected) erhai_sta_answers::recordRejected(counters.allowedTally, command);  // same tally, allowed numbers
#endif
  if (rejected) {
    bump(counters.gateRejected);
#if defined(ERHAI_STA_ANSWERS)
    erhai_sta_answers::recordRejected(counters.rejectedTally, command);
#endif
    // Fixed Apple80211 command classes, independent of request direction.
    switch (command) {
    case 12: bump(counters.rejectedCapabilities); break;
    case 13: bump(counters.rejectedState); break;
    case 15: bump(counters.rejectedOpMode); break;
    case 43: bump(counters.rejectedDriverVersion); break;
    case 44: bump(counters.rejectedHardwareVersion); break;
    case 51: bump(counters.rejectedCountry); break;
    case 94: bump(counters.rejectedVirtualCreate); break;
    }
  } else if (command == 19) {
    bump(counters.gateAllowedPower);
  } else if (command == 15) {
    bump(counters.gateAllowedOpMode);
  }
  return rejected;
}

template <typename Reader>
IOReturn observeRead(GetterCounts &counts, Reader read)
{
  bump(counts.entered);
  const IOReturn result = read();
  if (result == kIOReturnSuccess) bump(counts.succeeded);
  else if (result == kIOReturnNotReady) bump(counts.notReady);
  return result;
}

}  // namespace erhai_sta_request_observation
