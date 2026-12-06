// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in PianoWifi.cpp right after AwDlVdevDiagnostic.inc for answers22-awdl-radio6.
// Binds a second WCN7860 STA vdev directly to Apple's universal AWDL BSSID (00:25:00:ff:94:73)
// on 5 GHz social channel smch=149 (5745 MHz) using the exact WMI sequence proven in WifiSta.h:
//   1) WMI_VDEV_CREATE(STA, subtype=NONE, localMac)
//   2) 13 setup params: 9 proven kStaParams (TxEncap, RxDecap, NSS, 3x StaPsParam, StaPsOff,
//      PDEV 2G/5G TX power limits) + 3 BMISS guards (0x11/0x12/0x13 = 250) + DROP_UNENCRY=0 (0x2f)
//   3) WMI_PEER_CREATE(vdev=1, bssid=00:25:00:ff:94:73)
//   4) WMI_VDEV_START(vdev=1, freq=5745, beaconIntervalTu=1000) -> WMI_VDEV_START_RESP_EVENTID
//   5) WMI_PEER_ASSOC(vdev=1, aid=1, bssid=00:25:00:ff:94:73, open/auth, OFDM rates) -> WMI_PEER_ASSOC_CONF_EVENTID
//   6) WMI_VDEV_UP(vdev=1, aid=1, bssid=00:25:00:ff:94:73) + WMI_PEER_SET_PARAM(AUTHORIZE=1)
//   7) OnChannel: continuous 323 B Apple AWDL PSF/MIF TX (3 PSF + 1 MIF, TLV 4+5+18+151) every 110 ms +
//      hardware RXPCU Filter-Pass RX of Broadcast-DA + BSSID 00:25:00:ff:94:73 Vendor Action (0xd0/0x7f)
//      via WMI_MGMT_RX_EVENTID -> bpfTapInput -> IO80211AWDLPeerManager.
//   8) Clean symmetric teardown (VDEV_DOWN -> VDEV_STOP -> PEER_DELETE -> VDEV_DELETE) whenever en0 scans or AWDL stops.
// Static __DATA footprint: 64 bytes (gAwdlTxDma + gAwdlRadio + gAwdlRadioLock + gAwdlRadioClient; +0 B vs answers17-21).

namespace {

constexpr uint32_t kAwdlTxDescMask = 0xc000u;
constexpr uint32_t kAwdlTxDescTag = 0x8000u;
constexpr uint32_t kAwdlDataTxDescTag = 0xc000u;
constexpr uint32_t kAwdlDataDmaOffset = 1024u;     // First 1024 B of gAwdlTxDma for PSF/MIF
constexpr uint32_t kAwdlDataTxSlots = 6u;          // 6 concurrent DMA slots (leaves 2 of 8 CE buffers for PSF/STA/HTT)
constexpr uint32_t kAwdlDataDmaStride = 2048u;     // Each slot holds up to 1524 B full-MTU 802.11 Data frame (+524 B headroom)
constexpr uint32_t kAwdlTotalDmaBytes = kAwdlDataDmaOffset + kAwdlDataTxSlots * kAwdlDataDmaStride;  // 13312 B
constexpr uint32_t kAwdlBigFrameThreshold = 1000u;
constexpr uint32_t kAwdlEvtPeerCreateConf = 0x0601au;
constexpr uint32_t kAwdlEvtMgmtTxBundleCompletion = 0x07007u;
constexpr uint32_t kAwdlPsfPeriodMs = 110u;
constexpr uint32_t kAwdlTxTimeoutMs = 500u;
constexpr uint32_t kAwdlP2pSlotValue = 6u;
constexpr uint32_t kAwdlSetupParamCount = 13u;
constexpr uint32_t kAwdlBssAid = 1u;
constexpr uint8_t kAwdlDefaultBssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};

enum class AwdlBssPhase : uint32_t {
  Idle = 0,
  Create = 1,
  SetupParams = 2,
  CreatePeer = 3,
  SetupBssRoute = 4,
  VdevStart = 5,
  AwaitStart = 6,
  PeerAssoc = 7,
  AwaitPeerAssoc = 8,
  VdevUp = 9,
  Authorize = 10,
  OnChannel = 11,
  VdevDown = 12,
  VdevStop = 13,
  AwaitStop = 14,
  DeletePeer = 15,
  AwaitPeerDelete = 16,
  Delete = 17,
  AwaitDelete = 18,
};

struct AwDlRadioBridgeState {
  piano_wifi_awdl_radio_config cfg{};
  uint8_t tpl[PIANO_WIFI_AWDL_MAX_TPL_BYTES]{};
  uint32_t tplLen = 0;
  uint8_t cmdBuf[640]{};
  char tlvSummary[96]{};
  erhai_awdl_radio::DataTxRing dataTxRing{};
  erhai_awdl_radio::DataTxSlot dataTxScratch{};
  uint8_t rxEthScratch[PIANO_WIFI_AWDL_MAX_DATA_ETH_BYTES]{};
  uint32_t phase = 0;
  uint32_t vdevId = 0;
  uint32_t freqMhz = 0;
  uint32_t chains = 1;
  uint32_t paramIdx = 0;
  uint32_t peerCreated = 0;
  uint32_t vdevStarted = 0;
  uint32_t vdevUp = 0;
  uint32_t hasPeerMac = 0;
  uint8_t vdevMac[6]{};
  uint8_t peerBssid[6]{};
  uint8_t peerMac[6]{};
  uint16_t txSeq = 0;
  uint16_t dataSeq = 0;
  uint32_t txInFlight = 0;
  uint32_t txDescId = 0;
  erhai_awdl_radio::DataWmiPipeline<kAwdlDataTxSlots> dataPipe{};
  uint32_t loggedFirstCompl = 0;
  uint32_t loggedFirstTpl = 0;
  uint32_t loggedFirstDataTx = 0;
  uint32_t loggedFirstUnicastTx = 0;
  uint32_t loggedFirstBigTx = 0;
  uint32_t loggedFirstMcastComp = 0;
  uint32_t loggedFirstUcastComp = 0;
  uint32_t loggedFirstAckComp = 0;
  uint32_t loggedFirstBigAck = 0;
  uint32_t loggedFirstDataRx = 0;
  uint32_t useZeroFreq = 0;
  uint32_t consecTimeouts = 0;
  uint32_t holdsP2pSlot = 0;
  uint32_t clientAttached = 0;
  uint32_t rxInCallback = 0;
  uint32_t lastReportedPhase = 0xffu;
  uint64_t deadline = 0;
  uint64_t txSentAt = 0;
  uint64_t lastTxAt = 0;
  uint64_t cooldownUntil = 0;
  uint32_t dpRxMcast = 0;
  uint32_t dpRxErrSeen = 0;
  uint32_t dpRxLastErr = 0;
  piano_wifi_awdl_radio_stats stats{};
};

StaDma gAwdlTxDma;
AwDlRadioBridgeState *gAwdlRadio = nullptr;
piano_wifi_awdl_radio_client gAwdlRadioClient{};

uint64_t awdlNowUs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000u;
}

// Caller must hold gAwdlRadioLock.
AwDlRadioBridgeState *awdlRadioEnsureLocked()
{
  if (!gAwdlRadio) {
    auto *p = static_cast<AwDlRadioBridgeState *>(IOMallocData(sizeof(AwDlRadioBridgeState)));
    if (!p) return nullptr;
    memset(p, 0, sizeof(*p));
    p->lastReportedPhase = 0xffu;
    memcpy(p->cfg.bssid, kAwdlDefaultBssid, 6);
    memcpy(p->peerBssid, kAwdlDefaultBssid, 6);
    gAwdlRadio = p;
  }
  return gAwdlRadio;
}

bool awdlHoldsVdev(uint32_t phase)
{
  return phase >= uint32_t(AwdlBssPhase::Create) && phase <= uint32_t(AwdlBssPhase::AwaitDelete);
}

void awdlAdvance(AwDlRadioBridgeState *s, AwdlBssPhase next, uint64_t now, uint32_t timeoutMs)
{
  s->phase = uint32_t(next);
  s->deadline = timeoutMs ? now + timeoutMs : 0;
}

void awdlReleaseSlot(AwDlRadioBridgeState *s, uint64_t now, uint32_t cooldownMs)
{
  awdlAdvance(s, AwdlBssPhase::Idle, now, 0);
  s->freqMhz = 0;
  s->txInFlight = 0u;
  s->dataPipe.reset();
  s->peerCreated = 0u;
  s->vdevStarted = 0u;
  s->vdevUp = 0u;
  s->paramIdx = 0u;
  s->cooldownUntil = now + cooldownMs;
  if (s->holdsP2pSlot) {
    s->holdsP2pSlot = 0u;
    __atomic_store_n(&gP2pProbeRequest, uint32_t(0), __ATOMIC_RELEASE);
  }
}

AwdlBssPhase awdlNextTeardownPhase(const AwDlRadioBridgeState *s)
{
  if (s->vdevUp) return AwdlBssPhase::VdevDown;
  if (s->vdevStarted) return AwdlBssPhase::VdevStop;
  if (s->peerCreated) return AwdlBssPhase::DeletePeer;
  return AwdlBssPhase::Delete;
}

bool awdlIsExternalUnicastMac(const AwDlRadioBridgeState *s, const uint8_t mac[6])
{
  if (!mac || (mac[0] & 1u) != 0u) return false;
  uint8_t acc = 0u;
  for (uint32_t i = 0; i < 6u; ++i) acc |= mac[i];
  if (acc == 0u) return false;
  if (memcmp(mac, s->vdevMac, 6) == 0) return false;
  if (s->cfg.has_mac && memcmp(mac, s->cfg.local_mac, 6) == 0) return false;
  if (memcmp(mac, s->peerBssid, 6) == 0) return false;
  return true;
}

void awdlRecordPeerMacLocked(AwDlRadioBridgeState *s, const uint8_t mac[6])
{
  if (!awdlIsExternalUnicastMac(s, mac)) return;
  if (!s->hasPeerMac || memcmp(s->peerMac, mac, 6) != 0) {
    memcpy(s->peerMac, mac, 6);
    s->hasPeerMac = 1u;
    s->stats.peer_mac_learned = 1u;
  }
}

uint32_t awdlBuildSetupParam(WmiWriter &w, uint8_t *buf, uint32_t cap, uint32_t vdevId, uint32_t chains, uint32_t idx)
{
  switch (idx) {
  case 0: return assocBuildVdevSetParam(w, buf, cap, vdevId, kWmiVdevParamTxEncapType, kWmiTxRxNativeWifi);
  case 1: return assocBuildVdevSetParam(w, buf, cap, vdevId, kWmiVdevParamRxDecapType, kWmiTxRxNativeWifi);
  case 2: return assocBuildVdevSetParam(w, buf, cap, vdevId, kWmiVdevParamNss, chains);
  case 3: return assocBuildStaPsParam(w, buf, cap, vdevId, kWmiStaPsParamRxWakePolicy, kWmiStaPsRxWakePolicyWake);
  case 4: return assocBuildStaPsParam(w, buf, cap, vdevId, kWmiStaPsParamTxWakeThreshold, kWmiStaPsTxWakeThresholdAlways);
  case 5: return assocBuildStaPsParam(w, buf, cap, vdevId, kWmiStaPsParamPspollCount, kWmiStaPsPspollCountNoMax);
  case 6: return assocBuildPowersaveOff(w, buf, cap, vdevId);
  case 7: return assocBuildPdevSetParam(w, buf, cap, kWmiPdevParamTxPowerLimit2g, kWmiTxPowerLimitValue);
  case 8: return assocBuildPdevSetParam(w, buf, cap, kWmiPdevParamTxPowerLimit5g, kWmiTxPowerLimitValue);
  case 9: return assocBuildVdevSetParam(w, buf, cap, vdevId, PIANO_WIFI_AWDL_WMI_VDEV_PARAM_BMISS_COUNT_MAX, 250u);
  case 10: return assocBuildVdevSetParam(w, buf, cap, vdevId, PIANO_WIFI_AWDL_WMI_VDEV_PARAM_BMISS_FIRST_BCNT, 250u);
  case 11: return assocBuildVdevSetParam(w, buf, cap, vdevId, PIANO_WIFI_AWDL_WMI_VDEV_PARAM_BMISS_FINAL_BCNT, 250u);
  case 12: return assocBuildVdevSetParam(w, buf, cap, vdevId, PIANO_WIFI_AWDL_WMI_VDEV_PARAM_DROP_UNENCRY, 0u);
  default: return 0u;
  }
}

uint32_t awdlBuildVdevStartCmd(WmiWriter &w, uint8_t *buf, uint32_t cap, const AwDlRadioBridgeState *s)
{
  VdevStart v{};
  v.vdevId = s->vdevId;
  v.freq = s->freqMhz;
  const uint32_t center80 = erhai_awdl_radio::vht80CenterFreqMHz(s->freqMhz);
  if (center80 != 0u) {
    v.mode = kWmiModeVht80;
    v.centerFreq = center80;
    v.allowHt = true;
    v.allowVht = true;
    v.ht40Above = false;
  } else {
    v.mode = s->freqMhz >= 5000u ? kWmiModeLegacy5 : kWmiModeLegacy24;
    v.centerFreq = 0u;
    v.allowHt = false;
    v.allowVht = false;
    v.ht40Above = false;
  }
  v.beaconIntervalTu = 1000u;  // 1 s beacon interval + 250 BMISS guards -> >240 s without beacons
  v.dtimPeriod = 1u;
  v.txStreams = s->chains ? s->chains : 1u;
  v.rxStreams = v.txStreams;
  v.maxPowerDbm = 20;
  v.passive = false;
  v.radar = false;
  v.pmf = false;
  return assocBuildVdevStart(w, buf, cap, v);
}

uint32_t awdlBuildPeerAssocCmd(WmiWriter &w, uint8_t *buf, uint32_t cap, const AwDlRadioBridgeState *s,
                               const uint8_t peerMac[6], uint32_t aid)
{
  PeerAssoc a{};
  a.vdevId = s->vdevId;
  a.aid = aid;
  memcpy(a.peer, peerMac, 6);
  a.capability = 0x0001u;  // ESS
  a.listenInterval = 1u;
  const uint32_t streams = (s->chains >= 2u) ? 2u : 1u;
  const uint32_t center80 = erhai_awdl_radio::vht80CenterFreqMHz(s->freqMhz);
  if (s->freqMhz >= 5000u) {
    static constexpr uint8_t kRates5g[8] = {12, 18, 24, 36, 48, 72, 96, 108};  // 6..54 Mbps OFDM
    memcpy(a.legacyRates, kRates5g, sizeof kRates5g);
    a.legacyRateCount = sizeof kRates5g;
    if (center80 != 0u) {
      // 802.11ac VHT80 2x2 MIMO matching WifiHtVht.h capabilities & MCS map.
      a.phyMode = kWmiModeVht80;
      a.htFlags = kWmiPeerFlagHt | kWmiPeerFlag40 | kWmiPeerFlagLdpc | kWmiPeerFlagStbc |
                  kWmiPeerFlagSpatialMux | kWmiPeerFlagVht | kWmiPeerFlag80;
      a.htCaps = kOwnHtCap;
      a.maxMpdu = (1u << (13u + 3u)) - 1u;  // 65535 B A-MPDU (matches kOwnAmpduParams=0x03 & kOwnVhtCap)
      a.mpduDensity = 0u;
      a.rateCaps = kWmiRcHt | kWmiRcCw40 | kWmiRcSgi | (1u << kWmiRcRxStbcShift) | (streams >= 2u ? kWmiRcDs : 0u);
      a.vhtCaps = kOwnVhtCap;
      a.htRateCount = 8u * streams;
      for (uint32_t i = 0; i < a.htRateCount; ++i) a.htRates[i] = uint8_t(i);
      a.vht = true;
      const uint16_t vhtMcs = (streams >= 2u) ? kOwnVhtMcsMap : uint16_t(0xfffeu);
      a.vhtRxMaxRate = 0u;
      a.vhtRxMcs = vhtMcs;
      a.vhtTxMaxRate = 0u;
      a.vhtTxMcs = vhtMcs;
    } else {
      a.phyMode = kWmiModeLegacy5;
    }
  } else {
    static constexpr uint8_t kRates24g[12] = {0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36, 48, 72, 96, 108};
    memcpy(a.legacyRates, kRates24g, sizeof kRates24g);
    a.legacyRateCount = sizeof kRates24g;
    a.phyMode = kWmiModeLegacy24;
  }
  a.qos = true;           // Matches TCL TID=0 and peer QoS Data frames (WMI_PEER_QOS)
  a.needPtk4Way = false;  // Open/authorized peer (no 4-way handshake)
  a.needGtk2Way = false;
  a.pmf = false;
  a.newAssoc = true;
  a.nss = streams;
  return assocBuildPeerAssoc(w, buf, cap, a);
}

}  // namespace

extern "C" int piano_wifi_awdl_radio_attach(const struct piano_wifi_awdl_radio_client *client)
{
  if (!client || client->version != PIANO_WIFI_AWDL_RADIO_VERSION || !client->rx_action || !gAwdlRadioLock) return -1;
  IOLockLock(gAwdlRadioLock);
  AwDlRadioBridgeState *s = awdlRadioEnsureLocked();
  if (!s) {
    IOLockUnlock(gAwdlRadioLock);
    return -1;
  }
  gAwdlRadioClient = *client;
  s->clientAttached = 1u;
  IOLockUnlock(gAwdlRadioLock);
  return 0;
}

extern "C" void piano_wifi_awdl_radio_detach(void *context)
{
  if (!gAwdlRadioLock) return;
  IOLockLock(gAwdlRadioLock);
  if (gAwdlRadio && gAwdlRadio->clientAttached && gAwdlRadioClient.context == context) {
    gAwdlRadio->clientAttached = 0u;
    gAwdlRadioClient = {};
    for (unsigned waited = 0; waited < 100 && gAwdlRadio->rxInCallback > 0; ++waited) {
      IOLockUnlock(gAwdlRadioLock);
      IOSleep(1);
      IOLockLock(gAwdlRadioLock);
    }
  }
  IOLockUnlock(gAwdlRadioLock);
}

extern "C" void piano_wifi_awdl_radio_set_config(const struct piano_wifi_awdl_radio_config *cfg)
{
  if (!cfg || cfg->version != PIANO_WIFI_AWDL_RADIO_VERSION || !gAwdlRadioLock) return;
  IOLockLock(gAwdlRadioLock);
  AwDlRadioBridgeState *s = awdlRadioEnsureLocked();
  if (s) {
    s->cfg = *cfg;
    if (!s->cfg.has_bssid) memcpy(s->cfg.bssid, kAwdlDefaultBssid, 6);
    s->stats.sync_enabled = s->cfg.sync_enabled ? 1u : 0u;
  }
  IOLockUnlock(gAwdlRadioLock);
}

extern "C" void piano_wifi_awdl_radio_set_template(const uint8_t *tlvs, uint32_t length)
{
  if (!tlvs || length == 0 || length > PIANO_WIFI_AWDL_MAX_TPL_BYTES || !gAwdlRadioLock) return;
  IOLockLock(gAwdlRadioLock);
  AwDlRadioBridgeState *s = awdlRadioEnsureLocked();
  if (s) {
    memcpy(s->tpl, tlvs, length);
    s->tplLen = length;
    s->stats.tpl_len = length;
  }
  IOLockUnlock(gAwdlRadioLock);
}

extern "C" int piano_wifi_awdl_radio_send_data(const uint8_t *ethernet, uint32_t length)
{
  if (!ethernet || length < 14u || length > PIANO_WIFI_AWDL_MAX_DATA_ETH_BYTES || !gAwdlRadioLock) return -1;
  IOLockLock(gAwdlRadioLock);
  AwDlRadioBridgeState *s = awdlRadioEnsureLocked();
  if (!s) {
    IOLockUnlock(gAwdlRadioLock);
    return -1;
  }
  const bool ok = s->dataTxRing.push(ethernet, length);
  if (ok) ++s->stats.data_tx_enq;
  else ++s->stats.data_tx_drop;
  IOLockUnlock(gAwdlRadioLock);
  if (ok) ladderWake();
  return ok ? 0 : -2;
}

// Called on the ladder thread from WifiDp.h (REO2SW1 & WBM2SW3 rel3) to capture Apple AWDL Data frames
// without ever interfering with en0 (vdev=0) Ethernet traffic.
extern "C" bool piano_wifi_awdl_observe_dp_rx(const uint8_t *frame, uint32_t length, uint32_t decap, uint32_t source, uint32_t errCode)
{
  if (!frame || length < 14u || !gAwdlRadioLock) return false;
  AwDlRadioBridgeState *s = gAwdlRadio;
  if (!s || !awdlHoldsVdev(s->phase)) return false;

  // Lock-free fast-path skip for ordinary en0 (vdev=0) Ethernet II traffic (decap=2):
  // keeps en0 RX zero-contention and prevents en0 web packets from polluting AWDL drx stats.
  if (!erhai_awdl_radio::awdlFastPathMayMatch(frame, length, decap)) return false;

  uint32_t ethLen = 0u;
  void (*cb)(void *, const uint8_t *, uint32_t) = nullptr;
  void *ctx = nullptr;
  bool isAwdl = false;
  bool logFirst = false;

  IOLockLock(gAwdlRadioLock);
  ++s->stats.dp_rx_seen;
  if (decap == kRxDecapNativeWifi || decap == kRxDecapRaw) ++s->stats.dp_rx_nwifi;
  if (source == kDpRelSrcRxdma) ++s->stats.dp_rx_rxdma;
  if (errCode != 0u || source == 5u) {
    ++s->dpRxErrSeen;
    if (errCode != 0u) s->dpRxLastErr = errCode;
  }
  s->stats.dp_rx_last_decap = decap;
  s->stats.dp_rx_last_src_err = (source << 8) | (errCode & 0xffu);

  // Skip injecting frames with physical corruption bits (bit 31 FCS error, bit 16 RXDMA overflow)
  // after recording diagnostic counters above.
  constexpr uint32_t kAwdlRxPhyCorruptMask = (1u << 31) | (1u << 16);
  if ((errCode & kAwdlRxPhyCorruptMask) == 0u &&
      erhai_awdl_radio::parseAwdlDataFrame(frame, length, decap, s->rxEthScratch, sizeof s->rxEthScratch,
                                           ethLen, s->peerBssid)) {
    isAwdl = true;
    ++s->stats.data_rx_awdl;
    const bool selfVdev = memcmp(s->rxEthScratch + 6, s->vdevMac, 6) == 0;
    const bool selfCfg = s->cfg.has_mac && memcmp(s->rxEthScratch + 6, s->cfg.local_mac, 6) == 0;
    if (selfVdev || selfCfg) {
      ++s->stats.data_rx_self_skip;
    } else if (s->clientAttached && gAwdlRadioClient.rx_data) {
      if (erhai_awdl_radio::isAwdlMulticastEth(s->rxEthScratch, ethLen)) ++s->dpRxMcast;
      cb = gAwdlRadioClient.rx_data;
      ctx = gAwdlRadioClient.context;
      ++s->rxInCallback;
      ++s->stats.data_rx_delivered;
    }
  }
  if (!s->loggedFirstDataRx) {
    s->loggedFirstDataRx = 1u;
    logFirst = true;
  }
  IOLockUnlock(gAwdlRadioLock);

  if (logFirst) {
    const uint32_t et = (isAwdl && ethLen >= 14u) ? ((uint32_t(s->rxEthScratch[12]) << 8) | s->rxEthScratch[13]) : 0u;
    const uint32_t mcast = (isAwdl && ethLen >= 14u) ? (s->rxEthScratch[0] & 1u) : 0u;
    // Sanitized protocol-header inspection ONLY (FC, Dur, QoS/LLC/AWDL head; strictly skips Addr1/2/3 MAC bytes +4..+21)
    const uint32_t fc = length >= 2u ? (uint32_t(frame[0]) | (uint32_t(frame[1]) << 8)) : 0u;
    const uint32_t dur = length >= 4u ? (uint32_t(frame[2]) | (uint32_t(frame[3]) << 8)) : 0u;
    const uint32_t w24 = length >= 26u ? (uint32_t(frame[24]) | (uint32_t(frame[25]) << 8)) : 0u;
    const uint32_t w26 = length >= 28u ? (uint32_t(frame[26]) | (uint32_t(frame[27]) << 8)) : 0u;
    const uint32_t w34 = length >= 36u ? (uint32_t(frame[34]) | (uint32_t(frame[35]) << 8)) : 0u;
    note("PianoWifiAwDlDataRx len=%u decap=%u src=%u err=%u awdl=%u eth=%u et=0x%04x mcast=%u fc=0x%04x dur=0x%04x b24=0x%04x b26=0x%04x b34=0x%04x",
         length, decap, source, errCode, unsigned(isAwdl), ethLen, et, mcast, fc, dur, w24, w26, w34);
  }
  if (cb) {
    cb(ctx, s->rxEthScratch, ethLen);
    IOLockLock(gAwdlRadioLock);
    if (gAwdlRadio && gAwdlRadio->rxInCallback > 0) --gAwdlRadio->rxInCallback;
    IOLockUnlock(gAwdlRadioLock);
  }
  return isAwdl;
}

namespace {
// Route A multi-slot concurrent DMA pipeline (answers29-awdl-radio13):
// Transmits complete 802.11 Data frames (FC=0x0008, ToDS=0, FromDS=0, Addr1=DA verbatim, up to 1524 B full-MTU)
// across 6 independent 2048 B DMA slots via proven WMI_MGMT_TX_SEND_CMDID (0x07008).
// Returns: 1 = sent, 0 = WMI/CE credit backpressure (caller keeps frame in ring and retries next turn), -1 = drop/error.
int awdlWmiSendData(AwDlRadioBridgeState *s, uint32_t slot, const uint8_t *eth, uint32_t ethLen, uint64_t now)
{
  if (!eth || ethLen < 14u || slot >= kAwdlDataTxSlots || !gAwdlTxDma.va || gAwdlTxDma.bytes < kAwdlTotalDmaBytes)
    return -1;

  const bool isMcast = (eth[0] & 1u) != 0u;
  const uint8_t *addr1Override = nullptr;
  bool ndpConv = false;
  if (!isMcast) {
    IOLockLock(gAwdlRadioLock);
    awdlRecordPeerMacLocked(s, eth);
    IOLockUnlock(gAwdlRadioLock);
  } else if (s->hasPeerMac && erhai_awdl_radio::isIpv6SolicitedNodeForPeer(eth, s->peerMac)) {
    addr1Override = s->peerMac;
    ndpConv = true;
  }

  const uint32_t slotOff = kAwdlDataDmaOffset + slot * kAwdlDataDmaStride;
  uint8_t *dataVa = static_cast<uint8_t *>(gAwdlTxDma.va) + slotOff;
  const uint64_t dataBus = gAwdlTxDma.bus + slotOff;
  const uint16_t dSeq = static_cast<uint16_t>(s->dataSeq + 1u);
  const uint16_t mSeq = static_cast<uint16_t>(s->txSeq + 1u);
  const uint32_t wireLen = erhai_awdl_radio::buildAwdlDataFrame(
      dataVa, kAwdlDataDmaStride, eth, ethLen, s->vdevMac, s->peerBssid, mSeq, dSeq, addr1Override);
  if (wireLen == 0u) {
    IOLockLock(gAwdlRadioLock);
    ++s->stats.data_tx_drop;
    IOLockUnlock(gAwdlRadioLock);
    return -1;
  }

  MgmtTx tx{};
  tx.vdevId = s->vdevId;
  tx.descId = erhai_awdl_radio::makeDataWmiDescId(slot, dSeq);
  tx.freq = s->useZeroFreq ? 0u : s->freqMhz;
  tx.bus = dataBus;
  tx.frame = dataVa;
  tx.bytes = wireLen;
  WmiWriter w;
  const uint32_t cmdLen = assocBuildMgmtTx(w, s->cmdBuf, sizeof s->cmdBuf, tx);
  const int rc = cmdLen ? linkSendWmi(gLink, s->cmdBuf, cmdLen) : -1;
  if (rc == 0) {
    // CE send buffer or HTC WMI credits temporarily full -> lossless backpressure; keep head of ring.
    IOLockLock(gAwdlRadioLock);
    ++s->stats.dp_tx_credit_waits;
    IOLockUnlock(gAwdlRadioLock);
    return 0;
  }
  if (rc < 0) {
    IOLockLock(gAwdlRadioLock);
    ++s->stats.data_tx_ring_err;
    IOLockUnlock(gAwdlRadioLock);
    return -1;
  }

  s->dataSeq = dSeq;
  s->txSeq = mSeq;
  const uint32_t kind = (!isMcast || ndpConv) ? 2u : 1u;
  bool logFirst = false;
  bool logFirstUcast = false;
  bool logFirstBig = false;
  IOLockLock(gAwdlRadioLock);
  (void)s->dataPipe.markInFlight(slot, tx.descId, kind, wireLen, now);
  const uint32_t activeNow = s->dataPipe.activeCount();
  if (activeNow > s->stats.dp_tx_peak_inflight) s->stats.dp_tx_peak_inflight = activeNow;
  ++s->stats.data_tx_sent;
  if (!isMcast) ++s->stats.data_tx_unicast;
  else if (ndpConv) ++s->stats.data_tx_ndp_conv;
  else ++s->stats.data_tx_mcast;
  if (!s->loggedFirstDataTx) {
    s->loggedFirstDataTx = 1u;
    logFirst = true;
  }
  if (kind == 2u && !s->loggedFirstUnicastTx) {
    s->loggedFirstUnicastTx = 1u;
    logFirstUcast = true;
  }
  if (wireLen >= kAwdlBigFrameThreshold && !s->loggedFirstBigTx) {
    s->loggedFirstBigTx = 1u;
    logFirstBig = true;
  }
  IOLockUnlock(gAwdlRadioLock);
  if (logFirst) {
    const uint32_t et = (uint32_t(eth[12]) << 8) | eth[13];
    note("PianoWifiAwDlDataTx wmi=1 len=%u eth=%u et=0x%04x slot=%u desc=0x%x freq=%u",
         wireLen, ethLen, et, slot, tx.descId, tx.freq);
  }
  if (logFirstUcast) {
    const uint32_t et = (uint32_t(eth[12]) << 8) | eth[13];
    note("PianoWifiAwDlDataTxUcast wmi=1 len=%u eth=%u et=0x%04x ndp=%u slot=%u desc=0x%x freq=%u",
         wireLen, ethLen, et, unsigned(ndpConv), slot, tx.descId, tx.freq);
  }
  if (logFirstBig) {
    const uint32_t et = (uint32_t(eth[12]) << 8) | eth[13];
    note("PianoWifiAwDlDataTxBig wmi=1 len=%u eth=%u et=0x%04x slot=%u desc=0x%x freq=%u",
         wireLen, ethLen, et, slot, tx.descId, tx.freq);
  }
  return 1;
}
}  // namespace

bool awdlRadioNeedsFastPoll()
{
  if (!gAwdlRadioLock) return false;
  AwDlRadioBridgeState *s = gAwdlRadio;
  if (!s || s->phase != uint32_t(AwdlBssPhase::OnChannel)) return false;
  IOLockLock(gAwdlRadioLock);
  const bool busy = (s->dataTxRing.count > 0u) || (s->dataPipe.activeCount() > 0u);
  IOLockUnlock(gAwdlRadioLock);
  return busy;
}

extern "C" int piano_wifi_awdl_radio_get_stats(struct piano_wifi_awdl_radio_stats *out)
{
  if (!out || !gAwdlRadioLock) return -1;
  IOLockLock(gAwdlRadioLock);
  if (!gAwdlRadio) {
    memset(out, 0, sizeof(*out));
    IOLockUnlock(gAwdlRadioLock);
    return 0;
  }
  *out = gAwdlRadio->stats;
  IOLockUnlock(gAwdlRadioLock);
  return 0;
}

extern "C" void piano_wifi_awdl_radio_get_dp_diag(uint32_t *rx_mcast, uint32_t *rx_err, uint32_t *last_rx_err)
{
  uint32_t mc = 0u, er = 0u, le = 0u;
  if (gAwdlRadioLock) {
    IOLockLock(gAwdlRadioLock);
    if (gAwdlRadio) {
      mc = gAwdlRadio->dpRxMcast;
      er = gAwdlRadio->dpRxErrSeen;
      le = gAwdlRadio->dpRxLastErr;
    }
    IOLockUnlock(gAwdlRadioLock);
  }
  if (rx_mcast) *rx_mcast = mc;
  if (rx_err) *rx_err = er;
  if (last_rx_err) *last_rx_err = le;
}

bool awdlRadioOnEvent(uint32_t id, const uint8_t *payload, uint32_t length, uint64_t now)
{
  if (!gAwdlRadioLock) return false;
  AwDlRadioBridgeState *s = gAwdlRadio;
  if (!s) return false;

  // 1. VDEV_START response for our BSSID-bound STA vdev
  if (id == kWmiEvtVdevStartResp && awdlHoldsVdev(s->phase)) {
    VdevStartResp resp;
    if (!assocParseVdevStartResp(resp, payload, length) || resp.vdevId != s->vdevId) return false;
    IOLockLock(gAwdlRadioLock);
    s->stats.fw_status = resp.status;
    IOLockUnlock(gAwdlRadioLock);
    if (s->phase == uint32_t(AwdlBssPhase::AwaitStart)) {
      if (resp.status == kWmiVdevStartOk) {
        s->vdevStarted = 1u;
        awdlAdvance(s, AwdlBssPhase::PeerAssoc, now, 1500u);
      } else {
        awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
      }
    }
    return true;
  }

  // 2. Peer assoc confirmation for our AWDL BSSID peer (00:25:00:ff:94:73)
  if (id == kWmiEvtPeerAssocConf && awdlHoldsVdev(s->phase)) {
    PeerAssocConf conf;
    if (!assocParsePeerAssocConf(conf, payload, length) || conf.vdevId != s->vdevId) return false;
    IOLockLock(gAwdlRadioLock);
    ++s->stats.peer_assoc_conf;
    IOLockUnlock(gAwdlRadioLock);
    if (s->phase == uint32_t(AwdlBssPhase::AwaitPeerAssoc)) {
      awdlAdvance(s, AwdlBssPhase::VdevUp, now, 1500u);
    }
    return true;
  }

  // 3. VDEV_STOPPED confirmation
  if (id == kWmiEvtVdevStopped && awdlHoldsVdev(s->phase)) {
    uint32_t vdev = ~0u;
    if (!assocParseVdevStopped(vdev, payload, length) || vdev != s->vdevId) return false;
    s->vdevStarted = 0u;
    s->vdevUp = 0u;
    if (s->phase == uint32_t(AwdlBssPhase::AwaitStop)) {
      awdlAdvance(s, s->peerCreated ? AwdlBssPhase::DeletePeer : AwdlBssPhase::Delete, now, 1500u);
    }
    return true;
  }

  // 4. Peer delete confirmation for our AWDL BSSID peer
  if (id == kWmiEvtPeerDeleteResp && s->phase == uint32_t(AwdlBssPhase::AwaitPeerDelete)) {
    uint32_t vdev = 0;
    uint8_t peer[6]{};
    if (!assocParsePeerDeleteResp(vdev, peer, payload, length) || vdev != s->vdevId) return false;
    s->peerCreated = 0u;
    IOLockLock(gAwdlRadioLock);
    ++s->stats.peer_deleted;
    IOLockUnlock(gAwdlRadioLock);
    awdlAdvance(s, AwdlBssPhase::Delete, now, 1500u);
    return true;
  }

  // 5. VDEV delete confirmation
  if (id == kWmiEvtVdevDeleteResp && s->phase == uint32_t(AwdlBssPhase::AwaitDelete)) {
    uint32_t bytes = 0;
    const auto *record = wmiFind(payload, length, kWmiTagVdevDeleteRespEvent, &bytes);
    if (!record || bytes < 4 || wmiGet(record, 0) != s->vdevId) return false;
    awdlReleaseSlot(s, now, 400u);
    return true;
  }

  // 6. Isolate any BMISS roam / kickout event for our vdev=1 so gSta (vdev=0) never sees it
  if (id == kWmiEvtRoam && awdlHoldsVdev(s->phase)) {
    RoamEvent r;
    if (assocParseRoam(r, payload, length) && r.vdevId == s->vdevId) {
      IOLockLock(gAwdlRadioLock);
      ++s->stats.vdev_roam_seen;
      IOLockUnlock(gAwdlRadioLock);
      return true;
    }
    return false;
  }
  if (id == kWmiEvtPeerStaKickout && awdlHoldsVdev(s->phase)) {
    PeerKickout k;
    if (assocParseKickout(k, payload, length) && memcmp(k.peer, s->peerBssid, 6) == 0) {
      IOLockLock(gAwdlRadioLock);
      ++s->stats.vdev_roam_seen;
      IOLockUnlock(gAwdlRadioLock);
      return true;
    }
    return false;
  }

  // 7. MGMT TX completion events (both single 0x07006 and bundle 0x07007)
  if (id == kAwdlEvtMgmtTxBundleCompletion) {
    IOLockLock(gAwdlRadioLock);
    ++s->stats.tx_bundle_seen;
    IOLockUnlock(gAwdlRadioLock);
    return false;
  }
  if (id == kWmiEvtMgmtTxCompletion) {
    MgmtTxComplete c;
    const bool parsed = assocParseMgmtTxComplete(c, payload, length);
    if (!s->loggedFirstCompl) {
      s->loggedFirstCompl = 1u;
      const uint32_t w0 = length >= 4 ? wmiGet(payload, 0) : 0u;
      const uint32_t w1 = length >= 8 ? wmiGet(payload, 1) : 0u;
      const uint32_t w2 = length >= 12 ? wmiGet(payload, 2) : 0u;
      const uint32_t w3 = length >= 16 ? wmiGet(payload, 3) : 0u;
      const uint32_t w4 = length >= 20 ? wmiGet(payload, 4) : 0u;
      note("PianoWifiAwDlTxCompl len=%u ok=%u want=0x%x w0=0x%x w1=0x%x w2=0x%x w3=0x%x w4=0x%x",
           length, unsigned(parsed), s->txDescId, w0, w1, w2, w3, w4);
    }
    IOLockLock(gAwdlRadioLock);
    ++s->stats.tx_any_compl;
    if (!parsed) {
      ++s->stats.tx_compl_parse_fail;
      IOLockUnlock(gAwdlRadioLock);
      return false;
    }
    // Check 0xc000 AWDL Data-over-WMI multi-slot completion first (disjoint from 0x8000 PSF/MIF and 1..0x7fff WifiSta).
    if (erhai_awdl_radio::isDataWmiDescId(c.descId)) {
      uint32_t kind = 1u;
      uint32_t wireLen = 0u;
      const bool matched = s->dataPipe.complete(c.descId, kind, wireLen);
      bool logDataCompl = false;
      bool isBig = false;
      if (matched) {
        const bool isAck = (c.status == kWmiMgmtTxStatusOk);
        isBig = wireLen >= kAwdlBigFrameThreshold;
        if (isAck) {
          ++s->stats.dp_tx_acked;
          if (wireLen > s->stats.dp_tx_max_len) s->stats.dp_tx_max_len = wireLen;
          if (isBig) ++s->stats.dp_tx_big_ack;
        } else {
          ++s->stats.dp_tx_nack;
        }
        if (kind == 2u) {
          if (isAck) ++s->stats.dp_tx_ucast_ack;
          else ++s->stats.dp_tx_ucast_nack;
        }
        s->stats.dp_tx_last_src = 7u;  // 7 = WMI_MGMT_TX_SEND multi-slot data path
        s->stats.dp_tx_last_rsn = c.status;
        s->stats.dp_tx_last_rssi = uint32_t(c.ackRssi & 0xff);
        if (kind == 1u && !s->loggedFirstMcastComp) {
          s->loggedFirstMcastComp = 1u;
          logDataCompl = true;
        }
        if (kind == 2u && !s->loggedFirstUcastComp) {
          s->loggedFirstUcastComp = 1u;
          logDataCompl = true;
        }
        if (kind == 2u && isAck && !s->loggedFirstAckComp) {
          s->loggedFirstAckComp = 1u;
          logDataCompl = true;
        }
        if (isBig && isAck && !s->loggedFirstBigAck) {
          s->loggedFirstBigAck = 1u;
          logDataCompl = true;
        }
      }
      IOLockUnlock(gAwdlRadioLock);
      if (logDataCompl) {
        const uint32_t w0 = length >= 4 ? wmiGet(payload, 0) : 0u;
        const uint32_t w1 = length >= 8 ? wmiGet(payload, 1) : 0u;
        const uint32_t w2 = length >= 12 ? wmiGet(payload, 2) : 0u;
        const uint32_t w3 = length >= 16 ? wmiGet(payload, 3) : 0u;
        const uint32_t w4 = length >= 20 ? wmiGet(payload, 4) : 0u;
        note("PianoWifiAwDlDataWmiCompl kind=%u big=%u len=%u desc=0x%x st=%u rssi=%d w0=0x%x w1=0x%x w2=0x%x w3=0x%x w4=0x%x",
             kind, unsigned(isBig), wireLen, c.descId, c.status, int(c.ackRssi), w0, w1, w2, w3, w4);
      }
      return true;
    }

    const bool matchTag = (c.descId & kAwdlTxDescMask) == kAwdlTxDescTag;
    const bool matchFlight = s->txInFlight &&
                             (c.descId == s->txDescId ||
                              (c.descId & 0xffffu) == (s->txDescId & 0xffffu));
    if (!matchTag && !matchFlight) {
      IOLockUnlock(gAwdlRadioLock);
      return false;
    }
    if (s->txInFlight) s->txInFlight = 0u;
    s->consecTimeouts = 0u;
    ++s->stats.tx_compl_seen;
    s->stats.last_tx_status = c.status;
    s->stats.last_compl_desc = c.descId;
    if (c.status == kWmiMgmtTxStatusOk) ++s->stats.tx_acked;
    else ++s->stats.tx_failed;
    IOLockUnlock(gAwdlRadioLock);
    return true;
  }

  if (id == kAwdlEvtPeerCreateConf && awdlHoldsVdev(s->phase)) {
    return false;  // Expected WMI_PEER_CREATE_CONF_EVENTID for our BSSID peer
  }

  if (id != kWmiEvtMgmtRx) {
    const uint32_t grp = id >> 12;
    if (awdlHoldsVdev(s->phase) && (grp == 5u || grp == 6u || grp == 7u)) {
      IOLockLock(gAwdlRadioLock);
      s->stats.last_unexp_evt = id;
      IOLockUnlock(gAwdlRadioLock);
    }
    return false;
  }

  // 8. Non-consuming WMI MGMT RX observation with full 802.11 subtype & bad-status Action breakdown
  WmiMgmtRx rx;
  if (!wmiParseMgmtRx(rx, payload, length)) return false;
  if (rx.status & kWmiRxStatusBad) {
    if (rx.bytes >= PIANO_WIFI_AWDL_DOT11_HDR_BYTES && (rx.frame[0] == 0xd0u || rx.frame[0] == 0xe0u)) {
      IOLockLock(gAwdlRadioLock);
      ++s->stats.rx_bad_act;
      s->stats.last_bad_status = rx.status;
      IOLockUnlock(gAwdlRadioLock);
    }
    return false;
  }

  void (*cb)(void *, const struct piano_wifi_awdl_radio_rx *) = nullptr;
  void *ctx = nullptr;
  piano_wifi_awdl_radio_rx pkt{};
  bool deliver = false;

  IOLockLock(gAwdlRadioLock);
  ++s->stats.rx_mgmt_total;
  const uint8_t fc0 = rx.bytes >= PIANO_WIFI_AWDL_DOT11_HDR_BYTES ? rx.frame[0] : 0xffu;
  if (fc0 == 0x80u) ++s->stats.rx_bcn;
  else if (fc0 == 0x40u || fc0 == 0x50u) ++s->stats.rx_prb;
  else if (fc0 == 0xd0u || fc0 == 0xe0u) {
    ++s->stats.rx_action_total;
    if (rx.bytes >= PIANO_WIFI_AWDL_DOT11_HDR_BYTES + 4u) {
      s->stats.last_act_cat = rx.frame[24];
      s->stats.last_act_oui = (uint32_t(rx.frame[25]) << 16) | (uint32_t(rx.frame[26]) << 8) | uint32_t(rx.frame[27]);
    }
  } else ++s->stats.rx_other;

  uint8_t subtype = 0xffu;
  if (erhai_awdl_radio::isAppleAwdlActionFrame(rx.frame, rx.bytes, subtype)) {
    ++s->stats.rx_awdl_total;
    if (subtype == 0u) ++s->stats.rx_awdl_psf;
    else if (subtype == 3u) ++s->stats.rx_awdl_mif;

    const bool selfVdev = awdlHoldsVdev(s->phase) && memcmp(rx.frame + 10, s->vdevMac, 6) == 0;
    const bool selfCfg = s->cfg.has_mac && memcmp(rx.frame + 10, s->cfg.local_mac, 6) == 0;
    if (selfVdev || selfCfg) {
      ++s->stats.rx_self_skipped;
    } else {
      awdlRecordPeerMacLocked(s, rx.frame + 10);
      const uint32_t freq = rx.freq ? rx.freq : dot11ChannelFreq(rx.channel, 0);
      const uint32_t ch = rx.channel ? rx.channel : erhai_awdl_radio::freqToChannel(freq);
      const int32_t rssi = rx.signalDbm ? rx.signalDbm : -60;
      s->stats.last_rx_channel = ch;
      s->stats.last_rx_rssi = rssi;
      if (s->clientAttached && gAwdlRadioClient.rx_action) {
        cb = gAwdlRadioClient.rx_action;
        ctx = gAwdlRadioClient.context;
        pkt.frame = rx.frame;
        pkt.length = rx.bytes;
        pkt.freq_mhz = freq;
        pkt.channel = ch;
        pkt.rssi_dbm = rssi;
        pkt.host_ts_us = awdlNowUs();
        ++s->rxInCallback;
        ++s->stats.rx_cb_delivered;
        deliver = true;
      }
    }
  }
  IOLockUnlock(gAwdlRadioLock);

  if (deliver && cb) {
    cb(ctx, &pkt);
    IOLockLock(gAwdlRadioLock);
    if (gAwdlRadio && gAwdlRadio->rxInCallback > 0) --gAwdlRadio->rxInCallback;
    IOLockUnlock(gAwdlRadioLock);
  }
  return false;  // Never consume WMI MGMT RX; STA and bgScan still observe all beacons/probes.
}

uint32_t awdlRadioTurn(IOService *owner, uint64_t now, bool stopping, bool staReady)
{
  if (gArgs.awdlVdevProbe == 1 || gArgs.awdlVdevProbe == 2 || !gAwdlRadioLock) return 0u;

  uint32_t activity = 0u;
  piano_wifi_awdl_radio_config cfg{};
  uint32_t tplLen = 0;
  IOLockLock(gAwdlRadioLock);
  AwDlRadioBridgeState *s = gAwdlRadio;
  if (!s) {
    IOLockUnlock(gAwdlRadioLock);
    return 0u;
  }
  cfg = s->cfg;
  tplLen = s->tplLen;
  IOLockUnlock(gAwdlRadioLock);

  const bool radioHealthy = !stopping && !gChipDead && gLink.step != kLinkStopped;
  const bool wantActive = radioHealthy && cfg.sync_enabled != 0;
  const bool staFreqOk = staReady && erhai_awdl_radio::isOrdinaryFreq(gSta.choice.freq) &&
                         !gSta.choice.passive && !gSta.choice.radar;
  const uint32_t wantFreq = staReady
                                ? (staFreqOk ? gSta.choice.freq : 0u)
                                : erhai_awdl_radio::selectPreferredFreqMHz(cfg.master_channel, cfg.secondary_channel);
  const bool scanBusy = gBgScan == kBgScanSent || (gSta.scanAsked && !gSta.scanDone) || gRocProbe.active();

  // Idle -> Create when AWDL sync is active and radio is free
  if (s->phase == uint32_t(AwdlBssPhase::Idle)) {
    if (wantActive && wantFreq && !scanBusy && now >= s->cooldownUntil) {
      uint32_t idle = 0u;
      if (__atomic_compare_exchange_n(&gP2pProbeRequest, &idle, kAwdlP2pSlotValue, false,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        s->holdsP2pSlot = 1u;
        s->vdevId = (gLink.options.vdevId + 1u) % kWmiCfgNumVdevs;
        s->freqMhz = wantFreq;
        const uint32_t ch = linkdetail::chainCountOf(gLink.caps.rfChains);
        s->chains = ch ? ch : 1u;
        s->paramIdx = 0u;
        s->peerCreated = 0u;
        s->vdevStarted = 0u;
        s->vdevUp = 0u;
        const bool cfgMacValid = cfg.has_mac && (cfg.local_mac[0] & 1u) == 0u;
        if (cfgMacValid) {
          memcpy(s->vdevMac, cfg.local_mac, 6);
        } else {
          memcpy(s->vdevMac, gLink.vdevMac, 6);
          s->vdevMac[0] = (s->vdevMac[0] & ~uint8_t(1u)) | uint8_t(2u);
          if (memcmp(s->vdevMac, gLink.vdevMac, 6) == 0) s->vdevMac[5] ^= 0x40u;
        }
        memcpy(s->peerBssid, cfg.has_bssid ? cfg.bssid : kAwdlDefaultBssid, 6);
        s->txInFlight = 0u;
        awdlAdvance(s, AwdlBssPhase::Create, now, 1500u);
      }
    }
  }

  if (awdlHoldsVdev(s->phase)) {
    if (gChipDead || gLink.step == kLinkStopped) {
      awdlReleaseSlot(s, now, 1000u);
    } else {
      const bool channelMismatch = wantFreq != 0u && s->freqMhz != wantFreq;
      const bool macMismatch = cfg.has_mac && (cfg.local_mac[0] & 1u) == 0u &&
                               memcmp(cfg.local_mac, s->vdevMac, 6) != 0;
      const bool shouldTearDown = !wantActive || !wantFreq || scanBusy || channelMismatch || macMismatch;

      if (s->phase == uint32_t(AwdlBssPhase::OnChannel)) {
        if (shouldTearDown) {
          awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
        } else {
          // On-channel in BSSID-bound STA UP mode (00:25:00:ff:94:73 on 5745 MHz ch 149):
          // transmit complete 323 B Apple AWDL PSF/MIF Action frames every 110 ms
          if (s->txInFlight && now >= s->txSentAt + kAwdlTxTimeoutMs) {
            IOLockLock(gAwdlRadioLock);
            if (s->txInFlight) {
              s->txInFlight = 0u;
              ++s->stats.tx_timeout;
              ++s->consecTimeouts;
              if (s->stats.tx_compl_seen == 0u && s->consecTimeouts >= 2u) {
                s->useZeroFreq = s->useZeroFreq ? 0u : 1u;
                s->consecTimeouts = 0u;
                s->stats.tx_freq_zero = s->useZeroFreq;
              }
            }
            IOLockUnlock(gAwdlRadioLock);
          }
          if (!s->txInFlight && gAwdlTxDma.va && gAwdlTxDma.bytes >= PIANO_WIFI_AWDL_MAX_FRAME_BYTES &&
              tplLen > 0 && now >= s->lastTxAt + kAwdlPsfPeriodMs) {
            const uint16_t seq = static_cast<uint16_t>(++s->txSeq);
            const uint8_t subtype = (seq % 4u) == 0u ? 3u /* MIF */ : 0u /* PSF */;
            const uint64_t nowUs = awdlNowUs();
            const uint32_t bssCh = erhai_awdl_radio::freqToChannel(s->freqMhz);
            uint32_t frameLen = 0;
            bool logTpl = false;
            uint32_t logTplLen = 0;
            uint32_t logHas4 = 0, logHas5 = 0, logHas18 = 0;
            IOLockLock(gAwdlRadioLock);
            if (s->tplLen > 0 && bssCh != 0u) {
              frameLen = erhai_awdl_radio::buildAwdlSyncActionFrame(
                  static_cast<uint8_t *>(gAwdlTxDma.va), gAwdlTxDma.bytes, s->vdevMac,
                  s->peerBssid, bssCh, seq, subtype, nowUs, s->tpl, s->tplLen);
              if (frameLen > 0 && !s->loggedFirstTpl) {
                s->loggedFirstTpl = 1u;
                logTpl = true;
                logTplLen = s->tplLen;
                logHas4 = erhai_awdl_radio::awdlTlvChainHasType(s->tpl, s->tplLen, 4u) ? 1u : 0u;
                logHas5 = erhai_awdl_radio::awdlTlvChainHasType(s->tpl, s->tplLen, 5u) ? 1u : 0u;
                logHas18 = erhai_awdl_radio::awdlTlvChainHasType(s->tpl, s->tplLen, 18u) ? 1u : 0u;
                (void)erhai_awdl_radio::summarizeAwdlTlvChain(s->tpl, s->tplLen, s->tlvSummary, sizeof s->tlvSummary);
              }
            }
            IOLockUnlock(gAwdlRadioLock);
            if (logTpl) {
              note("PianoWifiAwDlTpl len=%u psf=%u ch=%u has=%u/%u/%u tlvs=%s",
                   logTplLen, frameLen, bssCh, logHas4, logHas5, logHas18, s->tlvSummary);
            }
            if (frameLen > 0) {
              MgmtTx tx{};
              tx.vdevId = s->vdevId;
              tx.descId = kAwdlTxDescTag | (uint32_t(seq) & 0x3fffu);
              tx.freq = s->useZeroFreq ? 0u : s->freqMhz;
              tx.bus = gAwdlTxDma.bus;
              tx.frame = static_cast<const uint8_t *>(gAwdlTxDma.va);
              tx.bytes = frameLen;
              WmiWriter w;
              const uint32_t cmdLen = assocBuildMgmtTx(w, s->cmdBuf, sizeof s->cmdBuf, tx);
              const int rc = cmdLen ? linkSendWmi(gLink, s->cmdBuf, cmdLen) : -1;
              if (rc == 1) {
                ++activity;
                IOLockLock(gAwdlRadioLock);
                s->txInFlight = 1u;
                s->txDescId = tx.descId;
                s->txSentAt = now;
                s->lastTxAt = now;
                ++s->stats.tx_submitted;
                if (subtype == 3u) ++s->stats.tx_mif_submitted;
                s->stats.tx_psf_len = frameLen;
                s->stats.tx_freq_zero = s->useZeroFreq;
                IOLockUnlock(gAwdlRadioLock);
              } else if (rc < 0) {
                IOLockLock(gAwdlRadioLock);
                s->lastTxAt = now;
                ++s->stats.tx_failed;
                IOLockUnlock(gAwdlRadioLock);
              }
            }
          }
          // Drain queued awdl0 Skywalk Ethernet II frames via 6-slot concurrent WMI_MGMT_TX_SEND pipeline
          IOLockLock(gAwdlRadioLock);
          const uint32_t expired = s->dataPipe.reclaimTimeouts(now, kAwdlTxTimeoutMs);
          if (expired) s->stats.dp_tx_fwrel += expired;
          IOLockUnlock(gAwdlRadioLock);

          for (uint32_t burst = 0; burst < kAwdlDataTxSlots; ++burst) {
            uint32_t slot = 0u;
            bool haveWork = false;
            IOLockLock(gAwdlRadioLock);
            if (s->dataPipe.findFreeSlot(slot) && s->dataTxRing.peek(s->dataTxScratch)) haveWork = true;
            IOLockUnlock(gAwdlRadioLock);
            if (!haveWork) break;
            const int sendRc = awdlWmiSendData(s, slot, s->dataTxScratch.eth, s->dataTxScratch.length, now);
            if (sendRc == 0) break;  // Dynamic backpressure: retain head frame until next tick
            if (sendRc > 0) ++activity;
            IOLockLock(gAwdlRadioLock);
            (void)s->dataTxRing.consume();
            IOLockUnlock(gAwdlRadioLock);
          }
        }
      } else if (s->phase == uint32_t(AwdlBssPhase::AwaitStart)) {
        if (shouldTearDown || (s->deadline && now >= s->deadline)) {
          awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
        }
      } else if (s->phase == uint32_t(AwdlBssPhase::AwaitPeerAssoc)) {
        if (shouldTearDown) {
          awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
        } else if (s->deadline && now >= s->deadline) {
          // Matches WifiSta.h: proceed to VdevUp if peer assoc conf does not arrive within timeout
          awdlAdvance(s, AwdlBssPhase::VdevUp, now, 1500u);
        }
      } else if (s->phase == uint32_t(AwdlBssPhase::AwaitStop)) {
        if (s->deadline && now >= s->deadline) {
          s->vdevStarted = 0u;
          s->vdevUp = 0u;
          awdlAdvance(s, s->peerCreated ? AwdlBssPhase::DeletePeer : AwdlBssPhase::Delete, now, 1500u);
        }
      } else if (s->phase == uint32_t(AwdlBssPhase::AwaitPeerDelete)) {
        if (s->deadline && now >= s->deadline) {
          s->peerCreated = 0u;
          awdlAdvance(s, AwdlBssPhase::Delete, now, 1500u);
        }
      } else if (s->phase == uint32_t(AwdlBssPhase::AwaitDelete)) {
        if (s->deadline && now >= s->deadline) {
          awdlReleaseSlot(s, now, 1500u);
        }
      } else {
        // Command-issuing phases
        if (shouldTearDown && s->phase == uint32_t(AwdlBssPhase::Create)) {
          awdlReleaseSlot(s, now, 200u);
        } else if (shouldTearDown && (s->phase == uint32_t(AwdlBssPhase::SetupParams) ||
                                      s->phase == uint32_t(AwdlBssPhase::CreatePeer) ||
                                      s->phase == uint32_t(AwdlBssPhase::SetupBssRoute) ||
                                      s->phase == uint32_t(AwdlBssPhase::VdevStart) ||
                                      s->phase == uint32_t(AwdlBssPhase::PeerAssoc) ||
                                      s->phase == uint32_t(AwdlBssPhase::VdevUp) ||
                                      s->phase == uint32_t(AwdlBssPhase::Authorize))) {
          awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
        } else {
          WmiWriter w;
          uint32_t len = 0;
          switch (AwdlBssPhase(s->phase)) {
          case AwdlBssPhase::Create:
            len = wmiBuildVdevCreate(w, s->cmdBuf, sizeof s->cmdBuf, s->vdevId, s->vdevMac,
                                     kWmiPdevIdSoc, s->chains, false /* STA subtype=NONE */);
            break;
          case AwdlBssPhase::SetupParams:
            len = awdlBuildSetupParam(w, s->cmdBuf, sizeof s->cmdBuf, s->vdevId, s->chains, s->paramIdx);
            break;
          case AwdlBssPhase::CreatePeer:
            len = assocBuildPeerCreate(w, s->cmdBuf, sizeof s->cmdBuf, s->vdevId, s->peerBssid);
            break;
          case AwdlBssPhase::SetupBssRoute:
            len = assocBuildPeerSetParam(w, s->cmdBuf, sizeof s->cmdBuf, s->vdevId, s->peerBssid,
                                         kWmiPeerParamDefaultRouting, kDpRxHashEnable | (kDpReoDestRing << 1));
            break;
          case AwdlBssPhase::VdevStart:
            len = awdlBuildVdevStartCmd(w, s->cmdBuf, sizeof s->cmdBuf, s);
            break;
          case AwdlBssPhase::PeerAssoc:
            len = awdlBuildPeerAssocCmd(w, s->cmdBuf, sizeof s->cmdBuf, s, s->peerBssid, kAwdlBssAid);
            break;
          case AwdlBssPhase::VdevUp:
            len = assocBuildVdevUp(w, s->cmdBuf, sizeof s->cmdBuf, s->vdevId, kAwdlBssAid, s->peerBssid);
            break;
          case AwdlBssPhase::Authorize:
            len = assocBuildPeerSetParam(w, s->cmdBuf, sizeof s->cmdBuf, s->vdevId, s->peerBssid,
                                         kWmiPeerParamAuthorize, 1u);
            break;
          case AwdlBssPhase::VdevDown:
            len = assocBuildVdevDown(w, s->cmdBuf, sizeof s->cmdBuf, s->vdevId);
            break;
          case AwdlBssPhase::VdevStop:
            len = assocBuildVdevStop(w, s->cmdBuf, sizeof s->cmdBuf, s->vdevId);
            break;
          case AwdlBssPhase::DeletePeer:
            len = assocBuildPeerDelete(w, s->cmdBuf, sizeof s->cmdBuf, s->vdevId, s->peerBssid);
            break;
          case AwdlBssPhase::Delete:
            len = wmiBuildVdevDelete(w, s->cmdBuf, sizeof s->cmdBuf, s->vdevId);
            break;
          default:
            break;
          }
          const int sent = (len && (!s->deadline || now < s->deadline)) ? linkSendWmi(gLink, s->cmdBuf, len) : -1;
          if (sent != 0) {
            switch (AwdlBssPhase(s->phase)) {
            case AwdlBssPhase::Create:
              if (sent == 1) {
                s->paramIdx = 0u;
                awdlAdvance(s, AwdlBssPhase::SetupParams, now, 1500u);
              } else {
                awdlReleaseSlot(s, now, 2000u);
              }
              break;
            case AwdlBssPhase::SetupParams:
              if (sent == 1) {
                if (++s->paramIdx >= kAwdlSetupParamCount) awdlAdvance(s, AwdlBssPhase::CreatePeer, now, 1500u);
                else s->deadline = now + 1500u;
              } else {
                awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
              }
              break;
            case AwdlBssPhase::CreatePeer:
              if (sent == 1) {
                s->peerCreated = 1u;
                IOLockLock(gAwdlRadioLock);
                ++s->stats.peer_created;
                IOLockUnlock(gAwdlRadioLock);
                awdlAdvance(s, AwdlBssPhase::SetupBssRoute, now, 1500u);
              } else {
                awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
              }
              break;
            case AwdlBssPhase::SetupBssRoute:
              if (sent == 1) {
                awdlAdvance(s, AwdlBssPhase::VdevStart, now, 1500u);
              } else {
                awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
              }
              break;
            case AwdlBssPhase::VdevStart:
              if (sent == 1) {
                IOLockLock(gAwdlRadioLock);
                ++s->stats.vdev_starts;
                IOLockUnlock(gAwdlRadioLock);
                awdlAdvance(s, AwdlBssPhase::AwaitStart, now, 1700u);
              } else {
                awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
              }
              break;
            case AwdlBssPhase::PeerAssoc:
              if (sent == 1) {
                awdlAdvance(s, AwdlBssPhase::AwaitPeerAssoc, now, 300u);
              } else {
                awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
              }
              break;
            case AwdlBssPhase::VdevUp:
              if (sent == 1) {
                s->vdevUp = 1u;
                IOLockLock(gAwdlRadioLock);
                ++s->stats.vdev_ups;
                IOLockUnlock(gAwdlRadioLock);
                awdlAdvance(s, AwdlBssPhase::Authorize, now, 1500u);
              } else {
                awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
              }
              break;
            case AwdlBssPhase::Authorize:
              if (sent == 1) {
                awdlAdvance(s, AwdlBssPhase::OnChannel, now, 0u);
              } else {
                awdlAdvance(s, awdlNextTeardownPhase(s), now, 1500u);
              }
              break;
            case AwdlBssPhase::VdevDown:
              s->vdevUp = 0u;
              awdlAdvance(s, s->vdevStarted ? AwdlBssPhase::VdevStop :
                                              (s->peerCreated ? AwdlBssPhase::DeletePeer : AwdlBssPhase::Delete),
                          now, 1500u);
              break;
            case AwdlBssPhase::VdevStop:
              awdlAdvance(s, sent == 1 ? AwdlBssPhase::AwaitStop :
                                         (s->peerCreated ? AwdlBssPhase::DeletePeer : AwdlBssPhase::Delete),
                          now, 1500u);
              break;
            case AwdlBssPhase::DeletePeer:
              awdlAdvance(s, sent == 1 ? AwdlBssPhase::AwaitPeerDelete : AwdlBssPhase::Delete, now, 1500u);
              break;
            case AwdlBssPhase::Delete:
              if (sent == 1) awdlAdvance(s, AwdlBssPhase::AwaitDelete, now, 1500u);
              else awdlReleaseSlot(s, now, 2000u);
              break;
            default:
              break;
            }
          }
        }
      }
    }
  }

  const uint32_t phaseNow = s->phase;
  const bool active = awdlHoldsVdev(phaseNow);
  IOLockLock(gAwdlRadioLock);
  s->stats.vdev_phase = phaseNow;
  s->stats.vdev_id = active ? s->vdevId : 0u;
  s->stats.freq_mhz = active ? s->freqMhz : 0u;
  s->stats.channel = active ? erhai_awdl_radio::freqToChannel(s->freqMhz) : 0u;
  IOLockUnlock(gAwdlRadioLock);

  if (phaseNow != s->lastReportedPhase) {
    s->lastReportedPhase = phaseNow;
    const char *const states[] = {"idle", "create", "setup-params", "create-peer", "setup-bss-route",
                                  "vdev-start", "await-start", "peer-assoc", "await-assoc", "vdev-up",
                                  "authorize", "on-channel", "vdev-down", "vdev-stop", "await-stop",
                                  "delete-peer", "await-peer-del", "delete", "await-delete"};
    const char *label = phaseNow < 19u ? states[phaseNow] : "unknown";
    char summary[512]{};
    snprintf(summary, sizeof summary,
             "%s vdev=%u freq=%u ch=%u fw=%u peer=%u/%u(ac=%u,rm=%u,pm=%u) bss=%u/%u "
             "tx=%u/%u/%u/%u/%u(plen=%u,mif=%u,st=%u,d=0x%x,ue=0x%x) "
             "rx=%u(b=%u,p=%u,a=%u,o=%u,cat=0x%x/0x%06x) awdl=%u(%u/%u) "
             "dtx=%u/%u/%u(u=%u,ndp=%u,m=%u,np=%u,re=%u,ack=%u/%u/%u,ua=%u/%u,tr=%u,rs=%u,ml=%u,ba=%u,cw=%u,pk=%u) "
             "drx=%u(nw=%u,rd=%u,dec=%u,se=0x%x,aw=%u,del=%u,mc=%u,er=%u,le=0x%x)",
             label, s->stats.vdev_id, s->stats.freq_mhz, s->stats.channel, s->stats.fw_status,
             s->stats.peer_created, s->stats.peer_deleted, s->stats.peer_assoc_conf, s->stats.vdev_roam_seen,
             s->stats.peer_mac_learned, s->stats.vdev_starts, s->stats.vdev_ups,
             s->stats.tx_submitted, s->stats.tx_compl_seen, s->stats.tx_acked, s->stats.tx_failed, s->stats.tx_timeout,
             s->stats.tx_psf_len, s->stats.tx_mif_submitted,
             s->stats.last_tx_status, s->stats.last_compl_desc, s->stats.last_unexp_evt,
             s->stats.rx_mgmt_total, s->stats.rx_bcn, s->stats.rx_prb, s->stats.rx_action_total, s->stats.rx_other,
             s->stats.last_act_cat, s->stats.last_act_oui,
             s->stats.rx_awdl_total, s->stats.rx_awdl_psf, s->stats.rx_awdl_mif,
             s->stats.data_tx_enq, s->stats.data_tx_sent, s->stats.data_tx_drop,
             s->stats.data_tx_unicast, s->stats.data_tx_ndp_conv, s->stats.data_tx_mcast,
             s->stats.data_tx_no_peer, s->stats.data_tx_ring_err,
             s->stats.dp_tx_acked, s->stats.dp_tx_nack, s->stats.dp_tx_fwrel,
             s->stats.dp_tx_ucast_ack, s->stats.dp_tx_ucast_nack,
             s->stats.dp_tx_last_tries, s->stats.dp_tx_last_rssi,
             s->stats.dp_tx_max_len, s->stats.dp_tx_big_ack,
             s->stats.dp_tx_credit_waits, s->stats.dp_tx_peak_inflight,
             s->stats.dp_rx_seen, s->stats.dp_rx_nwifi, s->stats.dp_rx_rxdma,
             s->stats.dp_rx_last_decap, s->stats.dp_rx_last_src_err,
             s->stats.data_rx_awdl, s->stats.data_rx_delivered,
             s->dpRxMcast, s->dpRxErrSeen, s->dpRxLastErr);
    if (owner) owner->setProperty("piano-wifi-awdl-radio", summary);
    note("PianoWifiAwDlRadio %s", summary);
  }
  return activity;
}
