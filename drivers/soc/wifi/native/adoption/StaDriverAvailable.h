// SPDX-License-Identifier: BSD-2-Clause-Patent
// WCL driver-available handshake and WCL device config queries for the native IO80211InfraProtocol leaf
// (--sta-driver-available):
//   - 359 getHW_ADDR (slot 524 / 0x1060, 12 B): apple80211_hw_mac_address
//   - 449 getWCL_CHANNELS_INFO (slot 543 / 0x10f8, 0xc86 B): apple80211ChannelInfo
//   - Event 55 APPLE80211_M_DRIVER_AVAILABLE (0x37, 0xf8 B): apple80211_driver_available_data
//   - Event 49 APPLE80211_M_RESET_INTERFACE (0x31, 4 B, value=1): firmware-loaded completion trigger
//
// All layouts verified against stock 26C5035r IO80211Family and airportd (offline disassembly, 2026-12-04):
//   - WCLConfigManager::loadHwMacAddr -> cmdIouc(359, get=1, len=12) -> WCLDeviceConfiguration::setHwMacAddr
//     copies uint32_t at +0x04 and uint16_t at +0x08 (6-byte station MAC).
//   - WCLConfigManager::loadChannelInfo -> cmdIouc(449, get=1, len=0xc86) -> copies 0xc86 bytes to ivars+0x04:
//       +0x000..+0xc7f: 400 x 8-byte entries (u16 AppleChannelSpec_t at +0, u8 primary ch at +6, u8 flags at +7)
//       +0xc80..+0xc81: u16 entry count (ivars+0xc84)
//       +0xc82..+0xc84: u8 cc[3] ISO country code (ivars+0xc86..0xc88, read by WCLDeviceConfiguration::getCountryCode)
//       +0xc85:         u8 pad
//     then runs WCLDeviceConfiguration::setValidChannelInfo() and clears [ivars+0x20]=0.
//     Writes directly into `out` (zero 3.2 KiB stack buffer on the WCL kernel thread).
//   - Event 55 (0xf8 B): IO80211ControllerMonitor::setDriverAvailable checks len==0xf8 and +0x08!=0;
//     WCLSystemStateManager::driverAvailableEventHandler checks len==0xf8, +0x08!=0, +0x10!=0xe0822803;
//     airportd _bsd_80211_event_callback reads +0x04 flags, +0x08 available, +0x10 reason, +0x14 subreason,
//     +0x1c UTF-8 reasonString.
//   - Event 49 (4 B, value=1): WCLSystemStateManager::resetInterfaceHandler fires SSM_EVENT_FW_LOADED ->
//     0x001a0003 (FW_LOAD_COMPLETE) -> WCLConfigManager::fwLoadCompleteNotificationHandler (GET 12, 359, 449).
//     MUST be posted from a non-workloop thread holding the IO80211WorkQueue gate via getWorkLoop()->runAction
//     because IO80211InfraInterface::resetInterface calls routeIoctlToWcl -> IO80211Glue::sendIOUCToWcl, which panics
//     unless workQueue->inGate() && !workQueue->onThread().
//
// Nothing here hardcodes a device MAC or invents a country code or DFS/wide-channel capability.
#pragma once

#include <IOKit/IOReturn.h>
#include <stddef.h>
#include <stdint.h>
#include "StaScan.h"

namespace erhai_sta_driver_available {

namespace pw = pianowifi::a80211;

constexpr uint32_t kCommandHwAddr = 359;
constexpr uint32_t kCommandWclChannelsInfo = 449;
// Verified in 26C5035r IO80211Family __ZL8setPOWER (+0x88..+0xa0):
//   infra->postMessage(1, nullptr, 0, true) (zero-byte payload, toWcl=true).
constexpr uint32_t kEventPowerChanged = 1;
constexpr uint32_t kEventResetInterface = 49;
constexpr uint32_t kEventDriverAvailable = 55;
constexpr uint32_t kEnumRepostMax = 4;
constexpr uint64_t kEnumMinIntervalNs = 500ull * 1000ull * 1000ull;  // 500 ms

constexpr uint32_t kHwMacAddrBytes = 12;
constexpr uint32_t kWclChannelEntriesMax = 400;
constexpr uint32_t kWclChannelsInfoBytes = 0xc86;
constexpr uint32_t kDriverAvailableBytes = 0xf8;
constexpr uint32_t kFwLoadedValue = 1;
constexpr uint32_t kReasonDriverReset = 0xe0822803u;

struct HwMacAddress {
  uint32_t version;
  uint8_t mac[6];
  uint8_t pad[2];
};
static_assert(sizeof(HwMacAddress) == kHwMacAddrBytes, "apple80211_hw_mac_address size (26C5035r)");
static_assert(offsetof(HwMacAddress, mac) == 4, "apple80211_hw_mac_address mac offset");

struct WclChannelEntry {
  uint16_t chanspec;
  uint8_t reserved[4];
  uint8_t channel;
  uint8_t flags;  // bit 1 = DFS (WCLDeviceConfiguration::isDFSChannel)
};
static_assert(sizeof(WclChannelEntry) == 8, "WCL channel entry stride");

struct WclChannelsInfo {
  WclChannelEntry entries[kWclChannelEntriesMax];
  uint16_t count;
  uint8_t cc[3];
  uint8_t pad;
};
static_assert(sizeof(WclChannelsInfo) == kWclChannelsInfoBytes, "apple80211ChannelInfo size (26C5035r)");
static_assert(offsetof(WclChannelsInfo, count) == 0xc80, "apple80211ChannelInfo count offset");
static_assert(offsetof(WclChannelsInfo, cc) == 0xc82, "apple80211ChannelInfo cc offset");

struct DriverAvailableData {
  uint32_t version;
  uint32_t flags;
  uint32_t available;
  uint32_t reserved;
  uint32_t reason;
  uint32_t subreason;
  uint32_t reserved2;
  char reasonString[kDriverAvailableBytes - 0x1c];
};
static_assert(sizeof(DriverAvailableData) == kDriverAvailableBytes, "apple80211_driver_available_data size (26C5035r)");
static_assert(offsetof(DriverAvailableData, flags) == 0x04 && offsetof(DriverAvailableData, available) == 0x08 &&
              offsetof(DriverAvailableData, reason) == 0x10 && offsetof(DriverAvailableData, subreason) == 0x14 &&
              offsetof(DriverAvailableData, reasonString) == 0x1c,
              "apple80211_driver_available_data field offsets");

using CountrySnapshot = int (*)(char *alpha2, uint32_t *validPhyMask);

inline IOReturn hwMacAddress(void *out, const uint8_t *mac)
{
  if (!out || !mac) return kIOReturnBadArgument;
  bool anyNonZero = false;
  for (int i = 0; i < 6; ++i) anyNonZero = anyNonZero || mac[i] != 0;
  if (!anyNonZero) return kIOReturnNotReady;
  HwMacAddress reply = {};
  reply.version = 1;
  for (int i = 0; i < 6; ++i) reply.mac[i] = mac[i];
  __builtin_memcpy(out, &reply, sizeof reply);
  return kIOReturnSuccess;
}

inline IOReturn wclChannelsInfo(void *out, CountrySnapshot snapshot, bool *countryFilled = nullptr)
{
  if (countryFilled) *countryFilled = false;
  if (!out) return kIOReturnBadArgument;
  __builtin_memset(out, 0, kWclChannelsInfoBytes);
  auto *bytes = static_cast<uint8_t *>(out);
  uint16_t count = 0;
  for (uint32_t i = 0; i < pw::kChannelCount && count < kWclChannelEntriesMax; ++i) {
    pw::Channel c = {};
    pw::fillChannel(c, pw::kChannelFreqs[i], 0);
    if (!c.channel) continue;
    uint8_t *entry = bytes + uint32_t(count++) * 8u;
    const uint16_t cs = erhai_sta_scan::channelSpec20MHz(c);
    entry[0] = uint8_t(cs & 0xffu);
    entry[1] = uint8_t(cs >> 8);
    entry[6] = uint8_t(c.channel);
    entry[7] = 0;  // active non-DFS 20 MHz only
  }
  bytes[0xc80] = uint8_t(count & 0xffu);
  bytes[0xc81] = uint8_t(count >> 8);
  if (snapshot) {
    char cc[3] = {};
    uint32_t mask = 0;
    if (snapshot(cc, &mask) == 0 && mask == 3 &&
        cc[0] >= 'A' && cc[0] <= 'Z' && cc[1] >= 'A' && cc[1] <= 'Z') {
      bytes[0xc82] = uint8_t(cc[0]);
      bytes[0xc83] = uint8_t(cc[1]);
      bytes[0xc84] = 0;
      if (countryFilled) *countryFilled = true;
    }
  }
  return kIOReturnSuccess;
}

inline void fillDriverAvailable(DriverAvailableData &out)
{
  __builtin_memset(&out, 0, sizeof out);
  out.version = 1;
  out.flags = 0;
  out.available = 1;
  out.reason = 0;
  out.subreason = 0;
}

// Bounded rate-limiter for idempotent Event 55 (+ Event 1) reposts on setINFRA_ENUMERATED (512).
struct EnumRepostGate {
  uint32_t lock;
  uint32_t count;
  uint64_t lastNs;

  bool tryAcquire(uint64_t nowNs, uint32_t maxReposts = kEnumRepostMax, uint64_t minIntervalNs = kEnumMinIntervalNs)
  {
    while (__atomic_exchange_n(&lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
    }
    bool acquired = false;
    if (count < maxReposts) {
      const uint64_t prevNs = lastNs;
      if (count == 0u || !(nowNs < prevNs || (nowNs - prevNs) < minIntervalNs)) {
        ++count;
        lastNs = nowNs;
        acquired = true;
      }
    }
    __atomic_store_n(&lock, 0u, __ATOMIC_RELEASE);
    return acquired;
  }
};

}  // namespace erhai_sta_driver_available
