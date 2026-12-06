// SPDX-License-Identifier: BSD-2-Clause-Patent
// CHANNEL (4) and SUPPORTED_CHANNELS (27) for the native IO80211InfraProtocol leaf, from PianoWifi's own data only.
//   CHANNEL: the associated channel from the supplicant snapshot; nothing while not associated (NotReady).
//   SUPPORTED_CHANNELS: the channels this station scans (PianoWifi kChannelFreqs, 2.4 GHz 1-13 and the 5 GHz non-radar
//   ones), 20 MHz and active, the same list the compat Apple80211 front end already answers. No DFS/wide-channel claims.
// Layouts are the stock 26C5035r copy lengths: 16 bytes for CHANNEL, 4824 for SUPPORTED_CHANNELS (count at 4, entries
// from 8, stride 12).
#pragma once

#include <IOKit/IOReturn.h>
#include <stdint.h>
#include "WifiApple80211.h"
#include "WifiAssocSnapshot.h"

namespace erhai_sta_channels {

namespace pw = pianowifi::a80211;
constexpr uint32_t kChannelBytes = 16;
constexpr uint32_t kSupportedBytes = 4824;
constexpr uint32_t kSupportedMax = (kSupportedBytes - 8) / 12;
static_assert(sizeof(pw::ChannelAnswer) == kChannelBytes && sizeof(pw::Channel) == 12);
static_assert(pw::kChannelCount <= kSupportedMax);

using Reader = int (*)(struct piano_wifi_assoc_snapshot *);

inline IOReturn channel(void *out, Reader read)
{
  if (!out) return kIOReturnBadArgument;
  struct piano_wifi_assoc_snapshot s = {};
  if (!read || read(&s) != 0 || s.version != PIANO_WIFI_ASSOC_SNAPSHOT_VERSION) return kIOReturnNotReady;
  if (!s.associated || !s.frequency_mhz) return kIOReturnNotReady;
  pw::ChannelAnswer answer = {};
  answer.version = 1;
  pw::fillChannel(answer.channel, s.frequency_mhz, s.channel);
  __builtin_memcpy(out, &answer, sizeof answer);
  return kIOReturnSuccess;
}

inline IOReturn supported(void *out)
{
  if (!out) return kIOReturnBadArgument;
  auto *bytes = static_cast<uint8_t *>(out);
  const uint32_t head[2] = {1, pw::kChannelCount};
  __builtin_memcpy(bytes, head, sizeof head);
  for (uint32_t i = 0; i < pw::kChannelCount; ++i) {
    pw::Channel c = {};
    pw::fillChannel(c, pw::kChannelFreqs[i], 0);
    c.flags |= pw::kChanActive;
    __builtin_memcpy(bytes + 8 + 12 * i, &c, sizeof c);
  }
  return kIOReturnSuccess;
}

}  // namespace erhai_sta_channels
