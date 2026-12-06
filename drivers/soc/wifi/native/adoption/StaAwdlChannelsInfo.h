// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exact 26C5035r apple80211_channels_info (0x2720 B) SoA builder for 207 CHANNELS_INFO (--sta-awdl-claim).
//
// Fixes the stride bug in PianoWifi/WifiApple80211.h::fillChannelsInfo (which wrote channel[i] at
// 0x32e + i * 0x190 instead of 0x32e + i, leaving channel[1..21] == 0 and trashing subsequent SoA arrays).
// Verified against 26C5035r IO80211AWDLPeerManager::isValidChannel (0xfffffe000a524cd4):
//   +0x0000: uint32_t version = 1
//   +0x000c: uint16_t numChanSpecs (max 400)
//   +0x000e: uint16_t chanSpec[400]       (stride 2)
//   +0x032e: uint8_t  chanNum[400]        (stride 1)
//   +0x04be: uint8_t  indoorRestricted[400] (outFlags |= 0x04)
//   +0x064e: uint8_t  radarDFS[400]       (outFlags |= 0x01)
//   +0x07de: uint8_t  passive[400]        (outFlags |= 0x02)
//   +0x096e: uint8_t  support40MHz[400]   (outFlags |= 0x08)
//   +0x0afe: uint8_t  support80MHz[400]   (outFlags |= 0x10)
//   +0x0c90: uint32_t perChan[400]        (stride 4)
//   +0x12d0: uint32_t chanBitmap[400]     (stride 4; bit 0x100 = CLM restricted, must be 0)
//   +0x1910: uint8_t  support160MHz[400]  (outFlags |= 0x20)
//   +0x1aa0: uint8_t  is6GHz[400]         (must be 0 for valid 5 GHz channels)
//
// Zero static __DATA: all constants are constexpr/stack-local.
#pragma once

#include <IOKit/IOReturn.h>
#include <stddef.h>
#include <stdint.h>

namespace erhai_sta_awdl_channels_info {

constexpr size_t kStructBytes = 0x2720;
constexpr size_t kMaxChannels = 400;

constexpr size_t kOffVersion = 0x0000;
constexpr size_t kOffCount = 0x000c;
constexpr size_t kOffChanSpec = 0x000e;
constexpr size_t kOffChanNum = 0x032e;
constexpr size_t kOffIndoor = 0x04be;
constexpr size_t kOffRadarDfs = 0x064e;
constexpr size_t kOffPassive = 0x07de;
constexpr size_t kOffSupport40 = 0x096e;
constexpr size_t kOffSupport80 = 0x0afe;
constexpr size_t kOffPerChan = 0x0c90;
constexpr size_t kOffChanBitmap = 0x12d0;
constexpr size_t kOffSupport160 = 0x1910;
constexpr size_t kOffIs6GHz = 0x1aa0;

// Proven 22 active non-DFS FCC channels (identical to SUPPORTED_CHANNELS / 449 WCL_CHANNELS_INFO):
// 2.4 GHz: 1..13; 5 GHz UNII-1 + UNII-3: 36, 40, 44, 48, 149, 153, 157, 161, 165.
constexpr uint8_t kActiveChannels[22] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
    36, 40, 44, 48, 149, 153, 157, 161, 165,
};
constexpr uint16_t kActiveCount = sizeof(kActiveChannels);

static_assert(kOffChanSpec + kMaxChannels * 2 == kOffChanNum);
static_assert(kOffChanNum + kMaxChannels == kOffIndoor);
static_assert(kOffIndoor + kMaxChannels == kOffRadarDfs);
static_assert(kOffRadarDfs + kMaxChannels == kOffPassive);
static_assert(kOffPassive + kMaxChannels == kOffSupport40);
static_assert(kOffSupport40 + kMaxChannels == kOffSupport80);
static_assert(kOffIs6GHz + kMaxChannels <= kStructBytes);

inline uint16_t encodeChanSpec(uint8_t ch)
{
  // Broadcom/Apple chanspec: 2.4 GHz 20 MHz = 0x1000 | ch; 5 GHz 20 MHz = 0xd000 | ch.
  return static_cast<uint16_t>((ch <= 14 ? 0x1000u : 0xd000u) | ch);
}

inline bool supportsWide5GHz(uint8_t ch)
{
  // UNII-1 (36-48) and UNII-3 80 MHz block (149-161) support 40/80 MHz; ch 165 is 20 MHz only.
  return (ch >= 36 && ch <= 48) || (ch >= 149 && ch <= 161);
}

inline IOReturn fill(uint8_t *out, size_t capacity)
{
  if (!out || capacity < kStructBytes) return kIOReturnBadArgument;
  __builtin_memset(out, 0, kStructBytes);

  const uint32_t version = 1;
  __builtin_memcpy(out + kOffVersion, &version, sizeof version);
  const uint16_t count = kActiveCount;
  __builtin_memcpy(out + kOffCount, &count, sizeof count);

  for (size_t i = 0; i < kActiveCount; ++i) {
    const uint8_t ch = kActiveChannels[i];
    const uint16_t spec = encodeChanSpec(ch);
    __builtin_memcpy(out + kOffChanSpec + i * sizeof(uint16_t), &spec, sizeof spec);
    out[kOffChanNum + i] = ch;
    // indoorRestricted = 0, radarDFS = 0, passive = 0, perChan = 0, chanBitmap = 0, is6GHz = 0.
    if (supportsWide5GHz(ch)) {
      out[kOffSupport40 + i] = 1;
      out[kOffSupport80 + i] = 1;
    }
  }
  return kIOReturnSuccess;
}

}  // namespace erhai_sta_awdl_channels_info
