// SPDX-License-Identifier: BSD-2-Clause-Patent
// RSSI (16), RATE (8), NSS (353) and CHANNELS_INFO (207) for the native IO80211InfraProtocol leaf, from PianoWifi only.
//   RSSI, RATE: the associated link from the supplicant snapshot (rssi_dbm, rate_mbps); NotReady while not associated.
//   NSS: NotReady while not associated. The negotiated stream count lives inside PianoWifi's station state and is not
//   exported, so an associated link answers Unsupported rather than a guessed number.
//   CHANNELS_INFO: PianoWifi's fillChannelsInfo, the same 22 active 20-MHz channels as SUPPORTED_CHANNELS; no DFS,
//   passive or wide-channel claims.
// Sizes are the stock 26C5035r copy lengths of the APIUserClient handlers: RSSI 52, RATE 24, NSS 8, CHANNELS_INFO 0x2720.
#pragma once

#include <IOKit/IOReturn.h>
#include <stdint.h>
#include "WifiApple80211.h"
#include "WifiAssocSnapshot.h"
#if defined(ERHAI_STA_AWDL_CLAIM)
#include "StaAwdlChannelsInfo.h"
#endif

namespace erhai_sta_link {

namespace pw = pianowifi::a80211;
constexpr uint32_t kRssiBytes = 52, kRateBytes = 24, kNssBytes = 8, kChannelsInfoBytes = 0x2720;

struct Rate {
  uint32_t version, radios, rate[4];
};
struct Nss {
  uint32_t version, nss;
};
static_assert(sizeof(pw::Rssi) == kRssiBytes && sizeof(Rate) == kRateBytes && sizeof(Nss) == kNssBytes);
static_assert(pw::kChannelsInfoBytes == kChannelsInfoBytes);

using Reader = int (*)(struct piano_wifi_assoc_snapshot *);

// The associated snapshot, or false.
inline bool associated(Reader read, struct piano_wifi_assoc_snapshot &s)
{
  s = {};
  if (!read || read(&s) != 0 || s.version != PIANO_WIFI_ASSOC_SNAPSHOT_VERSION) return false;
  return s.associated != 0;
}

inline IOReturn rssi(void *out, Reader read)
{
  if (!out) return kIOReturnBadArgument;
  struct piano_wifi_assoc_snapshot s;
  if (!associated(read, s)) return kIOReturnNotReady;
  pw::Rssi r = {};
  r.version = 1;
  r.radios = 1;
  r.unit = 0;  // dBm
  for (int i = 0; i < 4; ++i) r.chain[i] = r.extChain[i] = s.rssi_dbm;
  r.aggregate = r.extAggregate = s.rssi_dbm;
  __builtin_memcpy(out, &r, sizeof r);
  return kIOReturnSuccess;
}

inline IOReturn rate(void *out, Reader read)
{
  if (!out) return kIOReturnBadArgument;
  struct piano_wifi_assoc_snapshot s;
  if (!associated(read, s) || !s.rate_mbps) return kIOReturnNotReady;
  Rate r = {};
  r.version = 1;
  r.radios = 1;
  r.rate[0] = s.rate_mbps;
  __builtin_memcpy(out, &r, sizeof r);
  return kIOReturnSuccess;
}

inline IOReturn nss(void *out, Reader read)
{
  if (!out) return kIOReturnBadArgument;
  struct piano_wifi_assoc_snapshot s;
  if (!associated(read, s)) return kIOReturnNotReady;
  return kIOReturnUnsupported;
}

inline IOReturn channelsInfo(void *out)
{
  if (!out) return kIOReturnBadArgument;
#if defined(ERHAI_STA_AWDL_CLAIM)
  return erhai_sta_awdl_channels_info::fill(static_cast<uint8_t *>(out), kChannelsInfoBytes);
#else
  return pw::fillChannelsInfo(static_cast<uint8_t *>(out), kChannelsInfoBytes) == kChannelsInfoBytes ? kIOReturnSuccess
                                                                                                      : kIOReturnInternalError;
#endif
}

}  // namespace erhai_sta_link
