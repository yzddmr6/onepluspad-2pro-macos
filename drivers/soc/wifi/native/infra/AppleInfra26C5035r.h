// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated from the pinned 26C5035r collection. Keep all declaration-only slots private.
#pragma once
#include <IOKit/IOService.h>

class IO80211APIUserClient;
class IO80211FlowQueueHash;
class IO80211NetworkPacket;
class IO80211Peer;
class IO80211PeerManager;
class IOSkywalkLogicalLink;
class IOSkywalkPacketBufferPool;
class IOSkywalkPacketQueue;
struct PacketSkywalkScratch;
struct TxCompletionEnqueueStats;
struct TxSubmissionDequeueStats;
struct __ifnet;
struct apple80211_ManagementInformationBasedot11_counters;
struct apple80211_cca_report;
struct apple80211_channel;
struct apple80211_chip_counters_rx;
struct apple80211_chip_counters_tx;
struct apple80211_chip_error_counters_tx;
struct apple80211_data_path_interface_stats;
struct apple80211_data_path_peer_stats;
struct apple80211_debug_command;
struct apple80211_frame_counters;
struct apple80211_infra_specific_stats;
struct apple80211_interface_availability;
struct apple80211_latency_all_ac;
struct apple80211_lqm_summary;
struct apple80211_rx_data_stall_report;
struct apple80211_scan_data;
struct apple80211_stat_report;
struct apple80211_state_data;
struct apple80211_tracker_interface_stats;
struct apple80211_wcl_advisory_info;
struct apple80211_wcl_tx_rx_latency;
struct apple80211_wcl_update_link_state;
struct apple82011_postMessage_dps;
struct ether_addr;
struct ether_header;
struct if_link_status;
struct ifdrv;
struct ifnet_init_eparams;
struct ifnet_traffic_descriptor_common;
struct ipsec_offload_policy;
struct ipsec_offload_sa;
struct mloAddrArray;
struct nicproxy_info_s;
struct nicproxy_limits_info_s;
struct packet_info_tag;
struct sockaddr_dl;
struct userPrintCtx;
enum IO80211LinkState : unsigned int;
enum apple80211_wme_ac : unsigned int;

class IOSkywalkInterface : public IOService {
  OSDeclareAbstractStructors(IOSkywalkInterface)
public:
public:
  virtual void free() override;
public:
  virtual bool init(OSDictionary*) override;
private:
  virtual bool willTerminate(IOService*, unsigned int) override;
private:
  virtual bool didTerminate(IOService*, unsigned int, bool*) override;
private:
  virtual bool handleOpen(IOService*, unsigned int, void*) override;
private:
  virtual void handleClose(IOService*, unsigned int) override;
private:
  virtual bool handleIsOpen(IOService const*) const override;
private:
  virtual IOReturn enable(unsigned int) = 0;
private:
  virtual IOReturn disable(unsigned int) = 0;
private:
  virtual void clientConnectWithTask(task*, IOService*, unsigned int);
private:
  virtual void clientDisconnect(IOService*, unsigned int);
private:
  virtual void isTerminating();
private:
  virtual void _RESERVEDIOSkywalkInterface0();
private:
  virtual void _RESERVEDIOSkywalkInterface1();
private:
  virtual void _RESERVEDIOSkywalkInterface2();
private:
  virtual void _RESERVEDIOSkywalkInterface3();
private:
  virtual void _RESERVEDIOSkywalkInterface4();
private:
  virtual void _RESERVEDIOSkywalkInterface5();
private:
  virtual void _RESERVEDIOSkywalkInterface6();
private:
  virtual void _RESERVEDIOSkywalkInterface7();
private:
  virtual void _RESERVEDIOSkywalkInterface8();
private:
  virtual void _RESERVEDIOSkywalkInterface9();
private:
  virtual void _RESERVEDIOSkywalkInterface10();
private:
  unsigned char storage[176 - sizeof(IOService)];
};
static_assert(sizeof(IOSkywalkInterface) == 176);

class IOSkywalkNetworkInterface : public IOSkywalkInterface {
  OSDeclareAbstractStructors(IOSkywalkNetworkInterface)
public:
  struct IOSkywalkTSOOptions;
  struct RegistrationInfo;
public:
  virtual void free() override;
public:
  virtual bool init(OSDictionary*) override;
private:
  virtual bool willTerminate(IOService*, unsigned int) override;
public:
  virtual void stop(IOService*) override;
private:
  virtual void joinPMtree(IOService*) override;
private:
  virtual IOReturn setAggressiveness(unsigned long, unsigned long) override;
private:
  virtual IOReturn enable(unsigned int) override;
private:
  virtual IOReturn disable(unsigned int) override;
private:
  virtual void registerNetworkInterfaceWithLogicalLink(IOSkywalkNetworkInterface::RegistrationInfo const*, IOSkywalkLogicalLink*, IOSkywalkPacketBufferPool*, IOSkywalkPacketBufferPool*, unsigned int);
private:
  virtual void deregisterLogicalLink();
private:
  virtual SInt32 initBSDInterfaceParameters(ifnet_init_eparams*, sockaddr_dl**) = 0;
private:
  virtual void prepareBSDInterface(__ifnet*, unsigned int);
private:
  virtual void finalizeBSDInterface(__ifnet*, unsigned int);
private:
  virtual void getBSDInterface() const;
private:
  virtual void setBSDName(char const*);
private:
  virtual void getBSDName() const;
private:
  virtual void processBSDCommand(__ifnet*, unsigned int, void*);
private:
  virtual void processInterfaceCommand(ifdrv*);
private:
  virtual void interfaceAdvisoryEnable(bool);
private:
  virtual void setRxFlowSteering(unsigned int, ifnet_traffic_descriptor_common*, unsigned int);
private:
  virtual void setInterfaceEnable(bool);
private:
  virtual void setRunningState(bool);
private:
  virtual void handleChosenMedia(unsigned int);
private:
  virtual void getSupportedMediaArray(unsigned int*, unsigned int*);
private:
  virtual void getPacketTapInfo(unsigned int*, unsigned int*);
private:
  virtual void getUnsentDataByteCount(unsigned int*, unsigned int*, unsigned int) const;
private:
  virtual void getSupportedWakeFlags(unsigned int*);
private:
  virtual void enableNetworkWake(unsigned int);
private:
  virtual void calculateRingSizeForQueue(IOSkywalkPacketQueue const*, unsigned int*) const;
private:
  virtual void getMaxTransferUnit();
private:
  virtual void setMaxTransferUnit(unsigned int);
private:
  virtual void getMinPacketSize();
private:
  virtual void getHardwareAssists();
private:
  virtual void setHardwareAssists(unsigned int, unsigned int);
private:
  virtual void getInterfaceFamily();
private:
  virtual void getInterfaceSubFamily();
private:
  virtual void getInitialMedia();
private:
  virtual void getFeatureFlags();
private:
  virtual void getTxDataOffset();
private:
  virtual void captureInterfaceState(unsigned int);
private:
  virtual void restoreInterfaceState(unsigned int);
private:
  virtual void setMTU(unsigned int);
private:
  virtual void bpfTap(unsigned int, unsigned int);
private:
  virtual void getBSDNamePrefix();
private:
  virtual void getBSDUnitNumber();
private:
  virtual void classNameOverride();
private:
  virtual void deferBSDAttach(bool);
private:
  virtual void reportDetailedLinkStatus(if_link_status const*);
private:
  virtual void getTSOOptions(IOSkywalkNetworkInterface::IOSkywalkTSOOptions*);
private:
  virtual void ipsecOffloadSAAdd(ipsec_offload_sa*, unsigned long long*);
private:
  virtual void ipsecOffloadSADelete(unsigned long long);
private:
  virtual void ipsecOffloadSAAdvanceESN(unsigned long long, unsigned long long);
private:
  virtual void ipsecOffloadPolicyAdd(ipsec_offload_policy*, unsigned long long*);
private:
  virtual void ipsecOffloadPolicyDelete(unsigned long long);
private:
  virtual void _RESERVEDIOSkywalkNetworkInterface0();
private:
  virtual void _RESERVEDIOSkywalkNetworkInterface1();
private:
  virtual void _RESERVEDIOSkywalkNetworkInterface2();
private:
  virtual void _RESERVEDIOSkywalkNetworkInterface3();
private:
  virtual void _RESERVEDIOSkywalkNetworkInterface4();
private:
  virtual void _RESERVEDIOSkywalkNetworkInterface5();
private:
  virtual void _RESERVEDIOSkywalkNetworkInterface6();
private:
  virtual void _RESERVEDIOSkywalkNetworkInterface7();
private:
  virtual void _RESERVEDIOSkywalkNetworkInterface8();
private:
  virtual void _RESERVEDIOSkywalkNetworkInterface9();
private:
  unsigned char storage[224 - sizeof(IOSkywalkInterface)];
};
static_assert(sizeof(IOSkywalkNetworkInterface) == 224);

class IOSkywalkEthernetInterface : public IOSkywalkNetworkInterface {
  OSDeclareAbstractStructors(IOSkywalkEthernetInterface)
public:
public:
  virtual void free() override;
public:
  virtual bool init(OSDictionary*) override;
private:
  virtual IOReturn newUserClient(task*, void*, unsigned int, OSDictionary*, IOUserClient**) override;
private:
  virtual IOReturn setPowerState(unsigned long, IOService*) override;
private:
  virtual IOReturn enable(unsigned int) override;
private:
  virtual SInt32 initBSDInterfaceParameters(ifnet_init_eparams*, sockaddr_dl**) override;
private:
  virtual void prepareBSDInterface(__ifnet*, unsigned int) override;
private:
  virtual void processBSDCommand(__ifnet*, unsigned int, void*) override;
private:
  virtual void getPacketTapInfo(unsigned int*, unsigned int*) override;
private:
  virtual void enableNetworkWake(unsigned int) override;
private:
  virtual void getMaxTransferUnit() override;
private:
  virtual void getMinPacketSize() override;
private:
  virtual void getInterfaceFamily() override;
private:
  virtual void getInterfaceSubFamily() override;
private:
  virtual void getInitialMedia() override;
private:
  virtual void getBSDNamePrefix() override;
public:
  virtual IOReturn getHardwareAddress(ether_addr*);
private:
  virtual void setHardwareAddress(ether_addr*);
private:
  virtual void setLinkLayerAddress(ether_addr*);
private:
  virtual void configureMulticastFilter(unsigned int, ether_addr const*, unsigned int);
private:
  virtual void setMulticastAddresses(ether_addr const*, unsigned int);
private:
  virtual void setAllMulticastModeEnable(bool);
private:
  virtual void setPromiscuousModeEnable(bool, unsigned int);
private:
  virtual void reportNicProxyLimits(nicproxy_limits_info_s);
private:
  virtual void hwConfigNicProxyData(nicproxy_info_s*);
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface0();
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface1();
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface2();
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface3();
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface4();
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface5();
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface6();
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface7();
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface8();
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface9();
private:
  virtual void _RESERVEDIOSkywalkEthernetInterface10();
private:
  unsigned char storage[288 - sizeof(IOSkywalkNetworkInterface)];
};
static_assert(sizeof(IOSkywalkEthernetInterface) == 288);

class IO80211SkywalkInterface : public IOSkywalkEthernetInterface {
  OSDeclareAbstractStructors(IO80211SkywalkInterface)
public:
public:
  virtual bool init() override;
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
  virtual IOReturn newUserClient(task*, void*, unsigned int, OSDictionary*, IOUserClient**) override;
private:
  virtual const char * stringFromReturn(int) override;
private:
  virtual int errnoFromReturn(int) override;
private:
  virtual IOReturn setPowerState(unsigned long, IOService*) override;
private:
  virtual unsigned long maxCapabilityForDomainState(unsigned long) override;
private:
  virtual unsigned long initialPowerStateForDomainState(unsigned long) override;
private:
  virtual IOReturn enable(unsigned int) override;
private:
  virtual IOReturn disable(unsigned int) override;
private:
  virtual SInt32 initBSDInterfaceParameters(ifnet_init_eparams*, sockaddr_dl**) override;
private:
  virtual void prepareBSDInterface(__ifnet*, unsigned int) override;
private:
  virtual void processBSDCommand(__ifnet*, unsigned int, void*) override;
private:
  virtual void setInterfaceEnable(bool) override;
private:
  virtual void setRunningState(bool) override;
private:
  virtual void handleChosenMedia(unsigned int) override;
private:
  virtual void getSupportedMediaArray(unsigned int*, unsigned int*) override;
private:
  virtual void getFeatureFlags() override;
private:
  virtual void classNameOverride() override;
public:
  virtual IOReturn getHardwareAddress(ether_addr*) override;
private:
  virtual void setHardwareAddress(ether_addr*) override;
private:
  virtual void setPromiscuousModeEnable(bool, unsigned int) override;
private:
  virtual void createPeerManager();
private:
  virtual void createPeer(unsigned char const*, IO80211PeerManager*);
public:
  virtual void postMessage(unsigned int, void*, unsigned long, bool);
private:
  virtual void postMessageOutOfOrder(unsigned int, void*, unsigned long, bool);
private:
  virtual void reportDataPathEvents(unsigned int, void*, unsigned long, bool);
private:
  virtual void recordOutputPackets(TxSubmissionDequeueStats*, TxSubmissionDequeueStats*);
private:
  virtual void recordOutputPacket(apple80211_wme_ac, int, int);
private:
  virtual void logTxPacket(IO80211NetworkPacket*, PacketSkywalkScratch*, apple80211_wme_ac, bool);
private:
  virtual void logTxCompletionPacket(IO80211NetworkPacket*, PacketSkywalkScratch*, unsigned char*, apple80211_wme_ac, int, unsigned int, bool, bool);
private:
  virtual void recordCompletionPackets(TxCompletionEnqueueStats*, TxCompletionEnqueueStats*);
private:
  virtual void inputPacket(IO80211NetworkPacket*, packet_info_tag*, ether_header*, bool*, bool);
private:
  virtual void forwardInfraRelayPackets(IO80211NetworkPacket*, ether_header*);
private:
  virtual void logSkywalkTxReqPacket(IO80211NetworkPacket*, PacketSkywalkScratch*, unsigned char*, apple80211_wme_ac, bool);
private:
  virtual void pendingPackets(unsigned char);
private:
  virtual void packetSpace(unsigned char);
private:
  virtual void isChipInterfaceReady();
private:
  virtual void isDebounceOnGoing();
private:
  virtual void linkState();
private:
  virtual void setScanningState(unsigned int, bool, apple80211_scan_data*, int);
private:
  virtual void setDataPathState(bool);
private:
  virtual void getScanManager();
private:
  virtual void getController();
private:
  virtual void updateLinkParameters(apple80211_interface_availability*);
private:
  virtual void updateInterfaceCoexRiskPct(unsigned long long);
private:
  virtual void setLQM(unsigned long long);
private:
  virtual void updateLinkStatus();
private:
  virtual void updateLinkStatusGated();
private:
  virtual void setInterfaceExtendedCCA(apple80211_channel, apple80211_cca_report*);
private:
  virtual void setInterfaceCCA(apple80211_channel, int);
private:
  virtual void setInterfaceNF(apple80211_channel, long long);
private:
  virtual void setInterfaceOFDMDesense(apple80211_channel, long long);
private:
  virtual void removePacketQueue(IO80211FlowQueueHash*);
private:
  virtual void setDebugFlags(unsigned long long, unsigned int);
private:
  virtual void debugFlags();
private:
  virtual void setInterfaceChipCounters(apple80211_stat_report*, apple80211_chip_counters_tx*, apple80211_chip_error_counters_tx*, apple80211_chip_counters_rx*);
private:
  virtual void setInterfaceMIBdot11(apple80211_stat_report*, apple80211_ManagementInformationBasedot11_counters*);
private:
  virtual void setFrameStats(apple80211_stat_report*, apple80211_frame_counters*);
private:
  virtual void setInfraSpecificFrameStats(apple80211_stat_report*, apple80211_infra_specific_stats*);
private:
  virtual void setRxDataStallStats(apple80211_stat_report*, apple80211_rx_data_stall_report*);
private:
  virtual void getWmeTxCounters(unsigned long long*);
private:
  virtual void setPeerManagerLogFlag(unsigned int, unsigned int, unsigned int);
private:
  virtual void setWoWEnabled(bool);
private:
  virtual void wowEnabled();
private:
  virtual void printDataPath(userPrintCtx*);
private:
  virtual void getDataQueueDepth();
private:
  virtual void findOrCreateFlowQueue(IO80211FlowQueueHash);
private:
  virtual void findOrCreateFlowQueueWithCache(IO80211FlowQueueHash, bool*);
private:
  virtual void findExistingFlowQueue(IO80211FlowQueueHash);
private:
  virtual void removePacketQueue(IO80211FlowQueueHash const*);
private:
  virtual void flushPacketQueues();
private:
  virtual void cachePeer(ether_addr*, unsigned int*);
private:
  virtual void shouldLog(unsigned long long);
private:
  virtual void vlogDebug(unsigned long long, char const*, char*);
private:
  virtual void vlogDebugBPF(unsigned long long, char const*, char*);
private:
  virtual void createLinkQualityMonitor(IO80211Peer*, bool);
private:
  virtual void releaseLinkQualityMonitor(IO80211Peer*);
private:
  virtual void getP2PSkywalkPeerMgr();
private:
  virtual void isCommandProhibited(int);
private:
  virtual void findPeer(ether_addr&);
private:
  virtual void setNotificationProperty(OSSymbol const*, OSObject const*);
private:
  virtual void getWorkerMatchingDict(OSString*);
public:
  virtual bool init(IOService*, ether_addr*);
private:
  virtual void isInterfaceEnabled();
private:
  virtual void getSelfMacAddr();
private:
  virtual void getPacketPool(OSString*);
private:
  virtual void getLogger() const;
private:
  virtual void handleSIOCSIFADDR();
private:
  virtual void debugHandler(apple80211_debug_command*);
private:
  virtual void statsDump();
private:
  virtual void powerOnNotification();
private:
  virtual void powerOffNotification();
private:
  virtual void getTxQueueDepth();
private:
  virtual void getRxQueueCapacity();
private:
  virtual void updateRxCounter(unsigned long long);
private:
  virtual void getMultiCastQueue();
private:
  virtual void getAssocState();
private:
  virtual void notifyQueueState(apple80211_wme_ac, unsigned short);
private:
  virtual void getTxHeadroom();
private:
  virtual void getRxCompQueue();
private:
  virtual void getTxCompQueue();
private:
  virtual void getTxSubQueue(apple80211_wme_ac);
private:
  virtual void getTxPacketPool();
private:
  virtual void getRxPacketPool();
private:
  virtual void enableDatapath();
private:
  virtual void disableDatapath();
private:
  virtual void getNumTxQueues();
private:
  virtual void getLQMSummary(apple80211_lqm_summary*);
private:
  virtual void getEventPipeSize();
private:
  virtual void createEventPipe(IO80211APIUserClient*);
private:
  virtual void destroyEventPipe(IO80211APIUserClient*);
private:
  virtual void setUserBufferInfo(IOMemoryDescriptor*, unsigned long long);
private:
  virtual void postMessageIOUC(char const*, unsigned int, void*, unsigned long);
private:
  virtual void isIOUCPipeOpened();
private:
  virtual void getRingMD(IO80211APIUserClient*, unsigned long long);
private:
  virtual void attachPeer(ether_addr*);
private:
  virtual void detachPeer(ether_addr*);
private:
  virtual void postPeerPresenceDone(ether_addr*, bool);
private:
  virtual void setDebugTrafficReport(bool);
private:
  virtual void getDataPathInterfaceStats(apple80211_data_path_interface_stats*);
private:
  virtual void getTotalRxUnicastFrames(apple80211_tracker_interface_stats&);
private:
  virtual void getDataPathPeerStats(apple80211_data_path_peer_stats*);
private:
  virtual void getLastQueuePacketTime(ether_addr*);
private:
  virtual void getLastRxUnicastLinkActivityTime(ether_addr*);
private:
  virtual void updateInterfaceDataStats(apple80211_data_path_interface_stats*);
private:
  virtual void updatePeerDataStats(apple80211_data_path_peer_stats*);
private:
  virtual void logTxLatency(unsigned char*, unsigned int, unsigned long long);
private:
  virtual void logRxLatency(unsigned int, unsigned long long);
private:
  virtual void getNClearTxRxLatency(apple80211_latency_all_ac*, apple80211_latency_all_ac*);
private:
  virtual void getLastTxTimeStamp(unsigned long long&);
private:
  virtual void getLastRxTimeStamp(unsigned long long&);
private:
  virtual void syncDPSStats(apple82011_postMessage_dps*);
private:
  unsigned char storage[296 - sizeof(IOSkywalkEthernetInterface)];
};
static_assert(sizeof(IO80211SkywalkInterface) == 296);

class IO80211InfraInterface : public IO80211SkywalkInterface {
  OSDeclareAbstractStructors(IO80211InfraInterface)
public:
public:
  virtual bool init() override;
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
  virtual IOReturn setPowerState(unsigned long, IOService*) override;
private:
  virtual SInt32 initBSDInterfaceParameters(ifnet_init_eparams*, sockaddr_dl**) override;
private:
  virtual void prepareBSDInterface(__ifnet*, unsigned int) override;
private:
  virtual void processBSDCommand(__ifnet*, unsigned int, void*) override;
private:
  virtual void setInterfaceEnable(bool) override;
private:
  virtual void getHardwareAssists() override;
private:
  virtual void bpfTap(unsigned int, unsigned int) override;
private:
  virtual void hwConfigNicProxyData(nicproxy_info_s*) override;
private:
  virtual void postMessage(unsigned int, void*, unsigned long, bool) override;
private:
  virtual void postMessageOutOfOrder(unsigned int, void*, unsigned long, bool) override;
private:
  virtual void recordOutputPackets(TxSubmissionDequeueStats*, TxSubmissionDequeueStats*) override;
private:
  virtual void logTxPacket(IO80211NetworkPacket*, PacketSkywalkScratch*, apple80211_wme_ac, bool) override;
private:
  virtual void logTxCompletionPacket(IO80211NetworkPacket*, PacketSkywalkScratch*, unsigned char*, apple80211_wme_ac, int, unsigned int, bool, bool) override;
private:
  virtual void recordCompletionPackets(TxCompletionEnqueueStats*, TxCompletionEnqueueStats*) override;
private:
  virtual void inputPacket(IO80211NetworkPacket*, packet_info_tag*, ether_header*, bool*, bool) override;
private:
  virtual void pendingPackets(unsigned char) override;
private:
  virtual void packetSpace(unsigned char) override;
private:
  virtual void isDebounceOnGoing() override;
private:
  virtual void linkState() override;
private:
  virtual void setScanningState(unsigned int, bool, apple80211_scan_data*, int) override;
private:
  virtual void setDataPathState(bool) override;
private:
  virtual void getScanManager() override;
private:
  virtual void updateLinkParameters(apple80211_interface_availability*) override;
private:
  virtual void updateInterfaceCoexRiskPct(unsigned long long) override;
private:
  virtual void setLQM(unsigned long long) override;
private:
  virtual void updateLinkStatus() override;
private:
  virtual void updateLinkStatusGated() override;
private:
  virtual void setInterfaceExtendedCCA(apple80211_channel, apple80211_cca_report*) override;
private:
  virtual void setInterfaceCCA(apple80211_channel, int) override;
private:
  virtual void setInterfaceNF(apple80211_channel, long long) override;
private:
  virtual void setInterfaceOFDMDesense(apple80211_channel, long long) override;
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
  virtual void setRxDataStallStats(apple80211_stat_report*, apple80211_rx_data_stall_report*) override;
private:
  virtual void getWmeTxCounters(unsigned long long*) override;
private:
  virtual void setPeerManagerLogFlag(unsigned int, unsigned int, unsigned int) override;
private:
  virtual void setWoWEnabled(bool) override;
private:
  virtual void wowEnabled() override;
private:
  virtual void createLinkQualityMonitor(IO80211Peer*, bool) override;
private:
  virtual void releaseLinkQualityMonitor(IO80211Peer*) override;
private:
  virtual void getAssocState() override;
private:
  virtual void getLQMSummary(apple80211_lqm_summary*) override;
private:
  virtual void setLinkState(IO80211LinkState, unsigned int, bool, unsigned int, unsigned int);
private:
  virtual void setLinkStateInternal(IO80211LinkState, unsigned int, bool, unsigned int, unsigned int);
private:
  virtual void setCurrentApAddress(ether_addr*);
private:
  virtual void setWCL_ADVISORTY_INFO(apple80211_wcl_advisory_info*);
private:
  virtual void getWCL_TX_RX_LATENCY(apple80211_wcl_tx_rx_latency*);
private:
  virtual void setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state*);
private:
  virtual void createLQMData();
private:
  virtual void setBT_COEX_FLAGS(apple80211_state_data*);
public:
  virtual IOReturn setMacAddress(mloAddrArray&) = 0;
private:
  unsigned char storage[304 - sizeof(IO80211SkywalkInterface)];
};
static_assert(sizeof(IO80211InfraInterface) == 304);
