// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests (ASan+UBSan) for idle AWDL standby, peer inactivity decay, PSF/MIF cadence backoff,
// and STA Power Save (WMI_STA_PS_MODE) coexistence policy in WifiAwdlBridge.h.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "WifiAwdlBridge.h"

namespace {

using namespace sm8750wifi;

struct PsTestRadio {
  std::vector<uint32_t> wmiCmds;
  uint32_t wmiPerStep = 0;
  uint32_t rxFilterCalls = 0;
  bool failNextRxFilterOff = false;
  uint32_t rxFilterOffAllowed = 0xffffffffu;

  static int sendWmi(void *ctx, const uint8_t *buf, uint32_t len)
  {
    auto *r = static_cast<PsTestRadio *>(ctx);
    assert(len >= 4u);
    r->wmiCmds.push_back(wmiGet(buf, 0));
    ++r->wmiPerStep;
    return 1;
  }

  static bool setRxFilter(void *ctx, uint32_t, bool awdlRx)
  {
    auto *r = static_cast<PsTestRadio *>(ctx);
    ++r->rxFilterCalls;
    if (!awdlRx) {
      if (r->failNextRxFilterOff) {
        r->failNextRxFilterOff = false;
        return false;
      }
      if (r->rxFilterOffAllowed == 0u) return false;
      if (r->rxFilterOffAllowed != 0xffffffffu) --r->rxFilterOffAllowed;
    }
    return true;
  }
};

void pushHttPeer(HttRx &htt, bool unmapped, uint32_t vdevId, uint32_t peerId,
                 uint32_t hwPeerId, uint32_t astHash, const uint8_t mac[6])
{
  HttPeerMap &ev = htt.peer[htt.peerEvents % kHttPeerMapsKept];
  ev = HttPeerMap{};
  ev.unmapped = unmapped;
  ev.vdevId = vdevId;
  ev.peerId = peerId;
  ev.hwPeerId = hwPeerId;
  ev.astHash = astHash;
  ev.hasSearch = !unmapped;
  macCopy(ev.mac, mac);
  ++htt.peerEvents;
}

void feedVdevStartResp(WifiAwdlBridge &b, uint32_t vdevId, uint32_t status, uint64_t hostUs)
{
  uint8_t buf[64] = {};
  WmiWriter w;
  wmiBegin(w, buf, sizeof buf, kWmiEvtVdevStartResp);
  uint8_t *p = wmiStruct(w, kWmiTagVdevStartRespEvent, 4);
  wmiPut(p, 0, vdevId);
  wmiPut(p, 3, status);
  const uint32_t len = wmiEnd(w);
  assert(b.onWmiEvent(kWmiEvtVdevStartResp, buf + 4, len - 4, hostUs));
}

void feedVdevStopped(WifiAwdlBridge &b, uint32_t vdevId, uint64_t hostUs)
{
  uint8_t buf[64] = {};
  WmiWriter w;
  wmiBegin(w, buf, sizeof buf, kWmiEvtVdevStopped);
  uint8_t *p = wmiStruct(w, kWmiTagVdevStoppedEvent, 1);
  wmiPut(p, 0, vdevId);
  const uint32_t len = wmiEnd(w);
  assert(b.onWmiEvent(kWmiEvtVdevStopped, buf + 4, len - 4, hostUs));
}

void feedPeerDeleteResp(WifiAwdlBridge &b, uint32_t vdevId, const uint8_t mac[6], uint64_t hostUs)
{
  uint8_t buf[64] = {};
  WmiWriter w;
  wmiBegin(w, buf, sizeof buf, kWmiEvtPeerDeleteResp);
  uint8_t *p = wmiStruct(w, kWmiTagPeerDeleteRespEvent, 3);
  wmiPut(p, 0, vdevId);
  std::memcpy(p + 4, mac, 6);
  const uint32_t len = wmiEnd(w);
  assert(b.onWmiEvent(kWmiEvtPeerDeleteResp, buf + 4, len - 4, hostUs));
}

void feedVdevDeleteResp(WifiAwdlBridge &b, uint32_t vdevId, uint64_t hostUs)
{
  uint8_t buf[64] = {};
  WmiWriter w;
  wmiBegin(w, buf, sizeof buf, kWmiEvtVdevDeleteResp);
  uint8_t *p = wmiStruct(w, kWmiTagVdevDeleteRespEvent, 2);
  wmiPut(p, 0, vdevId);
  const uint32_t len = wmiEnd(w);
  assert(b.onWmiEvent(kWmiEvtVdevDeleteResp, buf + 4, len - 4, hostUs));
}

uint32_t makeAwdlMgmtRx(uint8_t *buf, uint32_t cap, const uint8_t srcMac[6], uint64_t tsf)
{
  WmiWriter w;
  wmiBegin(w, buf, cap, kWmiEvtMgmtRx);
  uint8_t *hdr = wmiStruct(w, kWmiTagMgmtRxHeader, 17);
  wmiPut(hdr, 0, 149);
  wmiPut(hdr, 1, 35);
  wmiPut(hdr, 2, 6000);
  wmiPut(hdr, 4, 48);
  wmiPut(hdr, 5, 0);
  wmiPut(hdr, 11, uint32_t(-55));
  wmiPut(hdr, 13, uint32_t(tsf & 0xffffffffu));
  wmiPut(hdr, 14, uint32_t(tsf >> 32));
  wmiPut(hdr, 16, 5745);
  uint8_t *arr = wmiTlv(w, kWmiTagArrayByte, 48);
  std::memset(arr, 0, 48);
  arr[0] = 0xd0u;
  for (unsigned i = 0; i < 6; ++i) arr[4 + i] = 0xffu;
  macCopy(arr + 10, srcMac);
  macCopy(arr + 16, kAwdlDefaultBssid);
  arr[24] = kAwdlActionCategoryVendor;
  arr[25] = 0x00u;
  arr[26] = 0x17u;
  arr[27] = 0xf2u;
  arr[28] = kAwdlActionType;
  arr[29] = kAwdlActionVersion;
  arr[30] = kAwdlActionSubtypePsf;
  return wmiEnd(w);
}

void completeMgmtSlots(WifiAwdlBridge &b, const AwdlBridgeIo &io, uint64_t nowMs,
                       uint32_t dataStatus = kWmiMgmtTxStatusOk)
{
  for (uint32_t i = 0; i < kAwdlMgmtBufCount; ++i) {
    if (!b.mgmtSlots[i].busy || b.mgmtSlots[i].retryWait) continue;
    WmiWriter cw;
    uint8_t ev[64] = {};
    wmiBegin(cw, ev, sizeof ev, kWmiEvtMgmtTxCompletion);
    uint8_t *p = wmiStruct(cw, kWmiTagMgmtTxComplEvent, 5);
    wmiPut(p, 0, b.mgmtSlots[i].descId);
    wmiPut(p, 1, i >= kAwdlActionSlotCount ? dataStatus : kWmiMgmtTxStatusOk);
    const uint32_t elen = wmiEnd(cw);
    assert(b.onWmiEvent(kWmiEvtMgmtTxCompletion, ev + 4, elen - 4, nowMs * 1000, &io, nowMs));
  }
}

void makePsfTemplate(uint8_t out[64], const uint8_t selfMac[6], uint8_t subtype = kAwdlActionSubtypePsf)
{
  std::memset(out, 0, 64);
  out[0] = 0xd0u;
  for (unsigned i = 0; i < 6; ++i) out[4 + i] = 0xffu;
  macCopy(out + 10, selfMac);
  macCopy(out + 16, kAwdlDefaultBssid);
  out[24] = kAwdlActionCategoryVendor;
  out[25] = 0x00u;
  out[26] = 0x17u;
  out[27] = 0xf2u;
  out[28] = kAwdlActionType;
  out[29] = kAwdlActionVersion;
  out[30] = subtype;
}

void bringUpToRunning(WifiAwdlBridge &b, HttRx &htt, PsTestRadio &radio, const AwdlBridgeIo &io,
                      uint64_t &t, const uint8_t selfMac[6])
{
  sm8750_wifi_awdl_config cfg{};
  cfg.enabled = 1;
  cfg.sync_enabled = 1;
  cfg.master_channel = 149;
  macCopy(cfg.self_mac, selfMac);
  macCopy(cfg.bssid, kAwdlDefaultBssid);
  b.setDesiredConfig(cfg);

  auto tick = [&] {
    ++t;
    radio.wmiPerStep = 0;
    b.step(io, t, t * 1000, &htt);
  };
  for (int i = 0; i < 20 && b.state != AwdlState::WaitingBssMap; ++i) {
    tick();
    assert(b.blocksStaPs(t));
  }
  pushHttPeer(htt, false, kAwdlVdevId, 12, 0x102, 0x1, kAwdlDefaultBssid);
  for (int i = 0; i < 10 && b.state != AwdlState::WaitingStartResp; ++i) {
    tick();
    assert(b.blocksStaPs(t));
  }
  feedVdevStartResp(b, kAwdlVdevId, 0, t * 1000);
  for (int i = 0; i < 10 && b.state != AwdlState::Running; ++i) {
    tick();
    assert(b.blocksStaPs(t));
  }
  assert(b.state == AwdlState::Running);
}

void testIdleStandbyPsAndBeaconBackoff()
{
  static_assert(kStaPsIdleMs == 100u, "STA PS inactivity timer must match mac80211 100 ms default");
  const uint32_t memBytes = 256 * 1024;
  uint8_t *mem = static_cast<uint8_t *>(std::aligned_alloc(4096, memBytes));
  std::memset(mem, 0, memBytes);
  Arena arena;
  arenaInit(arena, mem, 0x99000000ull, memBytes);

  auto *bridge = new WifiAwdlBridge();
  HttRx htt;
  PsTestRadio radio;
  AwdlBridgeIo io{&radio, PsTestRadio::sendWmi, nullptr, nullptr, nullptr, nullptr, PsTestRadio::setRxFilter};

  // 1. AWDL Off -> STA PS is allowed immediately.
  assert(!staPsBlockedByAwdl(nullptr, 1000));
  assert(!staPsBlockedByAwdl(bridge, 1000));
  assert(bridge->initDma(arena));
  bridge->setRadioReady(true, 2, 0);
  assert(!bridge->blocksStaPs(1000));

  const uint8_t selfMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  uint8_t psf[64] = {};
  makePsfTemplate(psf, selfMac, kAwdlActionSubtypePsf);
  bridge->setSyncTemplate(psf, sizeof psf, kAwdlDefaultSyncIntervalMs);

  // 2. Bringup keeps STA PS blocked; Running starts in kAwdlBringupGraceMs discovery burst (112 ms PSF).
  uint64_t t = 1000;
  bringUpToRunning(*bridge, htt, radio, io, t, selfMac);
  const uint64_t runningAt = t;
  assert(bridge->runningSinceMs == runningAt);
  assert(bridge->isDiscoveryBurst(t) && !bridge->isIdleStandby(t) && bridge->blocksStaPs(t));
  assert(bridge->effectiveSyncIntervalMs(t) == kAwdlDefaultSyncIntervalMs);

  // First PSF inside discovery grace uses active cadence (112 ms) and is not marked idleBeacon.
  ++t;
  bridge->step(io, t, t * 1000, &htt);
  assert(bridge->mgmtInFlight == 1u && !bridge->mgmtSlots[0].idleBeacon);
  assert(bridge->nextSyncTxMs == t + kAwdlDefaultSyncIntervalMs);
  completeMgmtSlots(*bridge, io, t);

  // Still inside discovery grace 1 ms before expiry.
  t = runningAt + kAwdlBringupGraceMs - 1u;
  assert(bridge->blocksStaPs(t) && !bridge->isIdleStandby(t));

  // 3. Once kAwdlBringupGraceMs elapses with 0 peers -> idle standby: STA PS allowed + 1000 ms PSF backoff.
  t = runningAt + kAwdlBringupGraceMs;
  assert(bridge->isIdleStandby(t) && !bridge->blocksStaPs(t) && !staPsBlockedByAwdl(bridge, t));
  assert(bridge->effectiveSyncIntervalMs(t) == kAwdlIdleSyncIntervalMs);

  // Transmitting an idle 1 Hz PSF beacon must NOT flap blocksStaPs() while in flight or on completion.
  bridge->step(io, t, t * 1000, &htt);
  assert(bridge->mgmtInFlight == 1u && bridge->mgmtSlots[0].idleBeacon);
  assert(bridge->nextSyncTxMs == t + kAwdlIdleSyncIntervalMs);
  assert(!bridge->blocksStaPs(t) && bridge->isIdleStandby(t) && !bridge->needsFastWake());
  completeMgmtSlots(*bridge, io, t + 2u);
  assert(bridge->mgmtInFlight == 0u && !bridge->mgmtSlots[0].idleBeacon);
  assert(!bridge->blocksStaPs(t + 2u) && bridge->nextWakeMs(t + 2u) == t + kAwdlIdleSyncIntervalMs);

  delete bridge;
  std::free(mem);
}

void testPeerJoinDataKeepaliveAndIdleDecay()
{
  const uint32_t memBytes = 256 * 1024;
  uint8_t *mem = static_cast<uint8_t *>(std::aligned_alloc(4096, memBytes));
  std::memset(mem, 0, memBytes);
  Arena arena;
  arenaInit(arena, mem, 0x9a000000ull, memBytes);

  auto *bridge = new WifiAwdlBridge();
  HttRx htt;
  PsTestRadio radio;
  AwdlBridgeIo io{&radio, PsTestRadio::sendWmi, nullptr, nullptr, nullptr, nullptr, PsTestRadio::setRxFilter};
  assert(bridge->initDma(arena));
  bridge->setRadioReady(true, 2, 0);

  const uint8_t selfMac[6] = {0x02, 0x21, 0x22, 0x23, 0x24, 0x25};
  const uint8_t peerMac[6] = {0x02, 0x31, 0x32, 0x33, 0x34, 0x35};
  uint8_t psf[64] = {}, mif[64] = {};
  makePsfTemplate(psf, selfMac, kAwdlActionSubtypePsf);
  makePsfTemplate(mif, selfMac, kAwdlActionSubtypeMif);
  bridge->setSyncTemplate(psf, sizeof psf, 112);

  uint64_t t = 2000;
  bringUpToRunning(*bridge, htt, radio, io, t, selfMac);
  t += kAwdlBringupGraceMs;
  bridge->step(io, t, t * 1000, &htt);
  completeMgmtSlots(*bridge, io, t);
  assert(bridge->isIdleStandby(t) && !bridge->blocksStaPs(t));
  assert(bridge->nextSyncTxMs == t + kAwdlIdleSyncIntervalMs);

  // 1. Remote peer Action RX arrives 100 ms into the 1000 ms idle sleep -> immediate wake + STA PS OFF + PSF clamp.
  t += 100u;
  uint8_t rxBuf[256] = {};
  const uint32_t rxLen = makeAwdlMgmtRx(rxBuf, sizeof rxBuf, peerMac, 0x11110000ull);
  assert(bridge->onWmiEvent(kWmiEvtMgmtRx, rxBuf + 4, rxLen - 4, t * 1000, &io, t));
  assert(bridge->peerHeard && bridge->lastPeerActivityMs == t);
  assert(bridge->blocksStaPs(t) && !bridge->isIdleStandby(t) && bridge->needsFastWake());
  assert(bridge->nextSyncTxMs == t);  // Idle 1000 ms deadline clamped back to now for immediate discovery reply.

  bridge->step(io, t, t * 1000, &htt);
  assert(bridge->rxFilterMask == kAwdlRxFilterAllRadios);
  assert(bridge->nextSyncTxMs == t + 112u);  // Full cadence restored.
  completeMgmtSlots(*bridge, io, t);

  // 2. Active peer Data RX keeps peer alive past kAwdlPeerIdleTimeoutMs from initial Action RX.
  t += kAwdlPeerIdleTimeoutMs - 1000u;
  uint8_t ipv6[32] = {0x60};
  uint8_t nwifi[128] = {};
  const uint32_t nLen = awdlBuildNativeWifiData(nwifi, sizeof nwifi, selfMac, peerMac, kAwdlDefaultBssid,
                                                0x42u, 0x86ddu, ipv6, sizeof ipv6);
  DpRxMeta meta{};
  meta.addrValid = true;
  meta.decap = kRxDecapNativeWifi;
  macCopy(meta.addr1, selfMac);
  macCopy(meta.addr2, peerMac);
  macCopy(meta.addr3, kAwdlDefaultBssid);
  assert(bridge->onRxData(io, meta, nwifi, nLen, t));
  assert(bridge->lastPeerActivityMs == t);
  t += 2000u;  // > 15 s after initial Action RX, but only 2 s after Data RX.
  bridge->step(io, t, t * 1000, &htt);
  completeMgmtSlots(*bridge, io, t);
  assert(bridge->peerHeard && bridge->rxFilterMask == kAwdlRxFilterAllRadios && bridge->blocksStaPs(t));

  // 3. Peer leaves: simulate partial HTT RX filter clear failure (1 of 2 radios clears on first turn).
  radio.rxFilterOffAllowed = 1u;
  t = bridge->lastPeerActivityMs + kAwdlPeerIdleTimeoutMs;
  bridge->step(io, t, t * 1000, &htt);
  assert(!bridge->peerHeard && bridge->peerIdleDecays == 1u);
  assert(bridge->rxFilterMask != 0u && bridge->rxFilterMask != kAwdlRxFilterAllRadios);
  // Partial rxFilterMask keeps needsFastWake() and blocksStaPs() true until remaining radio clears.
  assert(bridge->needsFastWake() && bridge->blocksStaPs(t));

  // Next turn clears remaining radio -> idle standby + STA PS restored + fast wake stops.
  radio.rxFilterOffAllowed = 0xffffffffu;
  ++t;
  bridge->step(io, t, t * 1000, &htt);
  completeMgmtSlots(*bridge, io, t);
  assert(bridge->rxFilterMask == 0u && !bridge->needsFastWake());
  assert(bridge->isIdleStandby(t) && !bridge->blocksStaPs(t));
  assert(bridge->effectiveSyncIntervalMs(t) == kAwdlIdleSyncIntervalMs);

  // 4. Local TX burst (MIF install / data TX / NO_ACK retryWait) wakes immediately and returns to idle cleanly.
  bridge->setMifTemplate(mif, sizeof mif, 112);
  assert(bridge->blocksStaPs(t));  // Immediate even before step() runs.
  ++t;
  bridge->step(io, t, t * 1000, &htt);
  completeMgmtSlots(*bridge, io, t);
  assert(bridge->blocksStaPs(t) && bridge->nextMifTxMs == t + 112u);

  // Clearing MIF while idle does NOT trigger a discovery burst.
  t += kAwdlBringupGraceMs;
  assert(bridge->isIdleStandby(t) && !bridge->blocksStaPs(t));
  bridge->setMifTemplate(nullptr, 0, 0);
  assert(bridge->isIdleStandby(t) && !bridge->blocksStaPs(t));

  // Unicast data TX with NO_ACK retryWait keeps STA PS blocked until retry completes + grace expires.
  // An overdue PSF may take the first turn's 1-WMI budget, so step until dataCount drains.
  assert(bridge->enqueueData(peerMac, 0x86ddu, ipv6, sizeof ipv6));
  assert(bridge->blocksStaPs(t));
  for (int i = 0; i < 4 && bridge->dataCount > 0u; ++i) {
    ++t;
    bridge->step(io, t, t * 1000, &htt);
  }
  assert(bridge->dataCount == 0u && bridge->dataWmiInFlight == 1u);
  completeMgmtSlots(*bridge, io, t, kWmiMgmtTxStatusNoAck);
  assert(bridge->hasRetryWait() && bridge->blocksStaPs(t + kAwdlBringupGraceMs + 100u));
  t += kAwdlDataRetryDelayMs;
  for (int i = 0; i < 4 && bridge->hasRetryWait(); ++i) {
    ++t;
    bridge->step(io, t, t * 1000, &htt);
  }
  assert(!bridge->hasRetryWait() && bridge->dataWmiInFlight == 1u);
  completeMgmtSlots(*bridge, io, t, kWmiMgmtTxStatusOk);
  assert(!bridge->hasRetryWait() && bridge->blocksStaPs(t));
  t += kAwdlBringupGraceMs;
  assert(bridge->isIdleStandby(t) && !bridge->blocksStaPs(t));

  // 5. Teardown keeps STA PS blocked until Off, then allows STA PS again.
  bridge->beginShutdown(t);
  assert(bridge->state != AwdlState::Off && bridge->blocksStaPs(t));
  for (int i = 0; i < 40 && bridge->state != AwdlState::Off; ++i) {
    ++t;
    bridge->step(io, t, t * 1000, &htt);
    switch (bridge->state) {
    case AwdlState::WaitingTeardownStop: feedVdevStopped(*bridge, kAwdlVdevId, t * 1000); break;
    case AwdlState::TeardownBssPeer:
      if (!radio.wmiCmds.empty() && radio.wmiCmds.back() == kWmiCmdPeerDelete) {
        pushHttPeer(htt, true, kAwdlVdevId, 12, 0, 0, kAwdlDefaultBssid);
        feedPeerDeleteResp(*bridge, kAwdlVdevId, kAwdlDefaultBssid, t * 1000);
      }
      break;
    case AwdlState::WaitingTeardownDelete: feedVdevDeleteResp(*bridge, kAwdlVdevId, t * 1000); break;
    default: break;
    }
  }
  assert(bridge->state == AwdlState::Off && !bridge->blocksStaPs(t));

  delete bridge;
  std::free(mem);
}

void testStaPsAccountingAndGenerationReset()
{
  StaPsState ps{};
  assert(ps.onPercent() == 0u);
  ps.resetForGeneration(1u, 1000u);
  assert(ps.generation == 1u && ps.applied == 0u && ps.step == 0u && ps.lastSampleMs == 1000u);

  // 2000 ms OFF -> 8000 ms ON -> 80% onPercent.
  ps.account(3000u);
  assert(ps.offMs == 2000u && ps.onMs == 0u && ps.onPercent() == 0u);
  ps.applied = 1u;
  ps.account(11000u);
  assert(ps.offMs == 2000u && ps.onMs == 8000u && ps.onPercent() == 80u);

  // Disconnected gap (11000 -> 50000) must NOT be accounted as ON when generation changes.
  ps.resetForGeneration(2u, 50000u);
  assert(ps.generation == 2u && ps.applied == 0u && ps.onMs == 8000u && ps.offMs == 2000u);
  ps.account(52000u);
  assert(ps.offMs == 4000u && ps.onMs == 8000u && ps.onPercent() == 66u);
}

}  // namespace

int main()
{
  testIdleStandbyPsAndBeaconBackoff();
  testPeerJoinDataKeepaliveAndIdleDecay();
  testStaPsAccountingAndGenerationReset();
  std::puts("awdl_ps_host: PASS");
  return 0;
}
