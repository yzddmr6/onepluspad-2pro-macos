// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sanitized HT/VHT capability IE and SIB coex status answers for answers15 (--sta-awdl-dualband).
// Struct offsets verified against 26C5035r IO80211PeerManager::getHtCapabilityIE / getVHtCapabilityIE
// and IO80211AWDLPeerManager::getSibCoexStatusFromDriver. Zero static __DATA footprint.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace erhai_sta_awdl_caps {

// 154: apple80211_ht_capability (32 B):
//   +0x00 (4 B): uint32_t version = 1
//   +0x04 (28 B): IEEE 802.11 HT Capabilities IE (Element ID 0x2d, Length 0x1a, 26 B body)
// Matches WCN7860 proven 2x2 MIMO 20/40 MHz Short GI capability (MCS 0..15).
inline bool fillHtCapability(void *out, bool radioUp)
{
  if (!out || !radioUp) return false;
  uint8_t buf[32]{};
  const uint32_t version = 1u;
  memcpy(buf, &version, sizeof version);
  // IE Header: ID=45 (0x2d), Len=26 (0x1a)
  buf[0x04] = 0x2du;
  buf[0x05] = 0x1au;
  // HT Capabilities Info (LE16 = 0x01ef): LDPC(1) | 40MHz(1) | SMPS disabled(3<<2) | SGI20(1<<5) | SGI40(1<<6) | TxSTBC(1<<7) | RxSTBC 1-stream(1<<8)
  buf[0x06] = 0xefu;
  buf[0x07] = 0x01u;
  // A-MPDU Parameters: Max A-MPDU 64K (3), Min MPDU start spacing 4us (5<<2 = 0x14) -> 0x17
  buf[0x08] = 0x17u;
  // Supported MCS Set (16 B at +0x09..+0x18): 2x2 spatial streams MCS 0..15
  buf[0x09] = 0xffu;
  buf[0x0a] = 0xffu;
  memcpy(out, buf, sizeof buf);
  return true;
}

// 214: apple80211_vht_capability (18 B):
//   +0x00 (4 B): uint32_t version = 1
//   +0x04 (14 B): IEEE 802.11 VHT Capabilities IE (Element ID 0xbf, Length 0x0c, 12 B body)
// Matches WCN7860 proven 2x2 MIMO 80 MHz Short GI 802.11ac capability (MCS 0..9 on 2 streams).
inline bool fillVhtCapability(void *out, bool radioUp)
{
  if (!out || !radioUp) return false;
  uint8_t buf[18]{};
  const uint32_t version = 1u;
  memcpy(buf, &version, sizeof version);
  // IE Header: ID=191 (0xbf), Len=12 (0x0c)
  buf[0x04] = 0xbfu;
  buf[0x05] = 0x0cu;
  // VHT Capabilities Info (LE32 = 0x038071b2):
  //   Max MPDU 11454 (2) | RX LDPC (1<<4) | SGI80 (1<<5) | TxSTBC (1<<7) | RxSTBC 1ss (1<<8) |
  //   SU Beamformee (1<<12) | Beamformee STS 3 (3<<13) | Max A-MPDU exp 7 (7<<23)
  const uint32_t vhtInfo = 0x038071b2u;
  memcpy(buf + 0x06, &vhtInfo, sizeof vhtInfo);
  // Supported VHT-MCS and NSS Set (8 B at +0x0a..+0x11):
  //   RX MCS map = 0xfffa (SS1=MCS0-9, SS2=MCS0-9, SS3..8=unsupported), RX highest rate = 0
  //   TX MCS map = 0xfffa (SS1=MCS0-9, SS2=MCS0-9, SS3..8=unsupported), TX highest rate = 0
  const uint16_t mcsMap = 0xfffau;
  memcpy(buf + 0x0a, &mcsMap, sizeof mcsMap);
  memcpy(buf + 0x0e, &mcsMap, sizeof mcsMap);
  memcpy(out, buf, sizeof buf);
  return true;
}

// 458: apple80211_sib_coex_status (8 B):
//   +0x00 (4 B): uint32_t sibCoexActive (0 = inactive)
//   +0x04 (4 B): uint32_t sibCoexTimeToTST (0)
inline bool fillSibCoexStatus(void *out)
{
  if (!out) return false;
  memset(out, 0, 8);
  return true;
}

}  // namespace erhai_sta_awdl_caps
