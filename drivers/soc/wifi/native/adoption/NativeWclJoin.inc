// SPDX-License-Identifier: BSD-2-Clause-Patent
// Kernel glue bridging ErhaiAppleInfraInterface WCL join commands (442/433/434/444/425/438/3/372)
// and PianoWifi's level-7/8 WPA2-PSK/Open engine + WCL events (211/216/213/214).
// Included inside NativeStaOwner.inc when ERHAI_STA_WCL_JOIN is enabled.
#pragma once

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>

#include "PianoWifiAppleJoin.h"
#include "StaScan.h"
#include "StaWclJoin.h"

extern "C" {
int piano_wifi_net_menu_join_profile(const struct piano_wifi_profile *incoming);
int piano_wifi_user_control(uint32_t operation);
}

namespace erhai_sta_wcl_join {
struct PendingWclEvent {
  uint32_t kind;
  uint32_t generation;
  uint32_t status;
  uint8_t bssid[6];
};
}  // namespace erhai_sta_wcl_join

IOReturn ErhaiAppleInfraInterface::deliverWclJoinEvent(OSObject *target, void *arg0, void *, void *, void *)
{
  using namespace erhai_sta_wcl_join;
  auto *port = static_cast<ErhaiAppleInfraInterface *>(target);
  auto *ev = static_cast<PendingWclEvent *>(arg0);
  if (!port || !ev || __atomic_load_n(&port->retiringStation_, __ATOMIC_ACQUIRE)) return kIOReturnAborted;

  auto &st = port->wclJoin_;
  uint8_t bssid[6] = {};
  if (bssidNonZero(ev->bssid)) {
    memcpy(bssid, ev->bssid, 6);
    memcpy(st.activeBssid, bssid, 6);
    st.hasActiveBssid = 1u;
  } else if (st.hasActiveBssid) {
    memcpy(bssid, st.activeBssid, 6);
  }

  auto *sky = static_cast<IO80211SkywalkInterface *>(port);
  if (ev->kind == PIANO_WIFI_JOIN_EVT_ASSOC_DONE) {
    uint8_t msg211[kEvent211Bytes];
    buildEvent211Assoc(msg211, 0u, 0u, false, bssid);
    sky->postMessage(kEventAuthAssocComplete, msg211, sizeof msg211, true);
    __atomic_fetch_add(&st.ev211, 1u, __ATOMIC_RELAXED);
    st.assocNotified = 1u;

    uint8_t msg216[kEvent216Bytes];
    buildEvent216LinkStatus(msg216, bssid, true, false, 0u);
    sky->postMessage(kEventLinkStatusInd, msg216, sizeof msg216, true);
    __atomic_fetch_add(&st.ev216Up, 1u, __ATOMIC_RELAXED);
  } else if (ev->kind == PIANO_WIFI_JOIN_EVT_CONNECT_COMPLETE) {
    if (!st.assocNotified) {
      uint8_t msg211[kEvent211Bytes];
      buildEvent211Assoc(msg211, 0u, 0u, false, bssid);
      sky->postMessage(kEventAuthAssocComplete, msg211, sizeof msg211, true);
      __atomic_fetch_add(&st.ev211, 1u, __ATOMIC_RELAXED);
      st.assocNotified = 1u;

      uint8_t msg216[kEvent216Bytes];
      buildEvent216LinkStatus(msg216, bssid, true, false, 0u);
      sky->postMessage(kEventLinkStatusInd, msg216, sizeof msg216, true);
      __atomic_fetch_add(&st.ev216Up, 1u, __ATOMIC_RELAXED);
    }
    uint8_t msg213[kEvent213Bytes];
    buildEvent213ConnectComplete(msg213, 0u, 0u);
    sky->postMessage(kEventConnectComplete, msg213, sizeof msg213, true);
    __atomic_fetch_add(&st.ev213, 1u, __ATOMIC_RELAXED);
  } else if (ev->kind == PIANO_WIFI_JOIN_EVT_JOIN_FAILED) {
    const uint16_t code = ev->status ? uint16_t(ev->status) : 1u;
    if (!st.assocNotified) {
      uint8_t msg211[kEvent211Bytes];
      buildEvent211Assoc(msg211, code, code, false, bssid);
      sky->postMessage(kEventAuthAssocComplete, msg211, sizeof msg211, true);
      __atomic_fetch_add(&st.ev211, 1u, __ATOMIC_RELAXED);
    }
    uint8_t msg213[kEvent213Bytes];
    buildEvent213ConnectComplete(msg213, code, code);
    sky->postMessage(kEventConnectComplete, msg213, sizeof msg213, true);
    __atomic_fetch_add(&st.ev213, 1u, __ATOMIC_RELAXED);
    st.assocNotified = 0u;
  } else if (ev->kind == PIANO_WIFI_JOIN_EVT_DISCONNECTED) {
    if (st.assocNotified) {
      uint8_t msg216[kEvent216Bytes];
      buildEvent216LinkStatus(msg216, bssid, false, false, ev->status);
      sky->postMessage(kEventLinkStatusInd, msg216, sizeof msg216, true);
      __atomic_fetch_add(&st.ev216Down, 1u, __ATOMIC_RELAXED);
      st.assocNotified = 0u;
    }
  }
  return kIOReturnSuccess;
}

void ErhaiAppleInfraInterface::onRadioJoinEvent(void *ctx, uint32_t kind, uint32_t generation,
                                                uint32_t status, const uint8_t bssid[6])
{
  auto *port = static_cast<ErhaiAppleInfraInterface *>(ctx);
  if (!port || __atomic_load_n(&port->retiringStation_, __ATOMIC_ACQUIRE)) return;
  IOWorkLoop *loop = port->bsdLoop_;
  if (!loop) return;
  erhai_sta_wcl_join::PendingWclEvent ev{};
  ev.kind = kind;
  ev.generation = generation;
  ev.status = status;
  if (bssid) memcpy(ev.bssid, bssid, 6);
  (void)loop->runAction(deliverWclJoinEvent, port, &ev);
}

IOReturn ErhaiAppleInfraInterface::handleWclAssociate(const apple80211AssocCandidates *req)
{
  using namespace erhai_sta_wcl_join;
  // Keep sanitized structural telemetry in PianoAppleWifiAssocProbe unchanged.
  (void)erhai_sta_assoc_probe::observeAssoc(assocProbe_, req);

  __atomic_fetch_add(&wclJoin_.calls, 1u, __ATOMIC_RELAXED);

  struct piano_wifi_profile profile{};
  uint8_t bssid[6] = {};
  uint32_t failReason = kFailNone;
  if (!parseWclAssociateToProfile(req, profile, bssid, failReason)) {
    wipeBytes(&profile, sizeof profile);
    __atomic_store_n(&wclJoin_.lastFail, failReason, __ATOMIC_RELAXED);
    __atomic_fetch_add(&wclJoin_.rejected, 1u, __ATOMIC_RELAXED);
    return kIOReturnUnsupported;
  }

  wclJoin_.assocNotified = 0u;
  if (bssidNonZero(bssid)) {
    memcpy(wclJoin_.activeBssid, bssid, 6);
    wclJoin_.hasActiveBssid = 1u;
  }

  const int rc = piano_wifi_net_menu_join_profile(&profile);
  wipeBytes(&profile, sizeof profile);
  if (rc != 0) {
    __atomic_store_n(&wclJoin_.lastFail, kFailRadio, __ATOMIC_RELAXED);
    __atomic_store_n(&wclJoin_.lastRadioErr, uint32_t(rc), __ATOMIC_RELAXED);
    __atomic_fetch_add(&wclJoin_.rejected, 1u, __ATOMIC_RELAXED);
    return kIOReturnNotReady;
  }
  __atomic_store_n(&wclJoin_.lastFail, kFailNone, __ATOMIC_RELAXED);
  __atomic_store_n(&wclJoin_.lastRadioErr, 0u, __ATOMIC_RELAXED);
  __atomic_fetch_add(&wclJoin_.accepted, 1u, __ATOMIC_RELAXED);
  return kIOReturnSuccess;
}

IOReturn ErhaiAppleInfraInterface::handleWclBssInfo(apple80211_beacon_msg *reply)
{
  using namespace erhai_sta_wcl_join;
  __atomic_fetch_add(&wclJoin_.bssInfoCalls, 1u, __ATOMIC_RELAXED);
  if (!reply) return kIOReturnBadArgument;

  struct piano_wifi_assoc_snapshot snap{};
  const bool haveSnap = (piano_wifi_assoc_snapshot(&snap) == 0 &&
                         snap.version == PIANO_WIFI_ASSOC_SNAPSHOT_VERSION);
  uint8_t targetBssid[6] = {};
  if (haveSnap && bssidNonZero(snap.bssid)) {
    memcpy(targetBssid, snap.bssid, 6);
  } else if (wclJoin_.hasActiveBssid && bssidNonZero(wclJoin_.activeBssid)) {
    memcpy(targetBssid, wclJoin_.activeBssid, 6);
  } else {
    return kIOReturnNotReady;
  }

  // First try exact match from PianoWifi's published scan cache (preserves full RSN IE / rates / capability).
  bool matched = false;
  IOService *wifi = IOService::copyMatchingService(IOService::serviceMatching("PianoWifi"));
  OSObject *prop = wifi ? wifi->copyProperty("piano-wifi-scan") : nullptr;
  OSArray *list = OSDynamicCast(OSArray, prop);
  if (list) {
    for (unsigned i = 0; i < list->getCount() && i < pianowifi::kScanEntriesMax; ++i) {
      OSDictionary *d = OSDynamicCast(OSDictionary, list->getObject(i));
      erhai_sta_scan::pw::Bss b{};
      if (!d || !erhai_sta_scan::readEntry(d, b)) continue;
      if (memcmp(b.bssid, targetBssid, 6) == 0) {
        if (erhai_sta_scan::buildRecord(b, reinterpret_cast<uint8_t *>(reply)) > 0) {
          __atomic_fetch_add(&wclJoin_.bssInfoScanHit, 1u, __ATOMIC_RELAXED);
          matched = true;
        }
        break;
      }
    }
  }
  OSSafeReleaseNULL(prop);
  OSSafeReleaseNULL(wifi);
  if (matched) return kIOReturnSuccess;

  // Fallback: synthesize minimal valid BeaconMetaData + SSID element from assoc snapshot.
  erhai_sta_scan::pw::Bss fb{};
  memcpy(fb.bssid, targetBssid, 6);
  if (haveSnap) {
    fb.freq = snap.frequency_mhz;
    fb.channel = uint16_t(snap.channel);
    fb.rssi = snap.rssi_dbm ? snap.rssi_dbm : -55;
    fb.ssidLength = snap.ssid_length <= pianowifi::kSsidMax ? uint8_t(snap.ssid_length) : uint8_t(pianowifi::kSsidMax);
    memcpy(fb.ssid, snap.ssid, fb.ssidLength);
    fb.capability = (snap.auth_type >= 2u) ? 0x0011u : 0x0001u;
  }
  if (erhai_sta_scan::buildRecord(fb, reinterpret_cast<uint8_t *>(reply)) == 0) return kIOReturnNotReady;
  __atomic_fetch_add(&wclJoin_.bssInfoFallback, 1u, __ATOMIC_RELAXED);
  return kIOReturnSuccess;
}

IOReturn ErhaiAppleInfraInterface::handleWclTrafficCounters(apple80211_wcl_traffic_counters *reply)
{
  using namespace erhai_sta_wcl_join;
  __atomic_fetch_add(&wclJoin_.trafficCalls, 1u, __ATOMIC_RELAXED);
  if (!reply) return kIOReturnBadArgument;
  const auto qst = queues_.statistics();
  uint64_t nowNs = 0u;
  absolutetime_to_nanoseconds(mach_absolute_time(), &nowNs);
  buildTrafficCounters(reinterpret_cast<uint8_t *>(reply), uint64_t(qst.txCompleted),
                       uint64_t(qst.rxDelivered), nowNs);
  return kIOReturnSuccess;
}

IOReturn ErhaiAppleInfraInterface::handleBeaconInfo(apple80211_beacon_info_t *reply)
{
  using namespace erhai_sta_wcl_join;
  __atomic_fetch_add(&wclJoin_.beaconInfoCalls, 1u, __ATOMIC_RELAXED);
  if (!reply) return kIOReturnBadArgument;
  struct piano_wifi_assoc_snapshot snap{};
  const bool haveSnap = (piano_wifi_assoc_snapshot(&snap) == 0 &&
                         snap.version == PIANO_WIFI_ASSOC_SNAPSHOT_VERSION);
  uint8_t bssid[6] = {};
  if (haveSnap && bssidNonZero(snap.bssid)) {
    memcpy(bssid, snap.bssid, 6);
  } else if (wclJoin_.hasActiveBssid && bssidNonZero(wclJoin_.activeBssid)) {
    memcpy(bssid, wclJoin_.activeBssid, 6);
  } else {
    return kIOReturnNotReady;
  }
  const uint32_t ssidLen = (haveSnap && snap.ssid_length <= 32u) ? snap.ssid_length : 0u;
  const uint16_t cap = (haveSnap && snap.auth_type >= 2u) ? 0x0011u : 0x0001u;
  (void)buildBeaconInfo(reinterpret_cast<uint8_t *>(reply), bssid, haveSnap ? snap.ssid : nullptr, ssidLen, cap);
  return kIOReturnSuccess;
}

IOReturn ErhaiAppleInfraInterface::handleLqmStatistics(apple80211_lqm_statistics *reply)
{
  using namespace erhai_sta_wcl_join;
  __atomic_fetch_add(&wclJoin_.lqmStatsCalls, 1u, __ATOMIC_RELAXED);
  if (!reply) return kIOReturnBadArgument;
  struct piano_wifi_assoc_snapshot snap{};
  const bool haveSnap = (piano_wifi_assoc_snapshot(&snap) == 0 &&
                         snap.version == PIANO_WIFI_ASSOC_SNAPSHOT_VERSION);
  const int32_t rssi = (haveSnap && snap.rssi_dbm != 0) ? snap.rssi_dbm : -55;
  const auto qst = queues_.statistics();
  const uint32_t tick = __atomic_add_fetch(&wclJoin_.lqmTick, 10u, __ATOMIC_RELAXED);
  const uint32_t prevRx = __atomic_load_n(&wclJoin_.lqmLastRxFrames, __ATOMIC_RELAXED);
  const uint32_t nextRx = (qst.rxDelivered > prevRx) ? qst.rxDelivered : (prevRx + 1u);
  __atomic_store_n(&wclJoin_.lqmLastRxFrames, nextRx, __ATOMIC_RELAXED);
  buildLqmStatistics(reinterpret_cast<uint8_t *>(reply), qst.txCompleted, qst.rxDelivered, rssi, tick, tick, nextRx);
  return kIOReturnSuccess;
}

void ErhaiAppleInfraInterface::maybePostWclLqmHeartbeat()
{
  using namespace erhai_sta_wcl_join;
  if (!bsdAttached_ || !wifiLinkUp_ || !wclJoin_.assocNotified ||
      __atomic_load_n(&retiringStation_, __ATOMIC_ACQUIRE))
    return;
  // observeBsdAttachment ticks every 500 ms -> post every 10 ticks = 5 s (keeps WCLNetManager::assocTimerAction's
  // 60,001 ms <missed beacons timeout> watchdog fed even if IO80211LQMData's timer is inactive).
  if (++wclJoin_.lqmPollTicks < 10u) return;
  wclJoin_.lqmPollTicks = 0u;
  const uint32_t statsNow = __atomic_load_n(&wclJoin_.lqmStatsCalls, __ATOMIC_RELAXED);
  if (statsNow != wclJoin_.lqmPrevStatsCalls) {
    wclJoin_.lqmPrevStatsCalls = statsNow;
    return;  // IO80211LQMData already polled getLQM_STATISTICS and posted Event 39 itself.
  }
  struct piano_wifi_assoc_snapshot snap{};
  const bool haveSnap = (piano_wifi_assoc_snapshot(&snap) == 0 &&
                         snap.version == PIANO_WIFI_ASSOC_SNAPSHOT_VERSION);
  const int32_t rssi = (haveSnap && snap.rssi_dbm != 0) ? snap.rssi_dbm : -55;
  const auto qst = queues_.statistics();
  const uint32_t prevRx = __atomic_load_n(&wclJoin_.lqmLastRxFrames, __ATOMIC_RELAXED);
  const uint32_t rxDelta = (qst.rxDelivered > prevRx) ? (qst.rxDelivered - prevRx) : 1u;
  __atomic_store_n(&wclJoin_.lqmLastRxFrames, qst.rxDelivered, __ATOMIC_RELAXED);
  uint8_t lqmEv[kEventLqmBytes];
  buildLqmEventData(lqmEv, rssi, 10u, 10u, rxDelta);
  static_cast<IO80211SkywalkInterface *>(this)->postMessage(kEventLqm, lqmEv, sizeof lqmEv, true);
  __atomic_fetch_add(&wclJoin_.lqmEventsPosted, 1u, __ATOMIC_RELAXED);
}

IOReturn ErhaiAppleInfraInterface::handleWclLinkUpDone()
{
  __atomic_fetch_add(&wclJoin_.linkUpDoneCalls, 1u, __ATOMIC_RELAXED);
  return kIOReturnSuccess;
}

IOReturn ErhaiAppleInfraInterface::handleWclLeaveNetwork()
{
  using namespace erhai_sta_wcl_join;
  __atomic_fetch_add(&wclJoin_.leaveCalls, 1u, __ATOMIC_RELAXED);
  (void)piano_wifi_user_control(PIANO_WIFI_USER_LEAVE);
  if (bsdLoop_) {
    PendingWclEvent ev{};
    ev.kind = PIANO_WIFI_JOIN_EVT_DISCONNECTED;
    if (wclJoin_.hasActiveBssid) memcpy(ev.bssid, wclJoin_.activeBssid, 6);
    (void)bsdLoop_->runAction(deliverWclJoinEvent, this, &ev);
  }
  return kIOReturnSuccess;
}

IOReturn ErhaiAppleInfraInterface::handleWclJoinAbort()
{
  using namespace erhai_sta_wcl_join;
  __atomic_fetch_add(&wclJoin_.abortCalls, 1u, __ATOMIC_RELAXED);
  (void)piano_wifi_user_control(PIANO_WIFI_USER_LEAVE);
  wclJoin_.assocNotified = 0u;
  uint32_t zero = 0u;
  static_cast<IO80211SkywalkInterface *>(this)->postMessage(kEventJoinAbort, &zero, sizeof zero, true);
  __atomic_fetch_add(&wclJoin_.ev214, 1u, __ATOMIC_RELAXED);
  return kIOReturnSuccess;
}

IOReturn ErhaiAppleInfraInterface::handleCipherKey(apple80211_key *key)
{
  return erhai_sta_wcl_join::observeCipherKey(wclJoin_, key);
}

IOReturn ErhaiAppleInfraInterface::handleBssBlacklist()
{
  __atomic_fetch_add(&wclJoin_.blacklistCalls, 1u, __ATOMIC_RELAXED);
  return kIOReturnSuccess;
}

IOReturn ErhaiAppleInfraInterface::handleWclExtendedBssInfo(apple80211_extended_bss_info *reply)
{
  using namespace erhai_sta_wcl_join;
  __atomic_fetch_add(&wclJoin_.extBssCalls, 1u, __ATOMIC_RELAXED);
  if (!reply) return kIOReturnBadArgument;
  memset(reply, 0, kExtendedBssInfoBytes);
  return kIOReturnSuccess;
}

IOReturn ErhaiAppleInfraInterface::handleWclAuxSet()
{
  __atomic_fetch_add(&wclJoin_.auxSetCalls, 1u, __ATOMIC_RELAXED);
  return kIOReturnSuccess;
}
