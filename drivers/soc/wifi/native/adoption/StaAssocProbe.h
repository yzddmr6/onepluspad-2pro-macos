// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sanitized WCL association probe for the native IO80211InfraProtocol leaf (--sta-wcl-assoc-probe):
//   - 368 setSET_MAC_ADDRESS (apple80211setSET_MAC_ADDRESS -> IO80211MacAddressAgent::setMacAddress ->
//     ErhaiAppleInfraInterface::setMacAddress(mloAddrArray &), slot 0xf18, PAC 0x23dc):
//     returns kIOReturnNotPermitted (0xe00002e2) without mutating the station MAC. Stock 26C5035r
//     WCLJoinManager::handleJoinRequest (+0x280..+0x28c) explicitly treats 0xe00002e2 as "MAC rotation
//     not permitted, continue join with current station MAC" and advances to handleSendCandidateToDriver.
//   - 442 setWCL_ASSOCIATE (slot 621 / 0x1368, PAC 0xf211, input apple80211AssocCandidates, 0x6fc = 1788 B):
//     records ONLY sanitized structural telemetry (call counts, magic, battery-save, apMode, auth enums,
//     SSID/RSN lengths, flags, candidate count, candidate-0 BSSID-nonzero flag and AppleChannelSpec_t) and
//     returns kIOReturnUnsupported (0xe00002c7), which stock WCLJoinManager::handleJoinRequestFailed cleanly
//     handles by cancelling both join/delay timers and returning the join FSM to IDLE.
//
// Privacy invariant: NEVER reads, copies, stores, or formats SSID bytes (+0x20..+0x3f), key material
// (+0x40..+0xd3), or BSSID/MAC bytes (+0x218+0x04..+0x09). Zero static __DATA/__bss footprint: State
// lives as an instance member on ErhaiAppleInfraInterface and is serialized on demand in serializeProperties().
#pragma once

#include <IOKit/IOReturn.h>
#include <stddef.h>
#include <stdint.h>

namespace erhai_sta_assoc_probe {

constexpr uint32_t kCommandSetMacAddress = 368;
constexpr uint32_t kCommandWclAssociate = 442;
constexpr uint32_t kAssocCandidatesBytes = 0x6fc;  // 1788 B (WCLJoinManager::handleSendCandidateToDriver +0xc4/+0x374)
constexpr uint32_t kExpectedMagic = 120;           // 0x78 (WCLJoinRequest::fillAssocCandidatesList +0x94)
constexpr uint32_t kCandidatesOffset = 0x218;
constexpr uint32_t kCandidateStride = 18;          // 0x12 (WCLJoinRequest::addAssocCandidates +0x34..+0x38)
constexpr uint32_t kCandidatesMax = (kAssocCandidatesBytes - kCandidatesOffset) / kCandidateStride;

// Verified 26C5035r apple80211AssocCandidates offsets (WCLJoinRequest::fillAssocCandidatesList & addAssocCandidates):
constexpr size_t kOffMagic = 0x04;       // u32 (120)
constexpr size_t kOffBsave = 0x08;       // u32 (apple80211_battery_save_modes)
constexpr size_t kOffApMode = 0x0c;      // u16
constexpr size_t kOffAuthLo = 0x10;      // u32 (WCLJoinRequest::getAuthLower)
constexpr size_t kOffAuthHi = 0x14;      // u32 (WCLJoinRequest::getAuthUpper)
constexpr size_t kOffSsidLen = 0x1c;     // u32 (followed by +0x20..+0x3f SSID, NEVER read)
constexpr size_t kOffRsnLen = 0xd4;      // u16 (trimRsnIeLen; +0x40..+0xd3 key material NEVER read)
constexpr size_t kOffFlags = 0x1e4;      // u16
constexpr size_t kOffCandCount = 0x214;  // u32
constexpr size_t kCandOffBssid = 0x04;   // 6 B (only checked for non-zero; NEVER stored or printed)
constexpr size_t kCandOffChanSpec = 0x10;// u16 AppleChannelSpec_t (bits 0..7 ch, bits 14..15 band)

struct State {
  uint32_t macReq;
  uint32_t assocCalls;
  uint32_t assocNull;
  uint32_t lastMagic;
  uint32_t lastBsave;
  uint32_t lastAuthLo;
  uint32_t lastAuthHi;
  uint32_t lastSsidLen;
  uint32_t lastCands;
  uint16_t lastApMode;
  uint16_t lastRsnLen;
  uint16_t lastFlags;
  uint16_t lastCand0Cs;
  uint8_t lastCand0Ch;
  uint8_t lastCand0Band;
  uint8_t lastCand0BssidNz;
};

inline uint16_t readLe16(const uint8_t *p, size_t off)
{
  return uint16_t(p[off]) | uint16_t(uint16_t(p[off + 1]) << 8);
}

inline uint32_t readLe32(const uint8_t *p, size_t off)
{
  return uint32_t(p[off]) | (uint32_t(p[off + 1]) << 8) | (uint32_t(p[off + 2]) << 16) | (uint32_t(p[off + 3]) << 24);
}

inline IOReturn recordMacRequest(State &s)
{
  __atomic_fetch_add(&s.macReq, 1u, __ATOMIC_RELAXED);
  return kIOReturnNotPermitted;  // 0xe00002e2: accepted by WCLJoinManager::handleJoinRequest +0x288
}

inline IOReturn observeAssoc(State &s, const void *req)
{
  __atomic_fetch_add(&s.assocCalls, 1u, __ATOMIC_RELAXED);
  if (!req) {
    __atomic_fetch_add(&s.assocNull, 1u, __ATOMIC_RELAXED);
    return kIOReturnUnsupported;
  }
  const auto *b = static_cast<const uint8_t *>(req);
  const uint32_t magic = readLe32(b, kOffMagic);
  const uint32_t bsave = readLe32(b, kOffBsave);
  const uint16_t apMode = readLe16(b, kOffApMode);
  const uint32_t authLo = readLe32(b, kOffAuthLo);
  const uint32_t authHi = readLe32(b, kOffAuthHi);
  const uint32_t ssidLen = readLe32(b, kOffSsidLen);
  const uint16_t rsnLen = readLe16(b, kOffRsnLen);
  const uint16_t flags = readLe16(b, kOffFlags);
  const uint32_t cands = readLe32(b, kOffCandCount);

  uint8_t bssidNz = 0;
  uint8_t ch = 0;
  uint8_t band = 0;
  uint16_t cs = 0;
  if (cands >= 1 && cands <= kCandidatesMax) {
    const uint8_t *c0 = b + kCandidatesOffset;
    uint8_t acc = 0;
    for (size_t i = 0; i < 6; ++i) acc |= c0[kCandOffBssid + i];
    bssidNz = acc != 0 ? 1u : 0u;
    cs = readLe16(c0, kCandOffChanSpec);
    ch = uint8_t(cs & 0xffu);
    band = uint8_t((cs >> 14) & 0x3u);
  }

  __atomic_store_n(&s.lastMagic, magic, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastBsave, bsave, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastApMode, apMode, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastAuthLo, authLo, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastAuthHi, authHi, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastSsidLen, ssidLen, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastRsnLen, rsnLen, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastFlags, flags, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastCands, cands, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastCand0BssidNz, bssidNz, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastCand0Ch, ch, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastCand0Band, band, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastCand0Cs, cs, __ATOMIC_RELAXED);
  return kIOReturnUnsupported;
}

template <typename Formatter>
inline void formatStatusWith(const State &s, Formatter &&fmt)
{
  fmt("mac_req=%u assoc_calls=%u assoc_null=%u magic=%u bsave=%u ap=%u auth_lo=0x%x auth_hi=0x%x ssid_len=%u rsn_len=%u flags=0x%x cands=%u c0_bssid_nz=%u c0_ch=%u c0_band=%u c0_cs=0x%x",
      __atomic_load_n(&s.macReq, __ATOMIC_RELAXED),
      __atomic_load_n(&s.assocCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.assocNull, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastMagic, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastBsave, __ATOMIC_RELAXED),
      unsigned(__atomic_load_n(&s.lastApMode, __ATOMIC_RELAXED)),
      __atomic_load_n(&s.lastAuthLo, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastAuthHi, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastSsidLen, __ATOMIC_RELAXED),
      unsigned(__atomic_load_n(&s.lastRsnLen, __ATOMIC_RELAXED)),
      unsigned(__atomic_load_n(&s.lastFlags, __ATOMIC_RELAXED)),
      __atomic_load_n(&s.lastCands, __ATOMIC_RELAXED),
      unsigned(__atomic_load_n(&s.lastCand0BssidNz, __ATOMIC_RELAXED)),
      unsigned(__atomic_load_n(&s.lastCand0Ch, __ATOMIC_RELAXED)),
      unsigned(__atomic_load_n(&s.lastCand0Band, __ATOMIC_RELAXED)),
      unsigned(__atomic_load_n(&s.lastCand0Cs, __ATOMIC_RELAXED)));
}

}  // namespace erhai_sta_assoc_probe
