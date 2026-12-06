// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C++ WCL join / event / BSS-info / cipher-key logic for native IO80211InfraProtocol (--sta-wcl-join).
// All byte offsets verified directly against stock 26C5035r IO80211Family disassembly:
//   - 442 setWCL_ASSOCIATE (apple80211AssocCandidates, 0x6fc = 1788 B):
//       +0x04 u32 magic(120), +0x10 u32 auth_lo, +0x14 u32 auth_hi, +0x1c u32 ssid_len,
//       +0x20..+0x3f ssid[32], +0x40..+0xd3 apple80211_key (148 B: +0x44 key_len, +0x48 key_cipher,
//       +0x50..+0x8f key[64]), +0xd4 u16 rsn_len, +0xd6..+0x1d6 rsn_ie[257],
//       +0x214 u32 cand_count, +0x218 + 0x04 cand0.bssid[6], +0x218 + 0x10 cand0.chanspec.
//   - Event 211 (0xd3, APPLE80211_M_WCL_AUTH_ASSOC_COMPLETE, 0x1c = 28 B):
//       WCLJoinManager::authAssocCompleteEventHandler (+0x2c len==0x1c) &
//       WCLJoinRequest::updateAuthAssocStatus: +0x00 u16 status (0=ok), +0x02 u16 reason,
//       +0x04 u8 is_auth_only (0=assoc_done), +0x05..+0x0a bssid[6], +0x0c u64 auth_ts, +0x14 u64 assoc_ts.
//   - Event 216 (0xd8, linkStatusInd, 0x10 = 16 B):
//       WCLNetManager::linkStatusInd (+0x20 [x2+6] != 0 => ev=0 linkUp, == 0 => ev=2 linkDown) &
//       WCLNetManager::linkUp (+0x9c [x1+0xc] reason, +0x218 [x20+7] roam):
//       +0x00..+0x05 bssid[6], +0x06 u8 link_up, +0x07 u8 is_roam, +0x08 u32 flags, +0x0c u32 reason.
//   - Event 213 (0xd5, APPLE80211_M_WCL_CONNECT_COMPLETE_EVENT, 0xa4 = 164 B):
//       WCLJoinManager::connectCompleteEventHandler (+0x34 len==0xa4) &
//       WCLJoinRequest::updateConnectCompleteEvent: +0x00 u16 status (0=ok), +0x02 u16 reason,
//       +0x0c u64 connect_ts.
//   - Event 214 (0xd6, joinAbortHandler): 4 B status=0.
//   - 3 setCIPHER_KEY (apple80211_key, 0x94 = 148 B): sanitized telemetry only; key bytes NEVER read or logged.
//
// Privacy invariant: NEVER logs or persists SSID, BSSID, MAC, or key/PSK/PMK bytes.
#pragma once

#include <IOKit/IOReturn.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "StaAssocProbe.h"
#include "WifiAssocSnapshot.h"
#include "WifiProfile.h"

namespace erhai_sta_wcl_join {

constexpr uint32_t kCmdCipherKey = 3u;
constexpr uint32_t kCmdDisassociate = 22u;
constexpr uint32_t kCmdBeaconInfo = 346u;
constexpr uint32_t kCmdBssBlacklist = 372u;
constexpr uint32_t kCmdWclLeaveNetwork = 425u;
constexpr uint32_t kCmdWclBssInfo = 433u;
constexpr uint32_t kCmdWclTrafficCounters = 434u;
constexpr uint32_t kCmdWclJoinAbort = 438u;
constexpr uint32_t kCmdWclAssociate = 442u;
constexpr uint32_t kCmdWclLinkUpDone = 444u;
constexpr uint32_t kCmdWclLinkStateUpdate = 454u;
constexpr uint32_t kCmdLqmStatistics = 568u;

constexpr uint32_t kEventLqm = 39u;                // 0x27, APPLE80211_M_LQM, 0x250 B
constexpr uint32_t kEventAuthAssocComplete = 211u; // 0xd3, 28 B
constexpr uint32_t kEventConnectComplete = 213u;   // 0xd5, 164 B
constexpr uint32_t kEventJoinAbort = 214u;         // 0xd6, 4 B
constexpr uint32_t kEventLinkStatusInd = 216u;     // 0xd8, 16 B

constexpr size_t kEventLqmBytes = 0x250u;          // 592 B (WCLNetManager::handleLqmUpdate +0x54)
constexpr size_t kEvent211Bytes = 0x1cu;           // 28 B
constexpr size_t kEvent213Bytes = 0xa4u;           // 164 B
constexpr size_t kEvent216Bytes = 0x10u;           // 16 B
constexpr size_t kTrafficCountersBytes = 0x38u;    // 56 B (7 x u64: +0x10 infraTx, +0x18 infraRx, +0x30 tsNs)
constexpr size_t kExtendedBssInfoBytes = 0x224u;   // 548 B (WCLNetManager::setCurrentBSS +0xa4)
constexpr size_t kBeaconInfoBytes = 0x808u;        // 2056 B (WCLNetManager::sendUpdateBssFlags +0x194)
constexpr size_t kLqmStatisticsBytes = 0x278u;     // 632 B (IO80211LQMData::getLqmStatistics +0x54)

// apple80211_key embedded at +0x40 inside apple80211AssocCandidates (148 B = 0x94):
constexpr size_t kAssocOffKeyBase = 0x40u;
constexpr size_t kKeyOffLen = 0x04u;
constexpr size_t kKeyOffCipher = 0x08u;
constexpr size_t kKeyOffFlags = 0x0cu;
constexpr size_t kKeyOffData = 0x10u;
constexpr size_t kKeyOffIndex = 0x5cu;
constexpr size_t kKeyDataMax = 64u;

// Failure reason codes (sanitized numeric codes for PianoAppleWifiJoin):
enum FailReason : uint32_t {
  kFailNone = 0u,
  kFailNull = 1u,
  kFailMagic = 2u,
  kFailAuth = 3u,
  kFailSsid = 4u,
  kFailKeyLen = 5u,
  kFailKeyCipher = 6u,
  kFailProfile = 7u,
  kFailRadio = 8u,
};

struct PowerSwitch {
  uint32_t state[4];
  uint32_t setCalls;
  uint8_t overridden;

  void init()
  {
    state[0] = state[1] = state[2] = state[3] = 1u;
    setCalls = 0u;
    overridden = 0u;
  }

  bool applySet(uint32_t numRadios, const uint32_t inState[4], uint32_t &outPrimary)
  {
    if (numRadios < 1u || numRadios > 4u || !inState) return false;
    const uint32_t p0 = inState[0] ? 1u : 0u;
    for (uint32_t i = 0u; i < 4u; ++i) {
      state[i] = (i < numRadios) ? (inState[i] ? 1u : 0u) : p0;
    }
    __atomic_store_n(&overridden, uint8_t(1u), __ATOMIC_RELEASE);
    __atomic_fetch_add(&setCalls, 1u, __ATOMIC_RELAXED);
    outPrimary = state[0];
    return true;
  }

  void applyGet(uint32_t hwRadios, uint32_t hwState0, uint32_t &outRadios, uint32_t outState[4]) const
  {
    outRadios = (hwRadios >= 1u && hwRadios <= 4u) ? hwRadios : 1u;
    if (__atomic_load_n(&overridden, __ATOMIC_ACQUIRE)) {
      for (uint32_t i = 0u; i < 4u; ++i) outState[i] = (i < outRadios) ? state[i] : 0u;
    } else {
      outState[0] = hwState0 ? 1u : 0u;
      outState[1] = outState[2] = outState[3] = 0u;
    }
  }

  // Fallback when PianoWifi's assoc snapshot is not yet published during early boot:
  // report power ON (1) by default, or the explicit user override if setPOWER(0/1) was already called.
  void applyGetFallback(uint32_t &outRadios, uint32_t outState[4]) const
  {
    applyGet(1u, 1u, outRadios, outState);
  }
};

struct State {
  uint32_t calls;
  uint32_t accepted;
  uint32_t rejected;
  uint32_t lastFail;
  uint32_t lastRadioErr;
  uint32_t ev211;
  uint32_t ev216Up;
  uint32_t ev216Down;
  uint32_t ev213;
  uint32_t ev214;
  uint32_t bssInfoCalls;
  uint32_t bssInfoScanHit;
  uint32_t bssInfoFallback;
  uint32_t trafficCalls;
  uint32_t linkUpDoneCalls;
  uint32_t leaveCalls;
  uint32_t abortCalls;
  uint32_t cipherKeyCalls;
  uint32_t lastCipherType;
  uint32_t lastCipherLen;
  uint32_t blacklistCalls;
  uint32_t extBssCalls;
  uint32_t auxSetCalls;
  uint32_t beaconInfoCalls;
  uint32_t lqmStatsCalls;
  uint32_t lqmEventsPosted;
  uint32_t lqmTick;
  uint32_t lqmLastRxFrames;
  uint32_t lqmPrevStatsCalls;
  uint32_t lqmPollTicks;
  uint32_t activeGen;
  uint8_t activeBssid[6];
  uint8_t hasActiveBssid;
  uint8_t assocNotified;
};

inline void wipeBytes(void *ptr, size_t len)
{
  volatile uint8_t *p = static_cast<volatile uint8_t *>(ptr);
  for (size_t i = 0; i < len; ++i) p[i] = 0;
}

inline void putLe16(uint8_t *p, size_t off, uint16_t v)
{
  p[off] = uint8_t(v & 0xffu);
  p[off + 1] = uint8_t((v >> 8) & 0xffu);
}

inline void putLe32(uint8_t *p, size_t off, uint32_t v)
{
  p[off] = uint8_t(v & 0xffu);
  p[off + 1] = uint8_t((v >> 8) & 0xffu);
  p[off + 2] = uint8_t((v >> 16) & 0xffu);
  p[off + 3] = uint8_t((v >> 24) & 0xffu);
}

inline void putLe64(uint8_t *p, size_t off, uint64_t v)
{
  putLe32(p, off, uint32_t(v & 0xffffffffu));
  putLe32(p, off + 4u, uint32_t(v >> 32));
}

inline bool bssidNonZero(const uint8_t bssid[6])
{
  uint8_t acc = 0;
  for (size_t i = 0; i < 6; ++i) acc |= bssid[i];
  return acc != 0;
}

// Parse 442 setWCL_ASSOCIATE (apple80211AssocCandidates, 0x6fc B) into piano_wifi_profile.
// Mirrors WifiApple80211.h's battle-tested production conversion (Open, WPA2-PSK 32 B PMK -> 64 hex,
// or WPA2-PSK 8..63 B passphrase). Caller MUST wipe outProfile immediately after handoff!
inline bool parseWclAssociateToProfile(const void *req, struct piano_wifi_profile &outProfile,
                                       uint8_t outBssid[6], uint32_t &outFailReason)
{
  memset(&outProfile, 0, sizeof outProfile);
  memset(outBssid, 0, 6);
  outFailReason = kFailNone;
  if (!req) {
    outFailReason = kFailNull;
    return false;
  }
  const auto *b = static_cast<const uint8_t *>(req);
  const uint32_t magic = erhai_sta_assoc_probe::readLe32(b, erhai_sta_assoc_probe::kOffMagic);
  if (magic != erhai_sta_assoc_probe::kExpectedMagic) {
    outFailReason = kFailMagic;
    return false;
  }
  const uint32_t authLo = erhai_sta_assoc_probe::readLe32(b, erhai_sta_assoc_probe::kOffAuthLo);
  const uint32_t authHi = erhai_sta_assoc_probe::readLe32(b, erhai_sta_assoc_probe::kOffAuthHi);
  const uint32_t ssidLen = erhai_sta_assoc_probe::readLe32(b, erhai_sta_assoc_probe::kOffSsidLen);
  if (ssidLen < 1u || ssidLen > 32u) {
    outFailReason = kFailSsid;
    return false;
  }

  const uint8_t *keyBase = b + kAssocOffKeyBase;
  const uint32_t keyLen = erhai_sta_assoc_probe::readLe32(keyBase, kKeyOffLen);
  const uint32_t keyCipher = erhai_sta_assoc_probe::readLe32(keyBase, kKeyOffCipher);
  const bool wpa2Flags = (authHi == 0x02u || authHi == 0x08u || authHi == 0x10u || authHi == 0x40u);
  if (authLo != 1u || (keyLen ? !wpa2Flags : authHi != 0u)) {
    outFailReason = kFailAuth;
    return false;
  }
  if (keyLen > kKeyDataMax) {
    outFailReason = kFailKeyLen;
    return false;
  }
  if (keyLen && !((keyCipher == 6u && keyLen == 32u) || (keyCipher == 10u && keyLen >= 8u && keyLen <= 63u))) {
    outFailReason = kFailKeyCipher;
    return false;
  }

  outProfile.magic = PIANO_WIFI_PROFILE_MAGIC;
  outProfile.version = PIANO_WIFI_PROFILE_VERSION;
  outProfile.security = keyLen ? PianoWifiSecWpa2Psk : PianoWifiSecOpen;
  outProfile.ssid_len = uint8_t(ssidLen);
  memcpy(outProfile.ssid, b + 0x20u, ssidLen);

  const uint32_t cands = erhai_sta_assoc_probe::readLe32(b, erhai_sta_assoc_probe::kOffCandCount);
  if (cands >= 1u && cands <= erhai_sta_assoc_probe::kCandidatesMax) {
    const uint8_t *c0 = b + erhai_sta_assoc_probe::kCandidatesOffset;
    memcpy(outBssid, c0 + erhai_sta_assoc_probe::kCandOffBssid, 6);
    if (bssidNonZero(outBssid)) {
      memcpy(outProfile.bssid, outBssid, 6);
      outProfile.flags |= PianoWifiProfileBssid;
    }
  }

  if (keyCipher == 6u && keyLen == 32u) {
    static const char kHex[] = "0123456789abcdef";
    outProfile.psk_len = 64u;
    const uint8_t *kd = keyBase + kKeyOffData;
    for (uint32_t i = 0; i < 32u; ++i) {
      outProfile.psk[2u * i] = uint8_t(kHex[kd[i] >> 4]);
      outProfile.psk[2u * i + 1u] = uint8_t(kHex[kd[i] & 0xfu]);
    }
  } else if (keyLen) {
    outProfile.psk_len = uint8_t(keyLen);
    memcpy(outProfile.psk, keyBase + kKeyOffData, keyLen);
  }

  if (piano_wifi_profile_problem(&outProfile, sizeof outProfile) != nullptr) {
    wipeBytes(&outProfile, sizeof outProfile);
    outFailReason = kFailProfile;
    return false;
  }
  return true;
}

// Build Event 211 (0xd3, 28 B): WCLJoinRequest::updateAuthAssocStatus
inline void buildEvent211Assoc(uint8_t out[kEvent211Bytes], uint16_t status, uint16_t reason,
                               bool isAuthOnly, const uint8_t bssid[6])
{
  memset(out, 0, kEvent211Bytes);
  putLe16(out, 0x00u, status);
  putLe16(out, 0x02u, reason);
  out[0x04u] = isAuthOnly ? 1u : 0u;
  if (bssid) memcpy(out + 0x05u, bssid, 6);
}

// Build Event 216 (0xd8, 16 B): WCLNetManager::linkStatusInd / linkUp
inline void buildEvent216LinkStatus(uint8_t out[kEvent216Bytes], const uint8_t bssid[6],
                                    bool linkUp, bool isRoam = false, uint32_t reason = 0u)
{
  memset(out, 0, kEvent216Bytes);
  if (bssid) memcpy(out, bssid, 6);
  out[0x06u] = linkUp ? 1u : 0u;
  out[0x07u] = isRoam ? 1u : 0u;
  putLe32(out, 0x0cu, reason);
}

// Build Event 213 (0xd5, 164 B): WCLJoinRequest::updateConnectCompleteEvent
inline void buildEvent213ConnectComplete(uint8_t out[kEvent213Bytes], uint16_t status, uint16_t reason)
{
  memset(out, 0, kEvent213Bytes);
  putLe16(out, 0x00u, status);
  putLe16(out, 0x02u, reason);
}

// Build 434 getWCL_TRAFFIC_COUNTERS (0x38 B = 7 x u64, verified in WCLNetManager::loadTrafficCounters/checkTrafficCounters):
//   +0x10 infraTx, +0x18 infraRx, +0x30 monotonic timestamp in nanoseconds (divided by 1e9 for statsIntervalMultiplier).
inline void buildTrafficCounters(uint8_t out[kTrafficCountersBytes], uint64_t infraTx, uint64_t infraRx, uint64_t nowNs)
{
  memset(out, 0, kTrafficCountersBytes);
  putLe64(out, 0x10u, infraTx);
  putLe64(out, 0x18u, infraRx);
  putLe64(out, 0x30u, nowNs);
}

// Build 346 getBEACON_INFO (0x808 B, verified in WCLNetManager::sendUpdateBssFlags + IO80211_BeaconIsHidden):
//   [0..3] u32 beacon frame length (>= 0x26), [4..] raw 802.11 Beacon frame with 24 B hdr + 12 B fixed + SSID IE (0).
inline uint32_t buildBeaconInfo(uint8_t out[kBeaconInfoBytes], const uint8_t bssid[6],
                                const uint8_t *ssid, uint32_t ssidLen, uint16_t capInfo)
{
  memset(out, 0, kBeaconInfoBytes);
  if (ssidLen > 32u) ssidLen = 32u;
  const uint32_t frameLen = 36u + 2u + ssidLen;
  putLe32(out, 0u, frameLen);
  uint8_t *f = out + 4u;
  f[0] = 0x80u;  // Management Beacon
  f[1] = 0x00u;
  memset(f + 4u, 0xff, 6u);  // Addr1: broadcast DA
  if (bssid) {
    memcpy(f + 10u, bssid, 6u);  // Addr2: SA = BSSID
    memcpy(f + 16u, bssid, 6u);  // Addr3: BSSID
  }
  putLe16(f, 32u, 100u);  // Beacon interval: 100 TU
  putLe16(f, 34u, capInfo ? capInfo : 0x0001u);
  f[36] = 0u;  // IE 0: SSID
  f[37] = uint8_t(ssidLen);
  if (ssid && ssidLen > 0u) memcpy(f + 38u, ssid, ssidLen);
  return frameLen;
}

// Build apple80211_lqm_event_data (0x250 B, verified in WCLNetManager::handleLqmUpdate & IO80211LQMData::createDeltaLQMData):
//   - +0x00 rssiValid=1, +0x04 i32 rssi, +0x0b snrValid=1, +0x0c i16 snr, +0x0e nfValid=1, +0x10 i16 nf,
//     +0x12 ccaValid=1, +0x13 i8 cca
//   - +0x64 u32 beaconsLost=0, +0x6c u32 beaconsExpected, +0x74 u32 rxFrames, +0x78 u32 beaconsReceived, +0x80 u8 beaconsValid=1
//   - +0x230 u8 statsValid=1, +0x231 u8 beaconStatsValid=1
// Feeds BOTH ivar[+0x150] (lastBeaconRxMs) and ivar[+0x158] (lastTrafficMs) in WCLNetManager::handleLqmUpdate so
// assocTimerAction's 60,001 ms <missed beacons timeout> watchdog never fires while associated.
inline void buildLqmEventData(uint8_t out[kEventLqmBytes], int32_t rssiDbm,
                              uint32_t beaconsExpected, uint32_t beaconsReceived, uint32_t rxFrames)
{
  memset(out, 0, kEventLqmBytes);
  const int32_t rssi = (rssiDbm < -10 && rssiDbm > -110) ? rssiDbm : -55;
  const int16_t nf = -90;
  const int16_t snr = int16_t(rssi > nf ? (rssi - nf) : 35);
  out[0x00u] = 1u;
  putLe32(out, 0x04u, uint32_t(rssi));
  out[0x0bu] = 1u;
  putLe16(out, 0x0cu, uint16_t(snr));
  out[0x0eu] = 1u;
  putLe16(out, 0x10u, uint16_t(nf));
  out[0x12u] = 1u;
  out[0x13u] = 10u;
  putLe32(out, 0x64u, 0u);  // beaconsLost = 0 (strictly < beaconsExpected)
  putLe32(out, 0x6cu, beaconsExpected);
  putLe32(out, 0x74u, rxFrames);
  putLe32(out, 0x78u, beaconsReceived);
  out[0x80u] = 1u;
  out[0x230u] = 1u;
  out[0x231u] = 1u;
}

// Build 568 getLQM_STATISTICS (0x278 B, verified in IO80211LQMData::getLqmStatistics):
//   +0x00 u32 txPkts, +0x04 u32 rxPkts, +0x18..+0x267 apple80211_lqm_event_data (0x250 B, monotonic counters).
inline void buildLqmStatistics(uint8_t out[kLqmStatisticsBytes], uint32_t txPkts, uint32_t rxPkts,
                               int32_t rssiDbm, uint32_t beaconsExpected, uint32_t beaconsReceived, uint32_t rxFrames)
{
  memset(out, 0, kLqmStatisticsBytes);
  putLe32(out, 0x00u, txPkts);
  putLe32(out, 0x04u, rxPkts);
  buildLqmEventData(out + 0x18u, rssiDbm, beaconsExpected, beaconsReceived, rxFrames);
}

// Sanitized observer for setCIPHER_KEY (3, 148 B): NEVER touches key[64] bytes.
inline IOReturn observeCipherKey(State &s, const void *keyPtr)
{
  __atomic_fetch_add(&s.cipherKeyCalls, 1u, __ATOMIC_RELAXED);
  if (!keyPtr) return kIOReturnBadArgument;
  const auto *k = static_cast<const uint8_t *>(keyPtr);
  const uint32_t klen = erhai_sta_assoc_probe::readLe32(k, kKeyOffLen);
  const uint32_t kcipher = erhai_sta_assoc_probe::readLe32(k, kKeyOffCipher);
  __atomic_store_n(&s.lastCipherLen, klen, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastCipherType, kcipher, __ATOMIC_RELAXED);
  return kIOReturnSuccess;
}

template <typename Formatter>
inline void formatStatusWith(const State &s, Formatter &&fmt)
{
  fmt("en=1 calls=%u ok=%u rej=%u fail=%u rerr=%u ev211=%u ev216u=%u ev216d=%u ev213=%u ev214=%u bss=%u/%u/%u eb=%u bi=%u tr=%u lq=%u/%u lup=%u lv=%u ab=%u ck=%u(t=%u,l=%u) bl=%u aux=%u",
      __atomic_load_n(&s.calls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.accepted, __ATOMIC_RELAXED),
      __atomic_load_n(&s.rejected, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastFail, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastRadioErr, __ATOMIC_RELAXED),
      __atomic_load_n(&s.ev211, __ATOMIC_RELAXED),
      __atomic_load_n(&s.ev216Up, __ATOMIC_RELAXED),
      __atomic_load_n(&s.ev216Down, __ATOMIC_RELAXED),
      __atomic_load_n(&s.ev213, __ATOMIC_RELAXED),
      __atomic_load_n(&s.ev214, __ATOMIC_RELAXED),
      __atomic_load_n(&s.bssInfoCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.bssInfoScanHit, __ATOMIC_RELAXED),
      __atomic_load_n(&s.bssInfoFallback, __ATOMIC_RELAXED),
      __atomic_load_n(&s.extBssCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.beaconInfoCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.trafficCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lqmStatsCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lqmEventsPosted, __ATOMIC_RELAXED),
      __atomic_load_n(&s.linkUpDoneCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.leaveCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.abortCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.cipherKeyCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastCipherType, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastCipherLen, __ATOMIC_RELAXED),
      __atomic_load_n(&s.blacklistCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.auxSetCalls, __ATOMIC_RELAXED));
}

}  // namespace erhai_sta_wcl_join
