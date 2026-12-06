// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AppleInfra26C5035r.h"
struct apple80211_aggressive_edca;
struct apple80211_awdl_af_sec_payload_request;
struct apple80211_awdl_af_tx_mode;
struct apple80211_awdl_bssid;
struct apple80211_awdl_cap;
struct apple80211_awdl_cca;
struct apple80211_awdl_config_request;
struct apple80211_awdl_dev_stats;
struct apple80211_awdl_device_capabilities;
struct apple80211_awdl_dfsp_config;
struct apple80211_awdl_dfsp_ucsa_config;
struct apple80211_awdl_election_id;
struct apple80211_awdl_election_metric;
struct apple80211_awdl_election_params;
struct apple80211_awdl_election_rssi_thresholds;
struct apple80211_awdl_extension_state_machine_parameter;
struct apple80211_awdl_master_channel;
struct apple80211_awdl_min_rate;
struct apple80211_awdl_oob_request;
struct apple80211_awdl_peer_traffic_registration;
struct apple80211_awdl_presence_mode;
struct apple80211_awdl_psf_dwell_params;
struct apple80211_awdl_secondary_master_channel;
struct apple80211_awdl_sync_channel_sequence;
struct apple80211_awdl_sync_enabled;
struct apple80211_awdl_sync_frame_template;
struct apple80211_awdl_sync_params;
struct apple80211_awdl_sync_state;
struct apple80211_awdl_txcal_period;
struct apple80211_bssid_data;
struct apple80211_channel_data;
struct apple80211_companion_skywalk_if_create;
struct apple80211_encrypt;
struct apple80211_key;
struct apple80211_llw_params;
struct apple80211_p2p_coex_protection;
struct apple80211_peer_cache_control;
struct apple80211_peer_cache_maximum_size;
struct apple80211_rtg_peer_stats_cfg;
struct apple80211_ssid_data;
struct apple80211_tx_rate;
struct awdl_peer_advert_add;
struct packetCounters_t;
struct peerSlotDataStats;

class IO80211VirtualInterface : public IO80211SkywalkInterface {
  OSDeclareAbstractStructors(IO80211VirtualInterface)
public:
public:
  virtual void free() override;
private:
  virtual IOReturn configureReport(IOReportChannelList*, unsigned int, void*, void*) override;
private:
  virtual IOReturn updateReport(IOReportChannelList*, unsigned int, void*, void*) override;
public:
  virtual bool start(IOService*) override;
public:
  virtual void stop(IOService*) override;
private:
  virtual bool terminate(unsigned int) override;
public:
  virtual bool attach(IOService*) override;
public:
  virtual void detach(IOService*) override;
private:
  virtual IOReturn newUserClient(task*, void*, unsigned int, OSDictionary*, IOUserClient**) override;
private:
  virtual const char * stringFromReturn(int) override;
private:
  virtual IOReturn setPowerState(unsigned long, IOService*) override;
private:
  virtual IOReturn enable(unsigned int) override;
private:
  virtual void prepareBSDInterface(__ifnet*, unsigned int) override;
private:
  virtual void processBSDCommand(__ifnet*, unsigned int, void*) override;
private:
  virtual void setInterfaceEnable(bool) override;
private:
  virtual void getFeatureFlags() override;
private:
  virtual void bpfTap(unsigned int, unsigned int) override;
private:
  virtual void setMulticastAddresses(ether_addr const*, unsigned int) override;
private:
  virtual void createPeerManager() override;
private:
  virtual void postMessage(unsigned int, void*, unsigned long, bool) override;
private:
  virtual void logTxPacket(IO80211NetworkPacket*, PacketSkywalkScratch*, apple80211_wme_ac, bool) override;
private:
  virtual void logTxCompletionPacket(IO80211NetworkPacket*, PacketSkywalkScratch*, unsigned char*, apple80211_wme_ac, int, unsigned int, bool, bool) override;
private:
  virtual void inputPacket(IO80211NetworkPacket*, packet_info_tag*, ether_header*, bool*, bool) override;
private:
  virtual void logSkywalkTxReqPacket(IO80211NetworkPacket*, PacketSkywalkScratch*, unsigned char*, apple80211_wme_ac, bool) override;
private:
  virtual void pendingPackets(unsigned char) override;
private:
  virtual void packetSpace(unsigned char) override;
private:
  virtual void linkState() override;
private:
  virtual void setScanningState(unsigned int, bool, apple80211_scan_data*, int) override;
private:
  virtual void updateLinkParameters(apple80211_interface_availability*) override;
private:
  virtual void updateInterfaceCoexRiskPct(unsigned long long) override;
private:
  virtual void setInterfaceNF(apple80211_channel, long long) override;
private:
  virtual void setDebugFlags(unsigned long long, unsigned int) override;
private:
  virtual void debugFlags() override;
private:
  virtual void setInterfaceChipCounters(apple80211_stat_report*, apple80211_chip_counters_tx*, apple80211_chip_error_counters_tx*, apple80211_chip_counters_rx*) override;
private:
  virtual void setInterfaceMIBdot11(apple80211_stat_report*, apple80211_ManagementInformationBasedot11_counters*) override;
private:
  virtual void setFrameStats(apple80211_stat_report*, apple80211_frame_counters*) override;
private:
  virtual void setInfraSpecificFrameStats(apple80211_stat_report*, apple80211_infra_specific_stats*) override;
private:
  virtual void getWmeTxCounters(unsigned long long*) override;
private:
  virtual void setWoWEnabled(bool) override;
private:
  virtual void wowEnabled() override;
private:
  virtual void printDataPath(userPrintCtx*) override;
private:
  virtual void findOrCreateFlowQueue(IO80211FlowQueueHash) override;
private:
  virtual void findOrCreateFlowQueueWithCache(IO80211FlowQueueHash, bool*) override;
private:
  virtual void findExistingFlowQueue(IO80211FlowQueueHash) override;
private:
  virtual void removePacketQueue(IO80211FlowQueueHash const*) override;
private:
  virtual void flushPacketQueues() override;
private:
  virtual void cachePeer(ether_addr*, unsigned int*) override;
private:
  virtual void shouldLog(unsigned long long) override;
private:
  virtual void vlogDebug(unsigned long long, char const*, char*) override;
private:
  virtual void vlogDebugBPF(unsigned long long, char const*, char*) override;
private:
  virtual void getP2PSkywalkPeerMgr() override;
private:
  virtual void findPeer(ether_addr&) override;
private:
  virtual void getEventPipeSize() override;
private:
  virtual void createEventPipe(IO80211APIUserClient*) override;
public:
  virtual bool init(IO80211Controller*, ether_addr*, unsigned int, char const*);
private:
  virtual void setLinkState(IO80211LinkState, unsigned int);
private:
  virtual void forwardPacket(IO80211NetworkPacket*);
private:
  virtual void handleIoctl(__ifnet*, unsigned long, void*);
private:
  virtual void addPeerToCache(unsigned char*);
private:
  virtual void deletePeerFromCache(unsigned char*);
private:
  virtual void handleDebugCmd(apple80211_debug_command*);
private:
  virtual void getPeerSlotDataStats(ether_addr*, bool, peerSlotDataStats*);
private:
  virtual void getPeerDataStats(ether_addr*, bool, packetCounters_t*);
private:
  virtual void clearPeerDataStats(ether_addr*, bool);
private:
  virtual void setAwdlCurrentChannelSequenceIndex(unsigned int);
private:
  virtual void isOutputFlowControlled();
private:
  virtual void setOutputFlowControlled();
private:
  virtual void clearOutputFlowControlled();
private:
  virtual void flushFlowQueues(ether_addr*);
private:
  virtual void configureAQMOutput();
private:
  virtual void attachToBpf();
private:
  virtual void configureIfnet();
private:
  virtual void reset();
private:
  virtual void dupAndTransmitMcastPacket(IO80211NetworkPacket*, unsigned char*, unsigned char*);
private:
  virtual void freeMulticastPacket(IO80211NetworkPacket*);
private:
  virtual void triggerAWDLMulticastTx(unsigned int, unsigned char);
private:
  virtual void p2pMulticastTx(IO80211NetworkPacket**, unsigned int);
private:
  virtual void p2pMulticastTx(unsigned int, bool);
private:
  virtual void signalMulticastPackets(unsigned int, unsigned int);
private:
  virtual void getTotalUnicastInputPacketCount();
private:
  virtual void getTotalUnicastOutputPacketCount();
private:
  virtual void sendPendingPacketsToStack(IO80211NetworkPacket**, unsigned int);
private:
  virtual void freePendingPackets(IO80211NetworkPacket**, unsigned int);
public:
  virtual IOReturn setMacAddress(ether_addr&) = 0;
private:
  virtual void _RESERVEDIO80211VirtualInterface0();
private:
  virtual void _RESERVEDIO80211VirtualInterface1();
private:
  virtual void _RESERVEDIO80211VirtualInterface2();
private:
  virtual void _RESERVEDIO80211VirtualInterface3();
private:
  virtual void _RESERVEDIO80211VirtualInterface4();
private:
  virtual void _RESERVEDIO80211VirtualInterface5();
private:
  virtual void _RESERVEDIO80211VirtualInterface6();
private:
  virtual void _RESERVEDIO80211VirtualInterface7();
private:
  virtual void _RESERVEDIO80211VirtualInterface8();
private:
  virtual void _RESERVEDIO80211VirtualInterface9();
private:
  virtual void _RESERVEDIO80211VirtualInterface10();
private:
  virtual void _RESERVEDIO80211VirtualInterface11();
private:
  virtual void _RESERVEDIO80211VirtualInterface12();
private:
  virtual void _RESERVEDIO80211VirtualInterface13();
private:
  virtual void _RESERVEDIO80211VirtualInterface14();
private:
  virtual void _RESERVEDIO80211VirtualInterface15();
private:
  unsigned char storage[304 - sizeof(IO80211SkywalkInterface)];
};
static_assert(sizeof(IO80211VirtualInterface) == 304);

class IO80211AWDLProtocol : public IO80211VirtualInterface {
  OSDeclareAbstractStructors(IO80211AWDLProtocol)
public:
  virtual IOReturn getSSID(apple80211_ssid_data*) = 0;
  virtual IOReturn getCHANNEL(apple80211_channel_data*) = 0;
  virtual IOReturn getBSSID(apple80211_bssid_data*) = 0;
  virtual IOReturn getSTATE(apple80211_state_data*) = 0;
  virtual IOReturn getAWDL_SYNC_PARAMS(apple80211_awdl_sync_params*) = 0;
  virtual IOReturn getAWDL_SYNC_ENABLED(apple80211_awdl_sync_enabled*) = 0;
  virtual IOReturn getAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(apple80211_awdl_extension_state_machine_parameter*) = 0;
  virtual IOReturn getAWDL_ELECTION_ID(apple80211_awdl_election_id*) = 0;
  virtual IOReturn getAWDL_ELECTION_METRIC(apple80211_awdl_election_metric*) = 0;
  virtual IOReturn getAWDL_SYNCHRONIZATION_CHANNEL_SEQUENCE(apple80211_awdl_sync_channel_sequence*) = 0;
  virtual IOReturn getPEER_CACHE_MAXIMUM_SIZE(apple80211_peer_cache_maximum_size*) = 0;
  virtual IOReturn getAWDL_MASTER_CHANNEL(apple80211_awdl_master_channel*) = 0;
  virtual IOReturn getAWDL_SYNC_STATE(apple80211_awdl_sync_state*) = 0;
  virtual IOReturn getAWDL_ELECTION_RSSI_THRESHOLDS(apple80211_awdl_election_rssi_thresholds*) = 0;
  virtual IOReturn getAWDL_PRESENCE_MODE(apple80211_awdl_presence_mode*) = 0;
  virtual IOReturn getAWDL_ELECTION_PARAMS(apple80211_awdl_election_params*) = 0;
  virtual IOReturn getAWDL_DEVICE_CAPABILITIES(apple80211_awdl_device_capabilities*) = 0;
  virtual IOReturn getAWDL_SECONDARY_MASTER_CHANNEL(apple80211_awdl_secondary_master_channel*) = 0;
  virtual IOReturn getAWDL_AF_TX_MODE(apple80211_awdl_af_tx_mode*) = 0;
  virtual IOReturn getAWDL_MIN_RATE(apple80211_awdl_min_rate*) = 0;
  virtual IOReturn getAWDL_ENCRYPTION_TYPE(apple80211_encrypt*) = 0;
  virtual IOReturn getAWDL_TXCAL_PERIOD(apple80211_awdl_txcal_period*) = 0;
  virtual IOReturn getAWDL_DEV_STATS(apple80211_awdl_dev_stats*) = 0;
  virtual IOReturn getAWDL_DFSP_CONFIG(apple80211_awdl_dfsp_config*) = 0;
  virtual IOReturn getAWDL_CCA(apple80211_awdl_cca*) = 0;
  virtual IOReturn getAWDL_AF_SECONDARY_PAYLOAD_CAPABILITIES(apple80211_awdl_cap*) = 0;
  virtual IOReturn getLLW_PARAMS(apple80211_llw_params*) = 0;
  virtual IOReturn setSSID(apple80211_ssid_data*) = 0;
  virtual IOReturn setCHANNEL(apple80211_channel_data*) = 0;
  virtual IOReturn setAWDL_SYNC_PARAMS(apple80211_awdl_sync_params*) = 0;
  virtual IOReturn setAWDL_SYNC_ENABLED(apple80211_awdl_sync_enabled*) = 0;
  virtual IOReturn setAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(apple80211_awdl_extension_state_machine_parameter*) = 0;
  virtual IOReturn setAWDL_ELECTION_ID(apple80211_awdl_election_id*) = 0;
  virtual IOReturn setAWDL_BSSID(apple80211_awdl_bssid*) = 0;
  virtual IOReturn setAWDL_ELECTION_METRIC(apple80211_awdl_election_metric*) = 0;
  virtual IOReturn setAWDL_SYNCHRONIZATION_CHANNEL_SEQUENCE(apple80211_awdl_sync_channel_sequence*) = 0;
  virtual IOReturn setAWDL_MASTER_CHANNEL(apple80211_awdl_master_channel*) = 0;
  virtual IOReturn setAWDL_SYNC_STATE(apple80211_awdl_sync_state*) = 0;
  virtual IOReturn setAWDL_ELECTION_RSSI_THRESHOLDS(apple80211_awdl_election_rssi_thresholds*) = 0;
  virtual IOReturn setAWDL_PRESENCE_MODE(apple80211_awdl_presence_mode*) = 0;
  virtual IOReturn setPEER_CACHE_CONTROL(apple80211_peer_cache_control*) = 0;
  virtual IOReturn setAWDL_OOB_REQUEST(apple80211_awdl_oob_request*) = 0;
  virtual IOReturn setAWDL_SYNC_FRAME_TEMPLATE(apple80211_awdl_sync_frame_template*) = 0;
  virtual IOReturn setAWDL_ELECTION_PARAMS(apple80211_awdl_election_params*) = 0;
  virtual IOReturn setAWDL_PEER_TRAFFIC_REGISTRATION(apple80211_awdl_peer_traffic_registration*) = 0;
  virtual IOReturn setAWDL_SECONDARY_MASTER_CHANNEL(apple80211_awdl_secondary_master_channel*) = 0;
  virtual IOReturn setAWDL_AF_TX_MODE(apple80211_awdl_af_tx_mode*) = 0;
  virtual IOReturn setAWDL_MIN_RATE(apple80211_awdl_min_rate*) = 0;
  virtual IOReturn setAWDL_ENCRYPTION_KEYS(apple80211_key*) = 0;
  virtual IOReturn setAWDL_ENCRYPTION_TYPE(apple80211_encrypt*) = 0;
  virtual IOReturn setAWDL_OOB_AUTO_REQUEST(apple80211_awdl_oob_request*) = 0;
  virtual IOReturn setAWDL_TXCAL_PERIOD(apple80211_awdl_txcal_period*) = 0;
  virtual IOReturn setAWDL_AWDL_ADVERTISERS(awdl_peer_advert_add*) = 0;
  virtual IOReturn setAWDL_DFSP_CONFIG(apple80211_awdl_dfsp_config*) = 0;
  virtual IOReturn setAWDL_DFSP_UCSA_CONFIG(apple80211_awdl_dfsp_ucsa_config*) = 0;
  virtual IOReturn setCOMPANION_SKYWALK_IF_CREATE(apple80211_companion_skywalk_if_create*) = 0;
  virtual IOReturn setAWDL_OOB_SEC_PAYLOAD_REQUEST(apple80211_awdl_af_sec_payload_request*) = 0;
  virtual IOReturn setLLW_PARAMS(apple80211_llw_params*) = 0;
  virtual IOReturn setTX_RATE(apple80211_tx_rate*) = 0;
  virtual IOReturn setP2P_COEX_PROTECTION(apple80211_p2p_coex_protection*) = 0;
  virtual IOReturn setPSF_DWELL(apple80211_awdl_psf_dwell_params*) = 0;
  virtual IOReturn setAWDL_CONFIG(apple80211_awdl_config_request*) = 0;
  virtual IOReturn setAWDL_RTG_PEER_STATS_CONFIG(apple80211_rtg_peer_stats_cfg*) = 0;
  virtual IOReturn setAGGRESSIVE_EDCA(apple80211_aggressive_edca*) = 0;
};
static_assert(sizeof(IO80211AWDLProtocol) == 304);
