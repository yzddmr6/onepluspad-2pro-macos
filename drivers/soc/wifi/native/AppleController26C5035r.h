// SPDX-License-Identifier: BSD-2-Clause-Patent
// Declarations pinned to the arm64e IO80211Family in macOS 27.3 build 26C5035r.
// Do not use them with a different collection. Every derived slot is audited
// against that collection before this experiment is allowed to publish.
#pragma once

// The stock IONetworkController uses the four networking SPI slots 331–334.
#define __PRIVATE_SPI__
#include <IOKit/network/IOEthernetController.h>
#undef __PRIVATE_SPI__

class CCLogStream;
class CCPipe;
class CommonFaultReporter;
class FlowIdMetadata;
class IO80211FlowQueue;
class IO80211FlowQueueLegacy;
class IO80211InterfaceAVCAdvisory;
class IO80211RecursiveLock;
class IO80211PostOffice;
class IO80211SkywalkInterface;
class IO80211VirtualInterface;
class IO80211WorkQueue;
struct apple80211_capability_data;
struct apple80211_country_code_data;
struct apple80211_debug_command;
struct apple80211_platform_config;
struct apple80211_power_data;
struct apple80211_tracker_stats;
struct apple80211_version_data;
struct ether_addr;
enum IO80211CountryCodeOp : unsigned int;
enum IO80211FeatureCode : unsigned int;

class IO80211Controller : public IOEthernetController {
  OSDeclareAbstractStructors(IO80211Controller)
public:
  void free() override;
  bool init(OSDictionary *) override;
  IOReturn configureReport(IOReportChannelList *, unsigned int, void *, void *) override;
  IOReturn updateReport(IOReportChannelList *, unsigned int, void *, void *) override;
  bool start(IOService *) override;
  void stop(IOService *) override;
  IOWorkLoop *getWorkLoop() const override;
  const char *stringFromReturn(int) override;
  int errnoFromReturn(int) override;
  UInt32 getFeatures() const override;
  const OSString *newVendorString() const override;
  const OSString *newModelString() const override;
  bool createWorkLoop() override;
  IOReturn getHardwareAddress(IOEthernetAddress *) override;
  IOReturn setMulticastMode(bool) override;
  IOReturn setPromiscuousMode(bool) override;

  // Slots 400–421. The pure signatures were checked against their stock PAC
  // discriminators and the inherited entries resolve to Apple's code.
  virtual bool isCommandProhibited(int) = 0;
  virtual bool createWorkQueue();
  virtual void debugStateInit();
  virtual IO80211WorkQueue *getWorkQueue() const;
  virtual void requestPacketTx(void *, unsigned int);
  virtual IOCommandGate *getIO80211CommandGate() const;
  virtual IO80211SkywalkInterface *getPrimarySkywalkInterface();
  virtual int bpfOutputPacket(OSObject *, unsigned int, struct __mbuf *);
  virtual SInt32 monitorModeSetEnabled(bool, unsigned int);
  virtual SInt32 handleCardSpecific(IO80211SkywalkInterface *, unsigned long, void *, bool) = 0;
  virtual UInt32 hardwareOutputQueueDepth();
  virtual SInt32 performCountryCodeOperation(IO80211CountryCodeOp);
  virtual void dataLinkLayerAttachComplete();
  virtual SInt32 enableFeature(IO80211FeatureCode, void *);
  virtual IOReturn getDRIVER_VERSION(IO80211SkywalkInterface *, apple80211_version_data *) = 0;
  virtual IOReturn getHARDWARE_VERSION(IO80211SkywalkInterface *, apple80211_version_data *) = 0;
  virtual IOReturn getCARD_CAPABILITIES(IO80211SkywalkInterface *, apple80211_capability_data *) = 0;
  virtual IOReturn getPOWER(IO80211SkywalkInterface *, apple80211_power_data *) = 0;
  virtual IOReturn setPOWER(IO80211SkywalkInterface *, apple80211_power_data *) = 0;
  virtual IOReturn getCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *) = 0;
  virtual IOReturn setCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *) = 0;
  virtual IOReturn setGET_DEBUG_INFO(IO80211SkywalkInterface *, apple80211_debug_command *) = 0;

  // Slots 422–451. Keep the Apple method names here. On arm64e, an assembly
  // name alias resolves the right address but changes the slot discriminator.
private:
  virtual IOReturn getPLATFORM_CONFIG(IO80211SkywalkInterface *, apple80211_platform_config *);
public:
  virtual SInt32 enableVirtualInterface(IO80211VirtualInterface *);
  virtual SInt32 disableVirtualInterface(IO80211VirtualInterface *);
  virtual bool requiresExplicitMBufRelease();
  virtual bool flowIdSupported();
  virtual IO80211FlowQueueLegacy *requestFlowQueue(const FlowIdMetadata *);
  virtual void releaseFlowQueue(IO80211FlowQueue *);
  virtual bool getLogPipes(CCPipe **, CCPipe **, CCPipe **);
  virtual CCLogStream *getLogger() const = 0;
  virtual void enableFeatureForLoggingFlags(unsigned long long);
  virtual IOReturn requestQueueSizeAndTimeout(unsigned short *, unsigned short *);
  virtual IOReturn enablePacketTimestamping();
  virtual IOReturn disablePacketTimestamping();
  virtual UInt getPacketTSCounter();
  virtual void *getDriverTextLog();
  virtual UInt32 selfDiagnosticsReport(int, const char *, unsigned int);
  virtual CommonFaultReporter *getFaultReporterFromDriver() = 0;
private:
  virtual IO80211RecursiveLock *allocIO80211RecursiveLock();
  virtual UInt32 getDataQueueDepth(OSObject *);
  virtual bool wasDynSARInFailSafeMode();
  virtual void updateAdvisoryScoresIfNeed();
  virtual UInt64 getAVCAdvisoryInfo(IO80211InterfaceAVCAdvisory *);
  virtual UInt32 getActionFramePoolCapacity();
  virtual IO80211PostOffice *getPostOffice();
  virtual bool CreatePostOffice();
public:
  virtual bool attachInterface(OSObject *, IOService *);
  virtual void detachInterface(OSObject *, bool);
  virtual IO80211VirtualInterface *createVirtualInterface(ether_addr *, unsigned int);
  virtual bool attachVirtualInterface(IO80211VirtualInterface **, ether_addr *, unsigned int, bool);
  virtual bool detachVirtualInterface(IO80211VirtualInterface *, bool);

private:
  virtual void _RESERVEDIO80211Controller0();
  virtual void _RESERVEDIO80211Controller1();
  virtual void _RESERVEDIO80211Controller2();
  virtual void _RESERVEDIO80211Controller3();
  virtual void _RESERVEDIO80211Controller4();
  virtual void _RESERVEDIO80211Controller5();
  virtual void _RESERVEDIO80211Controller6();
  virtual void _RESERVEDIO80211Controller7();
  virtual void _RESERVEDIO80211Controller8();
  virtual void _RESERVEDIO80211Controller9();
  virtual void _RESERVEDIO80211Controller10();
  virtual void _RESERVEDIO80211Controller11();
  virtual void _RESERVEDIO80211Controller12();
  virtual void _RESERVEDIO80211Controller13();
  virtual void _RESERVEDIO80211Controller14();
  virtual void _RESERVEDIO80211Controller15();
  virtual IOReturn setMulticastList(const ether_addr *, unsigned int);
  virtual void getTotalRxUnicastFrames(apple80211_tracker_stats &);
  virtual bool reportsPerInterfacePeerCacheLimits();
  unsigned char appleControllerStorage[296 - sizeof(IOEthernetController)];
};
static_assert(sizeof(IO80211Controller) == 296, "wrong 26C5035r controller layout");
