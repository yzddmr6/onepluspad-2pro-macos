// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdint.h>

// Apple80211's stock type 94 buffer. The stock dispatch validates its
// 32-byte size before it calls IO80211InfraProtocol::setVIRTUAL_IF_CREATE.
struct apple80211_virt_if_create_data {
  uint32_t version;
  uint8_t mac[6];
  uint16_t reserved;
  uint32_t role;
  uint8_t bsdName[16];
};
static_assert(sizeof(apple80211_virt_if_create_data) == 32);

namespace erhai_awdl {

enum class CreateResult { Invalid, Unsupported, Scheduled, Unavailable };

inline uint64_t managementRequest(const uint8_t *mac)
{
  uint64_t packed = 0;
  if (!mac) return 0;
  for (unsigned i = 0; i < 6; ++i) packed |= uint64_t(mac[i]) << (8 * i);
  if (packed && (mac[0] & 3u) != 2u) return 0;
  return packed | (uint64_t(1) << 48);
}

template <typename Schedule>
CreateResult requestVirtualInterface(const apple80211_virt_if_create_data *request, Schedule schedule)
{
  if (!request || request->version != 1) return CreateResult::Invalid;
  constexpr uint32_t awdlRole = 6;
  if (request->role != awdlRole) return CreateResult::Unsupported;
  const uint64_t packed = managementRequest(request->mac);
  if (!packed) return CreateResult::Invalid;
  return schedule(packed) ? CreateResult::Scheduled : CreateResult::Unavailable;
}

}  // namespace erhai_awdl

// Internal WCN kernel bridge. Acceptance means the worker has been queued
// to perform one bounded maintenance operation. It guarantees no AWDL ifnet.
extern "C" bool piano_wifi_apple_awdl_prepare_management_vdev(uint64_t request);
