// SPDX-License-Identifier: BSD-2-Clause-Patent
// WCL scan for the native IO80211InfraProtocol leaf: the pure part (one APPLE80211_M_WCL_SCAN_RESULT record from one
// network of PianoWifi's scan list). Kernel glue lives in NativeScan.inc.
//
// Stock 26C5035r (offline disassembly, 2026-12-03):
//   SCAN_REQ (10) -> IO80211SkywalkInterface::routeIoctlToWcl -> WCLScanManager -> setWCL_SCAN_REQ (441, slot 0x1360,
//   a 0x1550-byte apple80211ScanRequest). The driver answers with events through IO80211InfraInterface::postMessage:
//     201 APPLE80211_M_WCL_SCAN_RESULT -> WCLMngFrameRouter::scanResultEventHandler: a 0x44-byte BeaconMetaData, then the
//         information elements; total 0x44..0x844 (IO80211BSSBeacon::allocateIEListBufferAndCopy takes +0x00 bytes).
//     237 APPLE80211_M_WCL_SCAN_DONE -> WCLScanManager::scanDoneEventHandler: exactly 4 bytes.
//   BeaconMetaData, as IO80211BSSBeacon::setBeaconDataFromMsg reads it (named by the setters/getters it feeds):
//     +0x00 u32 IE bytes          +0x04 u16 AppleChannelSpec_t (toScanResult -> ChanSpecConvToApple80211Channel;
//                                       20 MHz encoding per fillLegacy20MHzChanSpec: 0x1000|ch for 2.4G, 0xd000|ch for 5G)
//     +0x06 SSID[32]              +0x26 u8 SSID length          +0x27 u8 channel (getChannel)
//     +0x29 BSSID[6] (setAddress) +0x30 s32 RSSI (isNewBssBetter)
//     +0x34 u16 noise (flag bit 12)   +0x38 u16 beacon period   +0x3a u16 capabilities
//     +0x40 u32 flags: bits 1 and 2 together make it take the SSID above.
// Everything written comes from PianoWifi's list (the last real scan): SSID, BSSID, channel, RSSI, capability, beacon
// interval, rates and the RSN element. No noise is reported (flag bit 12 stays clear): the list has no measurement. The list keeps no frame, so the elements are the ones pianowifi::a80211::
// buildElements rebuilds (SSID, rates, DS parameter set, extended rates, RSN); nothing is added that the list lacks.
#pragma once

#include <stdint.h>
#include "WifiApple80211.h"

namespace erhai_sta_scan {

namespace pw = pianowifi::a80211;
constexpr uint32_t kEventScanResult = 201, kEventScanDone = 237, kCommandWclScanReq = 441;
constexpr uint32_t kMetaBytes = 0x44, kElementsMax = 0x800, kRecordMax = kMetaBytes + kElementsMax;
constexpr uint32_t kFlagSsid = 0x2 | 0x4;
// 26C5035r AppleChannelSpec_t (ChanSpecConvToApple80211Channel / WCLDeviceConfiguration::fillLegacy20MHzChanSpec):
// bits 14..15 band (0 = 2.4 GHz, 3 = 5 GHz), bits 11..13 width (2 = 20 MHz -> 0x1000), bits 0..7 primary channel.
constexpr uint16_t kChanSpec20MHz = 0x1000u;
constexpr uint16_t kChanSpecBand5G = 0xc000u;

inline uint16_t channelSpec20MHz(const pw::Channel &c)
{
  const uint16_t band = (c.flags & pw::kChan5GHz) ? kChanSpecBand5G : 0u;
  return uint16_t(band | kChanSpec20MHz | (c.channel & 0xffu));
}

inline void put16(uint8_t *p, uint32_t at, uint32_t v) { p[at] = uint8_t(v); p[at + 1] = uint8_t(v >> 8); }
inline void put32(uint8_t *p, uint32_t at, uint32_t v) { for (int i = 0; i < 4; ++i) p[at + i] = uint8_t(v >> (8 * i)); }

// One record: BeaconMetaData then the elements. Returns its length (kMetaBytes..kRecordMax), or 0 for a network without a
// usable channel.
inline uint32_t buildRecord(const pw::Bss &b, uint8_t *out)
{
  for (uint32_t i = 0; i < kMetaBytes; ++i) out[i] = 0;
  if (!b.freq && !b.channel) return 0;
  pw::Channel c = {};
  pw::fillChannel(c, b.freq, b.channel);
  if (!c.channel) return 0;
  const uint32_t elements = pw::buildElements(b, out + kMetaBytes, kElementsMax);
  const uint32_t ssidLength = b.ssidLength <= pianowifi::kSsidMax ? b.ssidLength : pianowifi::kSsidMax;
  put32(out, 0x00, elements);
#ifdef ERHAI_STA_SCAN_CHANSPEC
  put16(out, 0x04, channelSpec20MHz(c));
#else
  put16(out, 0x04, c.flags);
#endif
  for (uint32_t i = 0; i < ssidLength; ++i) out[0x06 + i] = b.ssid[i];
  out[0x26] = uint8_t(ssidLength);
  out[0x27] = uint8_t(c.channel);
  for (uint32_t i = 0; i < 6; ++i) out[0x29 + i] = b.bssid[i];
  put32(out, 0x30, uint32_t(b.rssi));
  put16(out, 0x38, b.beaconInterval ? b.beaconInterval : 100);
  // As the compat front end: a list that predates the capability field gives ESS, and privacy when there is an RSN element.
  put16(out, 0x3a, b.capability ? b.capability : (0x1 | (b.rsnLength ? 0x10 : 0)));
  put32(out, 0x40, kFlagSsid);
  return kMetaBytes + elements;
}

}  // namespace erhai_sta_scan
