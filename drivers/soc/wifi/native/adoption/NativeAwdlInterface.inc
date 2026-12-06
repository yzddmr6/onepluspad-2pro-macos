// SPDX-License-Identifier: BSD-2-Clause-Patent
// Concrete 26C5035r IO80211AWDLProtocol leaf for answers13-awdl-create (--sta-awdl-create).
// Instantiated asynchronously on bsdLoop_ (outside the 94 VIRTUAL_IF_CREATE ioctl gate) so awdl0
// registers cleanly via stock IOSkywalkEthernetInterface + IO80211VirtualInterface + IO80211AWDLPeerManager
// without touching PianoWifi's active STA radio or adding any static __DATA footprint.
#pragma once

#include "../infra/NativeAwdlProtocolBase.h"
#if defined(ERHAI_STA_AWDL_CONTROL)
#include "StaAwdlControl.h"
#endif
#if defined(ERHAI_STA_AWDL_RADIO)
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOLocks.h>
#include <sys/kpi_mbuf.h>
#include "PianoWifiAwdlRadio.h"
namespace {
extern "C" void appleBpfTapInput(IO80211VirtualInterface *, mbuf_t, unsigned int, void *, unsigned long)
  __asm__("__ZN23IO80211VirtualInterface11bpfTapInputEP6__mbufjPvm");
extern "C" bool appleInterfaceIsEnabled(IOSkywalkNetworkInterface *)
  __asm__("__ZN25IOSkywalkNetworkInterface9isEnabledEv");
}
#endif

class ErhaiAppleAwdlInterface : public IO80211AWDLProtocol {
  OSDeclareDefaultStructors(ErhaiAppleAwdlInterface)

  IO80211Controller *nativeController_ = nullptr;
  ErhaiSkywalkQueues queues_;
  ether_addr mac_{};
  erhai_sta_awdl_probe::State *probeState_ = nullptr;
#if defined(ERHAI_STA_AWDL_CONTROL)
  erhai_sta_awdl_control::State controlState_{};
#endif
#if defined(ERHAI_STA_AWDL_RADIO)
  IOLock *rxLock_ = nullptr;
  erhai_awdl_radio::RxRing *rxRing_ = nullptr;
  IOInterruptEventSource *rxWake_ = nullptr;
  bool radioAttached_ = false;
  uint32_t rxInjected_ = 0;
  uint32_t rxMbufFail_ = 0;
  uint32_t rxDataOk_ = 0;
  uint32_t rxDataDrop_ = 0;
  uint32_t txDataOk_ = 0;
  uint32_t txDataErr_ = 0;
  uint32_t radioCfgPushed_ = 0;
  uint32_t radioTplPushed_ = 0;
  bool queuesEnabled_ = false;
  bool linkReportedUp_ = false;
  IOReturn linkReportRc_ = kIOReturnNotReady;
  uint32_t linkPolls_ = 0;
#endif
  IOWorkLoop *bsdLoop_ = nullptr;
  IOTimerEventSource *bsdPollTimer_ = nullptr;
  uint32_t bsdChecks_ = 0;
  bool attached_ = false, registered_ = false, started_ = false, bsdUp_ = false, retiring_ = false;

  static int dropAwdlTx(void *context, const uint8_t *frame, uint32_t length)
  {
    auto *self = static_cast<ErhaiAppleAwdlInterface *>(context);
#if defined(ERHAI_STA_AWDL_RADIO)
    if (self && !__atomic_load_n(&self->retiring_, __ATOMIC_ACQUIRE) && self->radioAttached_ &&
        frame && length >= 14u) {
      if (piano_wifi_awdl_radio_send_data(frame, length) == 0)
        __atomic_fetch_add(&self->txDataOk_, 1u, __ATOMIC_RELAXED);
      else
        __atomic_fetch_add(&self->txDataErr_, 1u, __ATOMIC_RELAXED);
      return 0;
    }
#else
    (void)frame;
    (void)length;
#endif
    if (self && self->probeState_) __atomic_fetch_add(&self->probeState_->txDrop, 1u, __ATOMIC_RELAXED);
    return 0;
  }

  static void observeAwdlBsd(OSObject *owner, IOTimerEventSource *timer)
  {
    auto *self = static_cast<ErhaiAppleAwdlInterface *>(owner);
    if (!self || __atomic_load_n(&self->retiring_, __ATOMIC_ACQUIRE)) return;
#if defined(ERHAI_STA_AWDL_RADIO)
    if (self->bsdUp_) {
      self->syncAwdlQueuesAndLink();
      self->publishRadioState();
      const uint32_t nextMs = (!self->queuesEnabled_ || !self->linkReportedUp_) && (++self->linkPolls_ < 50u) ? 100u : 1000u;
      timer->setTimeoutMS(nextMs);
      return;
    }
#endif
    ifnet_t registered = nullptr;
    const bool found = ifnet_find_by_name("awdl0", &registered) == 0 && registered;
    const auto stock = static_cast<ifnet_t>(appleBSDInterface(self));
    const bool matches = found && registered == stock;
    if (registered) ifnet_release(registered);
    if (matches) {
      if (!self->bsdUp_) {
        self->bsdUp_ = true;
        self->setProperty("PianoAppleAwdlBSD", "awdl0-attached");
#if defined(ERHAI_STA_AWDL_CONTROL)
        self->publishControlState();
#endif
#if defined(ERHAI_STA_AWDL_RADIO)
        self->syncAwdlQueuesAndLink();
        self->publishRadioState();
        timer->setTimeoutMS((!self->queuesEnabled_ || !self->linkReportedUp_) ? 100u : 1000u);
#endif
        if (self->probeState_) erhai_sta_awdl_probe::noteBsdUp(*self->probeState_);
      }
      return;
    }
    if (++self->bsdChecks_ < 50 && timer->setTimeoutMS(100) == kIOReturnSuccess) return;
    self->setProperty("PianoAppleAwdlBSD", !stock ? "stock-client-timeout" :
                      !found ? "awdl0-not-registered" : "awdl0-object-mismatch");
  }

#if defined(ERHAI_STA_AWDL_RADIO)
  static void onAwdlRadioDataRx(void *context, const uint8_t *ethernet, uint32_t length)
  {
    auto *self = static_cast<ErhaiAppleAwdlInterface *>(context);
    if (!self || __atomic_load_n(&self->retiring_, __ATOMIC_ACQUIRE) || !ethernet || length < 14u) return;
    if (self->queues_.receive(ethernet, length))
      __atomic_fetch_add(&self->rxDataOk_, 1u, __ATOMIC_RELAXED);
    else
      __atomic_fetch_add(&self->rxDataDrop_, 1u, __ATOMIC_RELAXED);
  }

  static void onAwdlRadioRx(void *context, const piano_wifi_awdl_radio_rx *pkt)
  {
    auto *self = static_cast<ErhaiAppleAwdlInterface *>(context);
    if (!self || __atomic_load_n(&self->retiring_, __ATOMIC_ACQUIRE) || !self->rxLock_ || !self->rxRing_ || !pkt)
      return;
    IOLockLock(self->rxLock_);
    const bool pushed = self->rxRing_->push(pkt->frame, pkt->length, pkt->channel, pkt->rssi_dbm, pkt->host_ts_us);
    IOLockUnlock(self->rxLock_);
    if (pushed && self->rxWake_) self->rxWake_->interruptOccurred(nullptr, nullptr, 0);
  }

  static void onAwdlRxDrain(OSObject *owner, IOInterruptEventSource *, int)
  {
    auto *self = static_cast<ErhaiAppleAwdlInterface *>(owner);
    if (!self || __atomic_load_n(&self->retiring_, __ATOMIC_ACQUIRE) || !self->rxLock_ || !self->rxRing_) return;
    bool drainedAny = false;
    for (;;) {
      IOLockLock(self->rxLock_);
      const bool got = self->rxRing_->pop(self->rxRing_->drainScratch);
      IOLockUnlock(self->rxLock_);
      if (!got) break;
      drainedAny = true;
      auto &slot = self->rxRing_->drainScratch;
      mbuf_t m = nullptr;
#if defined(ERHAI_STA_WCL_JOIN)
      unsigned int maxChunks = 2;
#else
      unsigned int maxChunks = 1;
#endif
      if (mbuf_allocpacket(MBUF_DONTWAIT, slot.bodyLen, &maxChunks, &m) == 0 && m) {
        if (mbuf_copyback(m, 0, slot.bodyLen, slot.body, MBUF_DONTWAIT) == 0) {
          appleBpfTapInput(self, m, 12u, slot.actHdr, PIANO_WIFI_AWDL_ACT_FRM_HDR_BYTES);
          ++self->rxInjected_;
        } else {
          ++self->rxMbufFail_;
        }
        mbuf_freem(m);
      } else {
        ++self->rxMbufFail_;
      }
    }
    if (drainedAny) {
#if defined(ERHAI_STA_WCL_JOIN)
      if (!self->queuesEnabled_ || !self->linkReportedUp_) {
        self->syncAwdlQueuesAndLink();
        self->publishRadioState();
      }
#else
      self->syncAwdlQueuesAndLink();
      self->publishRadioState();
#endif
    }
  }

  // Must run on bsdLoop_ (owns the 4 IOSkywalkPacketQueue event sources).
  // IOSkywalkPacketQueue::initWithPool clears IOEventSource::enabled (offset +0x28 = 0), and neither
  // IOSkywalkNetworkInterface::enable nor IO80211VirtualInterface::setInterfaceEnable enables the driver queues
  // or calls reportLinkStatus(Valid|Active). Syncing both once IOSkywalkNetworkInterface::isEnabled() is true
  // activates Skywalk TX submission, RX completion delivery, and IFM_AVALID|IFM_ACTIVE (status: active).
  void syncAwdlQueuesAndLink()
  {
    if (!bsdUp_ || __atomic_load_n(&retiring_, __ATOMIC_ACQUIRE)) return;
    ether_addr hw{};
    if (getHardwareAddress(&hw) == kIOReturnSuccess) {
      uint8_t acc = 0;
      for (size_t i = 0; i < 6; ++i) acc |= hw.octet[i];
      if (acc && memcmp(&hw, &mac_, sizeof mac_) != 0) {
        mac_ = hw;
        pushRadioConfig();
      }
    }
    const bool enabled = appleInterfaceIsEnabled(this);
    if (enabled && !queuesEnabled_) {
      IOSkywalkPacketQueue *qs[ErhaiSkywalkQueues::kQueues]{};
      queues_.registrationQueues(qs);
      // Enable RX & completion queues before TX submission queue.
      for (uint32_t i = ErhaiSkywalkQueues::kQueues; i-- > 0;) {
        if (qs[i]) reinterpret_cast<IOEventSource *>(qs[i])->enable();
      }
      queuesEnabled_ = true;
    } else if (!enabled && queuesEnabled_) {
      IOSkywalkPacketQueue *qs[ErhaiSkywalkQueues::kQueues]{};
      queues_.registrationQueues(qs);
      for (uint32_t i = 0; i < ErhaiSkywalkQueues::kQueues; ++i) {
        if (qs[i]) reinterpret_cast<IOEventSource *>(qs[i])->disable();
      }
      queuesEnabled_ = false;
      if (linkReportedUp_) {
        linkReportRc_ = appleReportLinkStatus(this, kIONetworkLinkValid, 0x80u);
        linkReportedUp_ = false;
      }
    }
    if (enabled && !linkReportedUp_) {
      const uint32_t link = kIONetworkLinkValid | kIONetworkLinkActive;
      linkReportRc_ = appleReportLinkStatus(this, link, 0x80u /* IFM_IEEE80211 | IFM_AUTO */);
      if (linkReportRc_ == kIOReturnSuccess) {
        linkReportedUp_ = true;
#if defined(ERHAI_STA_WCL_JOIN)
        (void)appleReportLinkQuality(this, 100u /* IFNET_LQM_THRESH_GOOD */);
#endif
      }
    }
  }

  void pushRadioConfig()
  {
    piano_wifi_awdl_radio_config cfg{};
    cfg.version = PIANO_WIFI_AWDL_RADIO_VERSION;
    cfg.sync_enabled = controlState_.syncEnabled ? 1u : 0u;
    uint8_t acc = 0;
    for (size_t i = 0; i < 6; ++i) {
      cfg.local_mac[i] = mac_.octet[i];
      acc |= mac_.octet[i];
    }
    cfg.has_mac = acc ? 1u : 0u;
    cfg.has_bssid = controlState_.bssidNz ? 1u : 0u;
    memcpy(cfg.bssid, controlState_.awdlBssid, 6);
    cfg.master_channel = controlState_.masterChannel;
    cfg.secondary_channel = controlState_.secondaryMasterChannel;
    piano_wifi_awdl_radio_set_config(&cfg);
    ++radioCfgPushed_;
    publishRadioState();
  }

  void publishRadioState()
  {
    piano_wifi_awdl_radio_stats st{};
    const bool stOk = piano_wifi_awdl_radio_get_stats(&st) == 0;
    uint32_t ringEnq = 0, ringDrop = 0;
#if defined(ERHAI_STA_WCL_JOIN)
    uint32_t ringDropLen = 0, ringDropFull = 0, ringMaxDrop = 0;
#endif
    if (rxLock_ && rxRing_) {
      IOLockLock(rxLock_);
      ringEnq = rxRing_->enqueued;
      ringDrop = rxRing_->dropped;
#if defined(ERHAI_STA_WCL_JOIN)
      ringDropLen = rxRing_->dropLen;
      ringDropFull = rxRing_->dropFull;
      ringMaxDrop = rxRing_->maxDropLen;
#endif
      IOLockUnlock(rxLock_);
    }
#if defined(ERHAI_STA_WCL_JOIN)
    uint32_t drxMc = 0u, drxErr = 0u, lastRxErr = 0u;
    piano_wifi_awdl_radio_get_dp_diag(&drxMc, &drxErr, &lastRxErr);
#endif
    char text[768]{};
    snprintf(text, sizeof text,
             "att=%u cfg=%u tpl_push=%u st_ok=%u phase=%u vdev=%u freq=%u ch=%u fw=%u sen=%u tpl=%u peer=%u/%u(ac=%u,rm=%u,pm=%u) bss=%u/%u "
             "tx=%u/%u/%u/%u/%u(plen=%u,mif=%u,st=%u,d=0x%x,ue=0x%x) rx=%u(b=%u,p=%u,a=%u,o=%u,cat=0x%x/0x%06x) "
#if defined(ERHAI_STA_WCL_JOIN)
             "awdl=%u(psf=%u,mif=%u,self=%u,cb=%u,ch=%u,rssi=%d) ring=%u/%u(l=%u,f=%u,mx=%u) inj=%u mbuf_err=%u "
#else
             "awdl=%u(psf=%u,mif=%u,self=%u,cb=%u,ch=%u,rssi=%d) ring=%u/%u inj=%u mbuf_err=%u "
#endif
             "dtx=%u/%u/%u(q=%u/%u,u=%u,ndp=%u,m=%u,np=%u,re=%u,ack=%u/%u/%u,ua=%u/%u,tr=%u,rs=%u,sr=%u/%u,ml=%u,ba=%u,cw=%u,pk=%u) "
#if defined(ERHAI_STA_WCL_JOIN)
             "drx=%u(nw=%u,rd=%u,dec=%u,se=0x%x,aw=%u,del=%u,q=%u/%u,mc=%u,er=%u,le=0x%x)",
#else
             "drx=%u(nw=%u,rd=%u,dec=%u,se=0x%x,aw=%u,del=%u,q=%u/%u)",
#endif
             unsigned(radioAttached_), radioCfgPushed_, radioTplPushed_, unsigned(stOk),
             st.vdev_phase, st.vdev_id, st.freq_mhz, st.channel, st.fw_status,
             st.sync_enabled, st.tpl_len, st.peer_created, st.peer_deleted, st.peer_assoc_conf, st.vdev_roam_seen,
             st.peer_mac_learned, st.vdev_starts, st.vdev_ups,
             st.tx_submitted, st.tx_compl_seen, st.tx_acked, st.tx_failed, st.tx_timeout,
             st.tx_psf_len, st.tx_mif_submitted,
             st.last_tx_status, st.last_compl_desc, st.last_unexp_evt,
             st.rx_mgmt_total, st.rx_bcn, st.rx_prb, st.rx_action_total, st.rx_other,
             st.last_act_cat, st.last_act_oui,
             st.rx_awdl_total, st.rx_awdl_psf, st.rx_awdl_mif, st.rx_self_skipped, st.rx_cb_delivered,
             st.last_rx_channel, int(st.last_rx_rssi),
#if defined(ERHAI_STA_WCL_JOIN)
             ringEnq, ringDrop, ringDropLen, ringDropFull, ringMaxDrop, rxInjected_, rxMbufFail_,
#else
             ringEnq, ringDrop, rxInjected_, rxMbufFail_,
#endif
             st.data_tx_enq, st.data_tx_sent, st.data_tx_drop,
             __atomic_load_n(&txDataOk_, __ATOMIC_RELAXED), __atomic_load_n(&txDataErr_, __ATOMIC_RELAXED),
             st.data_tx_unicast, st.data_tx_ndp_conv, st.data_tx_mcast,
             st.data_tx_no_peer, st.data_tx_ring_err,
             st.dp_tx_acked, st.dp_tx_nack, st.dp_tx_fwrel,
             st.dp_tx_ucast_ack, st.dp_tx_ucast_nack, st.dp_tx_last_tries, st.dp_tx_last_rssi,
             st.dp_tx_last_src, st.dp_tx_last_rsn,
             st.dp_tx_max_len, st.dp_tx_big_ack, st.dp_tx_credit_waits, st.dp_tx_peak_inflight,
             st.dp_rx_seen, st.dp_rx_nwifi, st.dp_rx_rxdma, st.dp_rx_last_decap, st.dp_rx_last_src_err,
             st.data_rx_awdl, st.data_rx_delivered,
#if defined(ERHAI_STA_WCL_JOIN)
             __atomic_load_n(&rxDataOk_, __ATOMIC_RELAXED), __atomic_load_n(&rxDataDrop_, __ATOMIC_RELAXED),
             drxMc, drxErr, lastRxErr);
#else
             __atomic_load_n(&rxDataOk_, __ATOMIC_RELAXED), __atomic_load_n(&rxDataDrop_, __ATOMIC_RELAXED));
#endif
    setProperty("PianoAppleAwdlRadio", text);
    const auto qst = queues_.statistics();
    char dtext[192]{};
    snprintf(dtext, sizeof dtext,
             "en=%u q_en=%u lnk=%u(rc=0x%x) sk_rx=%u/%u sk_tx=%u/%u q_in=%u/%u q_out=%u/%u",
             unsigned(bsdUp_ && appleInterfaceIsEnabled(this)), unsigned(queuesEnabled_),
             unsigned(linkReportedUp_), uint32_t(linkReportRc_),
             qst.rxDelivered, qst.rxDropped, qst.txAccepted, qst.txCompleted,
             __atomic_load_n(&rxDataOk_, __ATOMIC_RELAXED), __atomic_load_n(&rxDataDrop_, __ATOMIC_RELAXED),
             __atomic_load_n(&txDataOk_, __ATOMIC_RELAXED), __atomic_load_n(&txDataErr_, __ATOMIC_RELAXED));
    setProperty("PianoAppleAwdlData", dtext);
  }
#endif

public:
  IOReturn setMacAddress(ether_addr &addr) override
  {
    uint8_t acc = 0;
    for (size_t i = 0; i < 6; ++i) acc |= addr.octet[i];
    if (acc == 0) return kIOReturnBadArgument;
    mac_ = addr;
    if (probeState_) __atomic_fetch_add(&probeState_->macSet, 1u, __ATOMIC_RELAXED);
#if defined(ERHAI_STA_AWDL_RADIO)
    pushRadioConfig();
#endif
    return kIOReturnSuccess;
  }

#include "../infra/NativeAwdlProtocolMethods.inc"
#if defined(ERHAI_STA_AWDL_CONTROL)
  void publishControlState()
  {
    char text[512]{};
    erhai_sta_awdl_control::formatSummary(controlState_, text, sizeof text);
    setProperty("PianoAppleAwdlControl", text);
  }

  IOReturn awdlCtl(bool ok, bool publish = true)
  {
    if (publish) publishControlState();
    return ok ? kIOReturnSuccess : kIOReturnBadArgument;
  }

  IOReturn getAWDL_SYNC_PARAMS(apple80211_awdl_sync_params *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetSyncParams(controlState_, arg), false);
  }
  IOReturn setAWDL_SYNC_PARAMS(apple80211_awdl_sync_params *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetSyncParams(controlState_, arg));
  }
  IOReturn getAWDL_SYNC_ENABLED(apple80211_awdl_sync_enabled *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetSyncEnabled(controlState_, arg));
  }
  IOReturn setAWDL_SYNC_ENABLED(apple80211_awdl_sync_enabled *arg) override
  {
    const bool ok = erhai_sta_awdl_control::handleSetSyncEnabled(controlState_, arg);
#if defined(ERHAI_STA_AWDL_RADIO)
    if (ok) pushRadioConfig();
#endif
    return awdlCtl(ok);
  }
  IOReturn getAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(apple80211_awdl_extension_state_machine_parameter *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetExtensionParams(controlState_, arg), false);
  }
  IOReturn setAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(apple80211_awdl_extension_state_machine_parameter *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetExtensionParams(controlState_, arg));
  }
  IOReturn getAWDL_ELECTION_ID(apple80211_awdl_election_id *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetElectionId(controlState_, arg), false);
  }
  IOReturn setAWDL_ELECTION_ID(apple80211_awdl_election_id *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetElectionId(controlState_, arg));
  }
  IOReturn setAWDL_BSSID(apple80211_awdl_bssid *arg) override
  {
    const bool ok = erhai_sta_awdl_control::handleSetBssid(controlState_, arg);
#if defined(ERHAI_STA_AWDL_RADIO)
    if (ok) pushRadioConfig();
#endif
    return awdlCtl(ok);
  }
  IOReturn getAWDL_ELECTION_METRIC(apple80211_awdl_election_metric *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetElectionMetric(controlState_, arg), false);
  }
  IOReturn setAWDL_ELECTION_METRIC(apple80211_awdl_election_metric *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetElectionMetric(controlState_, arg));
  }
  IOReturn getAWDL_SYNCHRONIZATION_CHANNEL_SEQUENCE(apple80211_awdl_sync_channel_sequence *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetChanSeq(controlState_, arg), false);
  }
  IOReturn setAWDL_SYNCHRONIZATION_CHANNEL_SEQUENCE(apple80211_awdl_sync_channel_sequence *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetChanSeq(controlState_, arg));
  }
  IOReturn getPEER_CACHE_MAXIMUM_SIZE(apple80211_peer_cache_maximum_size *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetPeerCacheMaxSize(controlState_, arg));
  }
  IOReturn setPEER_CACHE_CONTROL(apple80211_peer_cache_control *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetPeerCacheControl(controlState_, arg));
  }
  IOReturn getAWDL_MASTER_CHANNEL(apple80211_awdl_master_channel *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetMasterChannel(controlState_, arg), false);
  }
  IOReturn setAWDL_MASTER_CHANNEL(apple80211_awdl_master_channel *arg) override
  {
    const bool ok = erhai_sta_awdl_control::handleSetMasterChannel(controlState_, arg);
#if defined(ERHAI_STA_AWDL_RADIO)
    if (ok) pushRadioConfig();
#endif
    return awdlCtl(ok);
  }
  IOReturn getAWDL_SECONDARY_MASTER_CHANNEL(apple80211_awdl_secondary_master_channel *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetSecondaryMasterChannel(controlState_, arg), false);
  }
  IOReturn setAWDL_SECONDARY_MASTER_CHANNEL(apple80211_awdl_secondary_master_channel *arg) override
  {
    const bool ok = erhai_sta_awdl_control::handleSetSecondaryMasterChannel(controlState_, arg);
#if defined(ERHAI_STA_AWDL_RADIO)
    if (ok) pushRadioConfig();
#endif
    return awdlCtl(ok);
  }
  IOReturn getAWDL_SYNC_STATE(apple80211_awdl_sync_state *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetSyncState(controlState_, arg), false);
  }
  IOReturn setAWDL_SYNC_STATE(apple80211_awdl_sync_state *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetSyncState(controlState_, arg));
  }
  IOReturn getAWDL_ELECTION_RSSI_THRESHOLDS(apple80211_awdl_election_rssi_thresholds *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetElectionRssiThresholds(controlState_, arg), false);
  }
  IOReturn setAWDL_ELECTION_RSSI_THRESHOLDS(apple80211_awdl_election_rssi_thresholds *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetElectionRssiThresholds(controlState_, arg));
  }
  IOReturn getAWDL_PRESENCE_MODE(apple80211_awdl_presence_mode *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetPresenceMode(controlState_, arg), false);
  }
  IOReturn setAWDL_PRESENCE_MODE(apple80211_awdl_presence_mode *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetPresenceMode(controlState_, arg));
  }
  IOReturn setAWDL_SYNC_FRAME_TEMPLATE(apple80211_awdl_sync_frame_template *arg) override
  {
    const bool ok = erhai_sta_awdl_control::handleSetSyncFrameTemplate(controlState_, arg);
#if defined(ERHAI_STA_AWDL_RADIO)
    if (ok) {
      const uint8_t *ptr = nullptr;
      uint32_t len = 0;
      if (erhai_sta_awdl_control::extractSyncFrameTemplate(arg, ptr, len)) {
        piano_wifi_awdl_radio_set_template(ptr, len);
        ++radioTplPushed_;
        publishRadioState();
      }
    }
#endif
    return awdlCtl(ok);
  }
  IOReturn getAWDL_ELECTION_PARAMS(apple80211_awdl_election_params *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetElectionParams(controlState_, arg), false);
  }
  IOReturn setAWDL_ELECTION_PARAMS(apple80211_awdl_election_params *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetElectionParams(controlState_, arg));
  }
  IOReturn setAWDL_PEER_TRAFFIC_REGISTRATION(apple80211_awdl_peer_traffic_registration *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetPeerTrafficReg(controlState_, arg));
  }
  IOReturn getAWDL_AF_TX_MODE(apple80211_awdl_af_tx_mode *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetAfTxMode(controlState_, arg), false);
  }
  IOReturn setAWDL_AF_TX_MODE(apple80211_awdl_af_tx_mode *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetAfTxMode(controlState_, arg));
  }
  IOReturn getAWDL_MIN_RATE(apple80211_awdl_min_rate *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetMinRate(controlState_, arg), false);
  }
  IOReturn setAWDL_MIN_RATE(apple80211_awdl_min_rate *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetMinRate(controlState_, arg));
  }
  IOReturn getAWDL_ENCRYPTION_TYPE(apple80211_encrypt *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetEncryptionType(controlState_, arg), false);
  }
  IOReturn setAWDL_ENCRYPTION_TYPE(apple80211_encrypt *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetEncryptionType(controlState_, arg));
  }
  IOReturn getAWDL_AF_SECONDARY_PAYLOAD_CAPABILITIES(apple80211_awdl_cap *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleGetSecondaryPayloadCaps(controlState_, arg));
  }
  IOReturn setP2P_COEX_PROTECTION(apple80211_p2p_coex_protection *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetP2pCoexProtection(controlState_, arg));
  }
  IOReturn setPSF_DWELL(apple80211_awdl_psf_dwell_params *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetPsfDwell(controlState_, arg));
  }
#if defined(ERHAI_STA_AWDL_RADIO)
  IOReturn setAWDL_OOB_AUTO_REQUEST(apple80211_awdl_oob_request *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetOobAutoRequest(controlState_, arg));
  }
  IOReturn setAWDL_AWDL_ADVERTISERS(awdl_peer_advert_add *arg) override
  {
    return awdlCtl(erhai_sta_awdl_control::handleSetAwdlAdvertisers(controlState_, arg));
  }
#endif
#endif

  IOReturn activate(IO80211Controller *controller, IOWorkLoop *loop, const ether_addr &mac,
                    erhai_sta_awdl_probe::State *state)
  {
    nativeController_ = controller;
    mac_ = mac;
    probeState_ = state;
    auto fail = [&](uint32_t stage, IOReturn rc) -> IOReturn {
      if (state) erhai_sta_awdl_probe::noteCreateFailed(*state, stage, rc);
      setProperty("PianoAppleAwdlStage", stage, 32);
      setProperty("PianoAppleAwdlFailRc", uint32_t(rc), 32);
      return rc;
    };

    ether_addr mutableMac = mac;
    if (!IO80211VirtualInterface::init(controller, &mutableMac, erhai_sta_awdl_probe::kRoleAwdl, "awdl"))
      return fail(1, kIOReturnNotReady);
    setName("ErhaiAppleAwdlInterface");
    attached_ = attach(controller);
    if (!attached_) return fail(2, kIOReturnNotAttached);

    const IOReturn deferred = appleDeferBSD(this, true);
    if (deferred != kIOReturnSuccess) return fail(3, deferred);

    Registration registration{};
    if (!appleInitEthernetRegistration(this, &registration, 1, sizeof registration))
      return fail(4, kIOReturnBadArgument);
    {
      uint32_t family = 0;
      __builtin_memcpy(&family, registration.bytes + 0x8, sizeof family);
      if (family != 2 /* IFNET_FAMILY_ETHERNET */) return fail(4, kIOReturnBadArgument);
      const uint32_t subfamily = 3;  // IFNET_SUBFAMILY_WIFI
      __builtin_memcpy(registration.bytes + 0xc, &subfamily, sizeof subfamily);
#if defined(ERHAI_STA_AWDL_CLAIM)
      // IOSkywalkEthernetInterface::initRegistrationInfo seeds +0x24 (fActiveMedia) / +0x28 (fCurrentMedia) with
      // IFM_ETHER (0x22/0x20), copied into IOSkywalkNetworkInterface by registerNetworkInterface. wifip2pd gates
      // every IOServiceMatched interface on SIOCGIFMEDIA (ifm_current & 0xe0) == 0x80 (IFM_IEEE80211) and silently
      // ignores awdl0 if it stays IFM_ETHER. Match stock macOS awdl0 (0x80 = IFM_IEEE80211 | IFM_AUTO).
      const uint32_t wifiMedia = 0x80;  // IFM_IEEE80211 | IFM_AUTO
      __builtin_memcpy(registration.bytes + 0x24, &wifiMedia, sizeof wifiMedia);
      __builtin_memcpy(registration.bytes + 0x28, &wifiMedia, sizeof wifiMedia);
#endif
      // IOSkywalkNetworkInterface::getBSDNamePrefix() reads [regInfo + 0x30];
      // IOSkywalkEthernetInterface::getBSDNamePrefix() falls back to "en" only when NULL.
      static const char kAwdlPrefix[] = "awdl";
      const char *prefixPtr = kAwdlPrefix;
      __builtin_memcpy(registration.bytes + 0x30, &prefixPtr, sizeof prefixPtr);
    }

    const IOReturn queueStatus = queues_.open(this, loop, dropAwdlTx, this);
    if (queueStatus != kIOReturnSuccess) return fail(5, queueStatus);
    IOSkywalkPacketQueue *queues[ErhaiSkywalkQueues::kQueues]{};
    queues_.registrationQueues(queues);

    const IOReturn regStatus = appleRegisterEthernet(this, &registration, queues, ErhaiSkywalkQueues::kQueues,
                                                     queues_.txPool(), queues_.rxPool(), 0);
    if (regStatus != kIOReturnSuccess) return fail(6, regStatus);
    registered_ = true;

    started_ = IO80211VirtualInterface::start(controller);
    if (!started_) return fail(7, kIOReturnNotReady);

    ether_addr readback{};
    const IOReturn addrStatus = getHardwareAddress(&readback);
    if (addrStatus != kIOReturnSuccess || memcmp(&readback, &mac, sizeof mac) != 0)
      return fail(8, addrStatus != kIOReturnSuccess ? addrStatus : kIOReturnIOError);

    setProperty("IOBuiltin", true);
    setProperty("PianoAppleAwdlBSD", "waiting-for-awdl0");
    const IOReturn bsdGo = appleDeferBSD(this, false);
    if (bsdGo != kIOReturnSuccess) return fail(9, bsdGo);

    bsdPollTimer_ = IOTimerEventSource::timerEventSource(this, observeAwdlBsd);
    if (bsdPollTimer_ && loop->addEventSource(bsdPollTimer_) == kIOReturnSuccess) {
      bsdLoop_ = loop;
      bsdPollTimer_->setTimeoutMS(100);
    } else if (bsdPollTimer_) {
      bsdPollTimer_->release();
      bsdPollTimer_ = nullptr;
    }

#if defined(ERHAI_STA_AWDL_RADIO)
    rxLock_ = IOLockAlloc();
    rxRing_ = static_cast<erhai_awdl_radio::RxRing *>(IOMallocData(sizeof(erhai_awdl_radio::RxRing)));
    if (rxRing_) memset(rxRing_, 0, sizeof(*rxRing_));
    rxWake_ = IOInterruptEventSource::interruptEventSource(this, onAwdlRxDrain);
    if (rxWake_ && loop->addEventSource(rxWake_) != kIOReturnSuccess) {
      rxWake_->release();
      rxWake_ = nullptr;
    }
    if (rxLock_ && rxRing_ && rxWake_) {
      if (!bsdLoop_) bsdLoop_ = loop;
      piano_wifi_awdl_radio_client client{};
      client.version = PIANO_WIFI_AWDL_RADIO_VERSION;
      client.context = this;
      client.rx_action = onAwdlRadioRx;
      client.rx_data = onAwdlRadioDataRx;
      radioAttached_ = piano_wifi_awdl_radio_attach(&client) == 0;
    }
    pushRadioConfig();
#endif

    registerService();
    if (state) erhai_sta_awdl_probe::noteCreateActive(*state);
    return kIOReturnSuccess;
  }

  void retire()
  {
    __atomic_store_n(&retiring_, true, __ATOMIC_RELEASE);
#if defined(ERHAI_STA_AWDL_RADIO)
    if (radioAttached_) {
      piano_wifi_awdl_radio_detach(this);
      radioAttached_ = false;
    }
    if (rxWake_) {
      if (bsdLoop_) bsdLoop_->removeEventSource(rxWake_);
      rxWake_->release();
      rxWake_ = nullptr;
    }
#endif
    if (bsdPollTimer_) {
      bsdPollTimer_->cancelTimeout();
      if (bsdLoop_) {
        bsdLoop_->removeEventSource(bsdPollTimer_);
        bsdLoop_ = nullptr;
      }
      bsdPollTimer_->release();
      bsdPollTimer_ = nullptr;
    }
#if defined(ERHAI_STA_AWDL_RADIO)
    if (rxRing_) {
      IOFreeData(rxRing_, sizeof(*rxRing_));
      rxRing_ = nullptr;
    }
    if (rxLock_) {
      IOLockFree(rxLock_);
      rxLock_ = nullptr;
    }
#endif
    probeState_ = nullptr;
    queues_.quiesce();
    if (started_) {
      IO80211VirtualInterface::stop(nativeController_);
      started_ = false;
      registered_ = false;
    } else if (registered_) {
      appleDeregisterEthernet(this, 0);
      registered_ = false;
    }
    queues_.close();
    if (nativeController_ && nativeController_->isOpen(this)) nativeController_->close(this);
    if (attached_ && nativeController_) {
      detach(nativeController_);
      attached_ = false;
    }
  }
};

OSDefineMetaClassAndStructors(ErhaiAppleAwdlInterface, IO80211AWDLProtocol)
