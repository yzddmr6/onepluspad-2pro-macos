// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sanitized AWDL control-plane state machine for answers14 (--sta-awdl-control).
// All state lives inside the heap-allocated ErhaiAppleAwdlInterface instance (0 B static __DATA).
// Struct offsets match 26C5035r IO80211AWDLPeerManager / IO80211P2PDataPathManager disassembly.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if defined(KERNEL)
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

namespace erhai_sta_awdl_control {

constexpr uint32_t kDefaultMaxPeerCache = 8;  // IO80211P2PDataPathManager requires 1..8 (<=8 avoids diag report)

struct State {
  // Stored AWDL control state (sanitized; never serialized as raw MAC/BSSID)
  uint8_t awdlBssid[6]{};
  uint8_t awdlBssidOld[6]{};
  uint8_t syncStateBssid[6]{};
  uint8_t bssidNz = 0;
  uint8_t minRate = 0;
  uint8_t electionMetricFlag = 0;
  uint8_t rssiThresholds[16]{};
  uint8_t extParams[16]{};

  uint32_t electionId = 0;
  uint32_t electionMetric = 0;
  uint32_t masterChannel = 0;
  uint32_t secondaryMasterChannel = 0;
  uint32_t syncState = 0;
  uint32_t syncStateFlags = 0;
  uint32_t syncEnabled = 0;
  uint32_t presenceMode = 0;
  uint32_t afTxMode = 0;
  uint32_t encryptionType = 0;

  // Sanitized invocation counters (atomic-friendly relaxed counters)
  uint32_t bssidSet = 0;
  uint32_t eidGet = 0, eidSet = 0;
  uint32_t metricGet = 0, metricSet = 0;
  uint32_t pcMaxGet = 0, pcCtrlSet = 0;
  uint32_t mchGet = 0, mchSet = 0;
  uint32_t smchGet = 0, smchSet = 0;
  uint32_t sstateGet = 0, sstateSet = 0;
  uint32_t rssiGet = 0, rssiSet = 0;
  uint32_t presGet = 0, presSet = 0;
  uint32_t senGet = 0, senSet = 0;
  uint32_t extGet = 0, extSet = 0;
  uint32_t sparamsGet = 0, sparamsSet = 0;
  uint32_t cseqGet = 0, cseqSet = 0;
  uint32_t tplSet = 0;
#if defined(ERHAI_STA_AWDL_DUALBAND)
  uint32_t tplLastLen = 0;
#endif
  uint32_t eparamsGet = 0, eparamsSet = 0;
  uint32_t ptrSet = 0;
  uint32_t afTxGet = 0, afTxSet = 0;
  uint32_t minRateGet = 0, minRateSet = 0;
  uint32_t encGet = 0, encSet = 0;
  uint32_t capGet = 0;
  uint32_t coexSet = 0;
  uint32_t psfSet = 0;
#if defined(ERHAI_STA_AWDL_RADIO)
  uint32_t oobSet = 0;
  uint32_t advSet = 0;
#endif
  uint32_t nullArgs = 0;
};

inline void loadU32(const void *p, size_t off, uint32_t &out)
{
  memcpy(&out, static_cast<const uint8_t *>(p) + off, sizeof out);
}

inline void storeU32(void *p, size_t off, uint32_t val)
{
  memcpy(static_cast<uint8_t *>(p) + off, &val, sizeof val);
}

inline void storeU16(void *p, size_t off, uint16_t val)
{
  memcpy(static_cast<uint8_t *>(p) + off, &val, sizeof val);
}

// 125: apple80211_awdl_bssid (16 B): +0x00 version(u32), +0x04 bssid[6], +0x0a bssid_old[6]
inline bool handleSetBssid(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  const auto *b = static_cast<const uint8_t *>(arg);
  memcpy(s.awdlBssid, b + 0x04, 6);
  memcpy(s.awdlBssidOld, b + 0x0a, 6);
  uint8_t acc = 0;
  for (size_t i = 0; i < 6; ++i) acc |= s.awdlBssid[i];
  s.bssidNz = acc ? 1u : 0u;
  ++s.bssidSet;
  return true;
}

// 122: apple80211_awdl_election_id (8 B): +0x00 version(u32), +0x04 election_id(u32)
inline bool handleSetElectionId(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  loadU32(arg, 0x04, s.electionId);
  ++s.eidSet;
  return true;
}

inline bool handleGetElectionId(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  storeU32(arg, 0x04, s.electionId);
  ++s.eidGet;
  return true;
}

// 126: apple80211_awdl_election_metric (12 B): +0x00 version(u32), +0x04 metric(u32), +0x08 set_flag(u8)
inline bool handleSetElectionMetric(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  loadU32(arg, 0x04, s.electionMetric);
  s.electionMetricFlag = static_cast<const uint8_t *>(arg)[0x08];
  ++s.metricSet;
  return true;
}

inline bool handleGetElectionMetric(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  storeU32(arg, 0x04, s.electionMetric);
  static_cast<uint8_t *>(arg)[0x08] = s.electionMetricFlag;
  ++s.metricGet;
  return true;
}

// 130: apple80211_peer_cache_maximum_size (8 B): +0x00 version(u32), +0x04 max_peers(u32)
inline bool handleGetPeerCacheMaxSize(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  storeU32(arg, 0x04, kDefaultMaxPeerCache);
  ++s.pcMaxGet;
  return true;
}

// 132: apple80211_awdl_master_channel (8 B): +0x00 version(u32), +0x04 master_channel(u32)
inline bool handleSetMasterChannel(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  loadU32(arg, 0x04, s.masterChannel);
  ++s.mchSet;
  return true;
}

inline bool handleGetMasterChannel(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  storeU32(arg, 0x04, s.masterChannel);
  ++s.mchGet;
  return true;
}

// 205: apple80211_awdl_secondary_master_channel (>= 8 B): +0x00 version(u32), +0x04 channel(u32)
inline bool handleSetSecondaryMasterChannel(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  loadU32(arg, 0x04, s.secondaryMasterChannel);
  ++s.smchSet;
  return true;
}

inline bool handleGetSecondaryMasterChannel(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  storeU32(arg, 0x04, s.secondaryMasterChannel);
  ++s.smchGet;
  return true;
}

// 134: apple80211_awdl_sync_state (20 B): +0x00 version(u32), +0x04 state(u32), +0x08 bssid[6], +0x10 flags(u32)
inline bool handleSetSyncState(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  loadU32(arg, 0x04, s.syncState);
  memcpy(s.syncStateBssid, static_cast<const uint8_t *>(arg) + 0x08, 6);
  loadU32(arg, 0x10, s.syncStateFlags);
  ++s.sstateSet;
  return true;
}

inline bool handleGetSyncState(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  storeU32(arg, 0x04, s.syncState);
  memcpy(static_cast<uint8_t *>(arg) + 0x08, s.syncStateBssid, 6);
  storeU32(arg, 0x10, s.syncStateFlags);
  ++s.sstateGet;
  return true;
}

// 135: apple80211_awdl_election_rssi_thresholds (20 B): +0x00 version(u32), +0x04..+0x13 thresholds
inline bool handleSetElectionRssiThresholds(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  memcpy(s.rssiThresholds, static_cast<const uint8_t *>(arg) + 0x04, sizeof s.rssiThresholds);
  ++s.rssiSet;
  return true;
}

inline bool handleGetElectionRssiThresholds(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  memcpy(static_cast<uint8_t *>(arg) + 0x04, s.rssiThresholds, sizeof s.rssiThresholds);
  ++s.rssiGet;
  return true;
}

// 136: apple80211_awdl_presence_mode (8 B): +0x00 version(u32), +0x04 mode(u32)
inline bool handleSetPresenceMode(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  loadU32(arg, 0x04, s.presenceMode);
  ++s.presSet;
  return true;
}

inline bool handleGetPresenceMode(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  storeU32(arg, 0x04, s.presenceMode);
  ++s.presGet;
  return true;
}

// 117: apple80211_awdl_sync_enabled (12 B): +0x00 version(u32), +0x04 reserved(u32), +0x08 enabled(u32)
inline bool handleSetSyncEnabled(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  loadU32(arg, 0x08, s.syncEnabled);
  ++s.senSet;
  return true;
}

inline bool handleGetSyncEnabled(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  storeU32(arg, 0x04, 0u);
  storeU32(arg, 0x08, s.syncEnabled);
  ++s.senGet;
  return true;
}

// 118: apple80211_awdl_extension_state_machine_parameter (20 B): +0x00 version(u32), +0x04..+0x13 4x u32
inline bool handleSetExtensionParams(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  memcpy(s.extParams, static_cast<const uint8_t *>(arg) + 0x04, sizeof s.extParams);
  ++s.extSet;
  return true;
}

inline bool handleGetExtensionParams(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  memcpy(static_cast<uint8_t *>(arg) + 0x04, s.extParams, sizeof s.extParams);
  ++s.extGet;
  return true;
}

// 213: apple80211_awdl_min_rate (8 B): +0x00 version(u32), +0x04 min_rate(u8)
inline bool handleSetMinRate(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  s.minRate = static_cast<const uint8_t *>(arg)[0x04];
  ++s.minRateSet;
  return true;
}

inline bool handleGetMinRate(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  static_cast<uint8_t *>(arg)[0x04] = s.minRate;
  ++s.minRateGet;
  return true;
}

// 341: apple80211_awdl_cap (8 B): +0x00 version(u16=1), +0x02 length(u16=8), +0x04 awdl_cap(u8=0)
inline bool handleGetSecondaryPayloadCaps(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  memset(arg, 0, 8);
  storeU16(arg, 0x00, 1u);
  storeU16(arg, 0x02, 8u);
  static_cast<uint8_t *>(arg)[0x04] = 0u;  // no FW offload claimed
  ++s.capGet;
  return true;
}

// 208: apple80211_awdl_af_tx_mode (>= 8 B): +0x00 version(u32), +0x04 mode(u32)
inline bool handleSetAfTxMode(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  loadU32(arg, 0x04, s.afTxMode);
  ++s.afTxSet;
  return true;
}

inline bool handleGetAfTxMode(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  storeU32(arg, 0x04, s.afTxMode);
  ++s.afTxGet;
  return true;
}

// 220: apple80211_encrypt (>= 8 B): +0x00 version(u32), +0x04 type(u32)
inline bool handleSetEncryptionType(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  loadU32(arg, 0x04, s.encryptionType);
  ++s.encSet;
  return true;
}

inline bool handleGetEncryptionType(State &s, void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
  storeU32(arg, 0x00, 1u);
  storeU32(arg, 0x04, s.encryptionType);
  ++s.encGet;
  return true;
}

// Variable / larger structs: only check non-null (and write version=1 on GET) so we never overread/overwrite.
inline bool handleSetSyncParams(State &s, const void *arg) { if (!arg) { ++s.nullArgs; return false; } ++s.sparamsSet; return true; }
inline bool handleGetSyncParams(State &s, void *arg) { if (!arg) { ++s.nullArgs; return false; } storeU32(arg, 0x00, 1u); ++s.sparamsGet; return true; }
inline bool handleSetChanSeq(State &s, const void *arg) { if (!arg) { ++s.nullArgs; return false; } ++s.cseqSet; return true; }
inline bool handleGetChanSeq(State &s, void *arg) { if (!arg) { ++s.nullArgs; return false; } storeU32(arg, 0x00, 1u); ++s.cseqGet; return true; }
inline bool handleSetSyncFrameTemplate(State &s, const void *arg)
{
  if (!arg) { ++s.nullArgs; return false; }
#if defined(ERHAI_STA_AWDL_DUALBAND)
  loadU32(arg, 0x04, s.tplLastLen);
#endif
  ++s.tplSet;
  return true;
}
inline bool handleSetElectionParams(State &s, const void *arg) { if (!arg) { ++s.nullArgs; return false; } ++s.eparamsSet; return true; }
inline bool handleGetElectionParams(State &s, void *arg) { if (!arg) { ++s.nullArgs; return false; } storeU32(arg, 0x00, 1u); ++s.eparamsGet; return true; }
inline bool handleSetPeerTrafficReg(State &s, const void *arg) { if (!arg) { ++s.nullArgs; return false; } ++s.ptrSet; return true; }
inline bool handleSetPeerCacheControl(State &s, const void *arg) { if (!arg) { ++s.nullArgs; return false; } ++s.pcCtrlSet; return true; }
inline bool handleSetP2pCoexProtection(State &s, const void *arg) { if (!arg) { ++s.nullArgs; return false; } ++s.coexSet; return true; }
inline bool handleSetPsfDwell(State &s, const void *arg) { if (!arg) { ++s.nullArgs; return false; } ++s.psfSet; return true; }
#if defined(ERHAI_STA_AWDL_RADIO)
// 225: apple80211_awdl_oob_request (pure IO80211AWDLProtocol vslot +0x11d8)
inline bool handleSetOobAutoRequest(State &s, const void *arg) { if (!arg) { ++s.nullArgs; return false; } ++s.oobSet; return true; }
// 229: APPLE80211_IOC_AWDL_AWDL_ADVERTISERS (awdl_peer_advert_add*)
inline bool handleSetAwdlAdvertisers(State &s, const void *arg) { if (!arg) { ++s.nullArgs; return false; } ++s.advSet; return true; }

// 151: apple80211_awdl_sync_frame_template (26C5035r updateSyncFrameTemplate):
// +0x00 version(u32), +0x04 length(u32), +0x08 payload(const uint8_t *)
inline bool extractSyncFrameTemplate(const void *arg, const uint8_t *&outPtr, uint32_t &outLen)
{
  outPtr = nullptr;
  outLen = 0;
  if (!arg) return false;
  uint32_t len = 0;
  const uint8_t *ptr = nullptr;
  memcpy(&len, static_cast<const uint8_t *>(arg) + 0x04, sizeof len);
  memcpy(&ptr, static_cast<const uint8_t *>(arg) + 0x08, sizeof ptr);
  if (!ptr || len == 0 || len > 512u) return false;
  outPtr = ptr;
  outLen = len;
  return true;
}
#endif

inline size_t formatSummary(const State &s, char *out, size_t cap)
{
  if (!out || cap == 0) return 0;
  const int n = snprintf(
      out, cap,
#if defined(ERHAI_STA_AWDL_RADIO)
      "bssid=%u bssid_nz=%u eid=%u/%u metric=%u/%u mch=%u/%u(v=%u) sstate=%u/%u(v=%u) "
      "sen=%u/%u(v=%u) cseq=%u/%u pres=%u/%u(v=%u) ext=%u/%u rssi=%u/%u minr=%u/%u(v=%u) "
      "tpl=%u(len=%u) epar=%u/%u ptr=%u cap=%u pcmax=%u pcctrl=%u coex=%u psf=%u spar=%u/%u smch=%u/%u(v=%u) aftx=%u/%u enc=%u/%u oob=%u adv=%u null=%u",
      s.bssidSet, unsigned(s.bssidNz), s.eidGet, s.eidSet, s.metricGet, s.metricSet,
      s.mchGet, s.mchSet, s.masterChannel, s.sstateGet, s.sstateSet, s.syncState,
      s.senGet, s.senSet, s.syncEnabled, s.cseqGet, s.cseqSet,
      s.presGet, s.presSet, s.presenceMode, s.extGet, s.extSet,
      s.rssiGet, s.rssiSet, s.minRateGet, s.minRateSet, unsigned(s.minRate),
      s.tplSet, s.tplLastLen, s.eparamsGet, s.eparamsSet, s.ptrSet, s.capGet, s.pcMaxGet, s.pcCtrlSet,
      s.coexSet, s.psfSet, s.sparamsGet, s.sparamsSet, s.smchGet, s.smchSet, s.secondaryMasterChannel,
      s.afTxGet, s.afTxSet, s.encGet, s.encSet, s.oobSet, s.advSet, s.nullArgs);
#elif defined(ERHAI_STA_AWDL_DUALBAND)
      "bssid=%u bssid_nz=%u eid=%u/%u metric=%u/%u mch=%u/%u(v=%u) sstate=%u/%u(v=%u) "
      "sen=%u/%u(v=%u) cseq=%u/%u pres=%u/%u(v=%u) ext=%u/%u rssi=%u/%u minr=%u/%u(v=%u) "
      "tpl=%u(len=%u) epar=%u/%u ptr=%u cap=%u pcmax=%u pcctrl=%u coex=%u psf=%u spar=%u/%u smch=%u/%u aftx=%u/%u enc=%u/%u null=%u",
      s.bssidSet, unsigned(s.bssidNz), s.eidGet, s.eidSet, s.metricGet, s.metricSet,
      s.mchGet, s.mchSet, s.masterChannel, s.sstateGet, s.sstateSet, s.syncState,
      s.senGet, s.senSet, s.syncEnabled, s.cseqGet, s.cseqSet,
      s.presGet, s.presSet, s.presenceMode, s.extGet, s.extSet,
      s.rssiGet, s.rssiSet, s.minRateGet, s.minRateSet, unsigned(s.minRate),
      s.tplSet, s.tplLastLen, s.eparamsGet, s.eparamsSet, s.ptrSet, s.capGet, s.pcMaxGet, s.pcCtrlSet,
      s.coexSet, s.psfSet, s.sparamsGet, s.sparamsSet, s.smchGet, s.smchSet,
      s.afTxGet, s.afTxSet, s.encGet, s.encSet, s.nullArgs);
#else
      "bssid=%u bssid_nz=%u eid=%u/%u metric=%u/%u mch=%u/%u(v=%u) sstate=%u/%u(v=%u) "
      "sen=%u/%u(v=%u) cseq=%u/%u pres=%u/%u(v=%u) ext=%u/%u rssi=%u/%u minr=%u/%u(v=%u) "
      "tpl=%u epar=%u/%u ptr=%u cap=%u pcmax=%u pcctrl=%u coex=%u psf=%u spar=%u/%u smch=%u/%u aftx=%u/%u enc=%u/%u null=%u",
      s.bssidSet, unsigned(s.bssidNz), s.eidGet, s.eidSet, s.metricGet, s.metricSet,
      s.mchGet, s.mchSet, s.masterChannel, s.sstateGet, s.sstateSet, s.syncState,
      s.senGet, s.senSet, s.syncEnabled, s.cseqGet, s.cseqSet,
      s.presGet, s.presSet, s.presenceMode, s.extGet, s.extSet,
      s.rssiGet, s.rssiSet, s.minRateGet, s.minRateSet, unsigned(s.minRate),
      s.tplSet, s.eparamsGet, s.eparamsSet, s.ptrSet, s.capGet, s.pcMaxGet, s.pcCtrlSet,
      s.coexSet, s.psfSet, s.sparamsGet, s.sparamsSet, s.smchGet, s.smchSet,
      s.afTxGet, s.afTxSet, s.encGet, s.encSet, s.nullArgs);
#endif
  return n > 0 ? (size_t(n) < cap ? size_t(n) : cap - 1) : 0;
}

}  // namespace erhai_sta_awdl_control
