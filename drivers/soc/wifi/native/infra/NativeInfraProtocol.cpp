// SPDX-License-Identifier: BSD-2-Clause-Patent
#define ERHAI_OBSERVE_REGULATORY 1
#define ERHAI_NATIVE_STA 1
#define ERHAI_OBSERVE_REQUESTS 1
#define ERHAI_STA_VERSION_INFO 1
#define ERHAI_STA_ANSWERS 1
#define ERHAI_STA_STOCK_DEFAULTS 1
#define ERHAI_STA_WIFI_SUBFAMILY 1
#define ERHAI_STA_CHANNELS 1
#define ERHAI_STA_TALLY_SLOTS 32
#define ERHAI_STA_TALLY_TEXT 512
#define ERHAI_STA_LINK 1
#define ERHAI_STA_SCAN 1
#define ERHAI_STA_SCAN_DONE_CAP 1
#define ERHAI_STA_SCAN_CHANSPEC 1
#define ERHAI_STA_DRIVER_AVAILABLE 1
#define ERHAI_STA_WCL_ASSOC_PROBE 1
#define ERHAI_STA_AWDL_CAP_PROBE 1
#define ERHAI_STA_AWDL_CREATE 1
#define ERHAI_STA_AWDL_CONTROL 1
#define ERHAI_STA_AWDL_DUALBAND 1
#define ERHAI_STA_AWDL_CLAIM 1
#define ERHAI_STA_AWDL_RADIO 1
#define ERHAI_STA_WCL_JOIN 1
#define ERHAI_SKYWALK_PORT 1
#include "NativeInfraProtocolBase.h"
#include "../PianoWifiStaRequests.h"
#include "../adoption/StaChannels.h"
#include "../adoption/StaLink.h"
#include "../adoption/NativeScan.inc"
#include "../adoption/NativeDriverAvailable.inc"
#include "../adoption/StaAssocProbe.h"
#include "../adoption/StaWclJoin.h"
#include "../adoption/StaAwdlProbe.h"
#include "../adoption/StaAwdlCaps.h"
#include "../AppleController26C5035r.h"
#include <net/ethernet.h>

#if defined(ERHAI_SKYWALK_PORT)
#include "SkywalkQueues26C5035r.h"
#include "PianoWifiNet.h"
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <sys/errno.h>
#if defined(ERHAI_NATIVE_STA)
#include "../adoption/StaNetMode.h"
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/network/IONetworkController.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSSymbol.h>
#include <net/kpi_interface.h>
#endif
#if defined(ERHAI_OBSERVE_REQUESTS)
#include "../adoption/StaRequestObservation.h"
#endif

namespace {
struct alignas(8) Registration { uint8_t bytes[0x130]; };
extern "C" bool appleInitEthernetRegistration(IOSkywalkEthernetInterface *, Registration *, uint32_t, unsigned long)
  __asm__("__ZN26IOSkywalkEthernetInterface20initRegistrationInfoEPNS_16RegistrationInfoEjm");
extern "C" IOReturn appleRegisterEthernet(IOSkywalkEthernetInterface *, const Registration *, IOSkywalkPacketQueue **,
                                          uint32_t, IOSkywalkPacketBufferPool *, IOSkywalkPacketBufferPool *, uint32_t)
  __asm__("__ZN26IOSkywalkEthernetInterface25registerEthernetInterfaceEPKNS_16RegistrationInfoEPP20IOSkywalkPacketQueuejP25IOSkywalkPacketBufferPoolS7_j");
extern "C" IOReturn appleDeregisterEthernet(IOSkywalkEthernetInterface *, uint32_t)
  __asm__("__ZN26IOSkywalkEthernetInterface27deregisterEthernetInterfaceEj");
extern "C" IOReturn appleDeferBSD(IOSkywalkNetworkInterface *, bool)
  __asm__("__ZN25IOSkywalkNetworkInterface14deferBSDAttachEb");
extern "C" void *appleBSDInterface(const IOSkywalkNetworkInterface *)
  __asm__("__ZNK25IOSkywalkNetworkInterface15getBSDInterfaceEv");
}
#endif

class ErhaiAppleInfraInterface : public IO80211InfraProtocol {
  OSDeclareDefaultStructors(ErhaiAppleInfraInterface)

#if defined(ERHAI_SKYWALK_PORT)
  IO80211Controller *nativeController_ = nullptr;
  ErhaiSkywalkQueues queues_;
  IOEthernetAddress station_{};
  bool nativeAttached_ = false, primary_ = false, registered_ = false, started_ = false;
  static int sendToStation(void *, const uint8_t *, uint32_t);
#if defined(ERHAI_NATIVE_STA)
  bool adoptStation_ = false, lowerAttached_ = false, lowerOwnsTx_ = false, retiringStation_ = false;
  bool bsdAttached_ = false, wifiLinkUp_ = false;
  IOWorkLoop *bsdLoop_ = nullptr;
  IOTimerEventSource *bsdTimer_ = nullptr;
  uint32_t bsdChecks_ = 0;
  IOReturn adoptStation(IOWorkLoop *);
  void detachStation();
  static void readStationFrame(void *, const uint8_t *, uint32_t);
  static void readStationLink(void *, int, const uint8_t *);
  static void applyStationLink(void *, bool);
  static void observeBsdAttachment(OSObject *, IOTimerEventSource *);
#endif
#if defined(ERHAI_STA_DRIVER_AVAILABLE)
  erhai_sta_driver_available::State driverAvail_{};
#endif
#if defined(ERHAI_STA_WCL_ASSOC_PROBE)
  erhai_sta_assoc_probe::State assocProbe_{};
#endif
#if defined(ERHAI_STA_WCL_JOIN)
  erhai_sta_wcl_join::State wclJoin_{};
  bool joinAttached_ = false;
  bool staQueuesEnabled_ = false;
  void syncStaQueues();
  static IOReturn deliverWclJoinEvent(OSObject *, void *, void *, void *, void *);
  static void onRadioJoinEvent(void *, uint32_t, uint32_t, uint32_t, const uint8_t[6]);
  IOReturn handleWclAssociate(const apple80211AssocCandidates *);
  IOReturn handleWclBssInfo(apple80211_beacon_msg *);
  IOReturn handleWclTrafficCounters(apple80211_wcl_traffic_counters *);
  IOReturn handleWclLinkUpDone();
  IOReturn handleWclLeaveNetwork();
  IOReturn handleWclJoinAbort();
  IOReturn handleCipherKey(apple80211_key *);
  IOReturn handleBssBlacklist();
  IOReturn handleWclExtendedBssInfo(apple80211_extended_bss_info *);
  IOReturn handleBeaconInfo(apple80211_beacon_info_t *);
  IOReturn handleLqmStatistics(apple80211_lqm_statistics *);
  void maybePostWclLqmHeartbeat();
  IOReturn handleWclAuxSet();
#endif
#if defined(ERHAI_STA_AWDL_CAP_PROBE)
  erhai_sta_awdl_probe::State awdlProbe_{};
#endif
#if defined(ERHAI_STA_AWDL_CREATE)
  IOService *awdlPort_ = nullptr;
  IOTimerEventSource *awdlCreateTimer_ = nullptr;
  ether_addr awdlPendingMac_{};
  static void onAwdlCreateTimer(OSObject *, IOTimerEventSource *);
  IOReturn handleAwdlCreate(const apple80211_virt_if_create_data *);
#endif
#endif

public:
  IOReturn setMacAddress(mloAddrArray &) override;
#include "NativeInfraProtocolMethods.inc"
  IOReturn bindProbe(IO80211Controller *controller, const IOEthernetAddress &station, uint32_t &milestones);
#if defined(ERHAI_SKYWALK_PORT)
  IOReturn activate(IO80211Controller *, IOWorkLoop *, const IOEthernetAddress &, IOService *report);
  IOReturn retire();
#if defined(ERHAI_STA_DRIVER_AVAILABLE) && defined(ERHAI_STA_WCL_JOIN)
  void postPowerChanged();
#endif
  bool serializeProperties(OSSerialize *) const override;
#endif
};

OSDefineMetaClassAndStructors(ErhaiAppleInfraInterface, IO80211InfraProtocol)

IOReturn ErhaiAppleInfraInterface::setMacAddress(mloAddrArray &)
{
#if defined(ERHAI_STA_WCL_ASSOC_PROBE)
  return erhai_sta_assoc_probe::recordMacRequest(assocProbe_);
#else
  // This unattached probe cannot change the active Qualcomm station address.
  return kIOReturnUnsupported;
#endif
}

namespace {
extern "C" OSString *appleSetInfraRole(IO80211SkywalkInterface *, unsigned int)
  __asm__("__ZN23IO80211SkywalkInterface16setInterfaceRoleEj");
extern "C" int appleGetInfraRole(IO80211SkywalkInterface *)
  __asm__("__ZN23IO80211SkywalkInterface16getInterfaceRoleEv");
extern "C" void *appleSetInfraId(IO80211SkywalkInterface *, unsigned int)
  __asm__("__ZN23IO80211SkywalkInterface14setInterfaceIdEj");
extern "C" unsigned int appleGetInfraId(IO80211SkywalkInterface *)
  __asm__("__ZN23IO80211SkywalkInterface14getInterfaceIdEv");

constexpr uint32_t kAllocated = 1u << 0, kInitialized = 1u << 1, kAddress = 1u << 2, kRole = 1u << 3,
                   kAttached = 1u << 4, kPrimary = 1u << 5, kPrimaryCleared = 1u << 6, kDetached = 1u << 7;
}

IOReturn ErhaiAppleInfraInterface::bindProbe(IO80211Controller *controller, const IOEthernetAddress &station, uint32_t &milestones)
{
  if (!metaCast("IO80211InfraInterface") || !init()) return kIOReturnNotReady;
  milestones |= kInitialized;
  ether_addr actual{};
  static_assert(sizeof actual == sizeof station.bytes);
  memcpy(&actual, station.bytes, sizeof actual);
  // The stock init stores the address for its agent. Reading it back through
  // getHardwareAddress only becomes meaningful after the stock start method.
  if (!IO80211SkywalkInterface::init(controller, &actual)) return kIOReturnNotReady;
  milestones |= kAddress;
  appleSetInfraRole(this, 1);
  appleSetInfraId(this, 1);
  if (appleGetInfraRole(this) != 1 || appleGetInfraId(this) != 1) return kIOReturnNotReady;
  milestones |= kRole;
  if (!attach(controller)) return kIOReturnNotAttached;
  const bool hasProvider = getProvider() == controller;
  if (hasProvider) milestones |= kAttached;
  const bool installed = hasProvider && controller->attachInterface(this, controller);
  if (controller->getPrimarySkywalkInterface() == this) {
    if (installed) milestones |= kPrimary;
    controller->detachInterface(this, false);
  }
  if (!controller->getPrimarySkywalkInterface()) milestones |= kPrimaryCleared;
  detach(controller);
  if (!getProvider()) milestones |= kDetached;
  return milestones == (kAllocated | kInitialized | kAddress | kRole | kAttached | kPrimary | kPrimaryCleared | kDetached)
    ? kIOReturnSuccess : kIOReturnIOError;
}

extern "C" IOReturn erhai_apple_wifi_infra_init_probe(IOService *controller)
{
  if (!controller || !controller->metaCast("ErhaiAppleWifiController")) return kIOReturnBadArgument;
  auto *infra = new ErhaiAppleInfraInterface;
  if (!infra) return kIOReturnNoMemory;
  const bool initialized = infra->metaCast("IO80211InfraInterface") && infra->init();
  infra->release();
  return initialized ? kIOReturnSuccess : kIOReturnNotReady;
}

extern "C" IOReturn erhai_apple_wifi_infra_bind_probe(IOService *owner, const IOEthernetAddress *station, uint32_t *milestones)
{
  if (!owner || !owner->metaCast("ErhaiAppleWifiController") || !station || !milestones)
    return kIOReturnBadArgument;
  *milestones = 0;
  auto *controller = static_cast<IO80211Controller *>(owner);
  if (controller->getPrimarySkywalkInterface()) return kIOReturnBusy;
  auto *infra = new ErhaiAppleInfraInterface;
  if (!infra) return kIOReturnNoMemory;
  *milestones = kAllocated;
  const IOReturn result = infra->bindProbe(controller, *station, *milestones);
  infra->release();
  return result;
}

#if defined(ERHAI_SKYWALK_PORT)
#if defined(ERHAI_NATIVE_STA)
#include "../adoption/NativeStaOwner.inc"
#endif

int ErhaiAppleInfraInterface::sendToStation(void *context, const uint8_t *frame, uint32_t length)
{
  auto *port = static_cast<ErhaiAppleInfraInterface *>(context);
#if defined(ERHAI_NATIVE_STA)
  if (port->adoptStation_ && (!__atomic_load_n(&port->lowerOwnsTx_, __ATOMIC_ACQUIRE) ||
                            __atomic_load_n(&port->retiringStation_, __ATOMIC_ACQUIRE))) return ENETDOWN;
#endif
  if (length < 14 || memcmp(frame + 6, port->station_.bytes, sizeof port->station_.bytes)) return EINVAL;
#if defined(ERHAI_STA_WCL_JOIN)
  if (port->adoptStation_ && !port->wifiLinkUp_) return 0;
  const int rc = piano_wifi_net_send(frame, length);
  return rc == ENETDOWN ? 0 : rc;
#else
  return piano_wifi_net_send(frame, length);
#endif
}

IOReturn ErhaiAppleInfraInterface::activate(IO80211Controller *controller, IOWorkLoop *loop,
                                           const IOEthernetAddress &station, IOService *report)
{
  nativeController_ = controller;
  station_ = station;
  report->setProperty("PianoAppleInfraSkywalkStage", "initializing-infra");
  if (!init()) return kIOReturnNotReady;
  setName("ErhaiAppleInfraInterface");
  ether_addr mac{};
  static_assert(sizeof mac == sizeof station.bytes);
  memcpy(&mac, station.bytes, sizeof mac);
  if (!IO80211SkywalkInterface::init(controller, &mac)) return kIOReturnNotReady;
  appleSetInfraRole(this, 1);
  appleSetInfraId(this, 1);
  if (appleGetInfraRole(this) != 1 || appleGetInfraId(this) != 1 || controller->getPrimarySkywalkInterface())
    return kIOReturnBusy;
  nativeAttached_ = attach(controller);
  if (!nativeAttached_) return kIOReturnNotAttached;
  const bool attachedToController = controller->attachInterface(this, controller);
  primary_ = controller->getPrimarySkywalkInterface() == this;
  if (!attachedToController || !primary_) return kIOReturnNotAttached;

  // The existing WCN STA keeps its normal en0. The native interface will
  // have real Skywalk queues, with its BSD ifnet attachment deferred.
  const IOReturn deferred = appleDeferBSD(this, true);
  if (deferred != kIOReturnSuccess) return deferred;
  Registration registration{};
  if (!appleInitEthernetRegistration(this, &registration, 1, sizeof registration)) return kIOReturnBadArgument;
#if defined(ERHAI_STA_WIFI_SUBFAMILY)
  {
    // RegistrationInfo +0x8 family, +0xc subfamily (stock initRegistrationInfo, 26C5035r). A kext driver owns the
    // subfamily: stock leaves IFNET_SUBFAMILY_ANY, the DriverKit AppleBCMWLAN reports WIFI. XNU's if_functional_type
    // turns ETHERNET + WIFI into IFRTYPE_FUNCTIONAL_WIFI_INFRA, which Apple80211 needs to list the interface.
    uint32_t family = 0, subfamily = 0;
    __builtin_memcpy(&family, registration.bytes + 0x8, sizeof family);
    __builtin_memcpy(&subfamily, registration.bytes + 0xc, sizeof subfamily);
    if (family != 2 /* IFNET_FAMILY_ETHERNET */ || subfamily != 0 /* IFNET_SUBFAMILY_ANY */) return kIOReturnBadArgument;
    subfamily = 3;  // IFNET_SUBFAMILY_WIFI
    __builtin_memcpy(registration.bytes + 0xc, &subfamily, sizeof subfamily);
    report->setProperty("PianoAppleInfraRegistrationSubfamily", "wifi");
  }
#endif
  report->setProperty("PianoAppleInfraSkywalkStage", "opening-native-queues");
#if defined(ERHAI_NATIVE_STA)
  adoptStation_ = pianoAppleOwnsStation();
  const IOReturn queueStatus = queues_.open(this, loop, sendToStation, this, adoptStation_ ? applyStationLink : nullptr);
#else
  const IOReturn queueStatus = queues_.open(this, loop, sendToStation, this);
#endif
  if (queueStatus != kIOReturnSuccess) return queueStatus;
  IOSkywalkPacketQueue *queues[ErhaiSkywalkQueues::kQueues]{};
  queues_.registrationQueues(queues);
  report->setProperty("PianoAppleInfraSkywalkStage", "registering-native-ethernet");
  const IOReturn registrationStatus = appleRegisterEthernet(this, &registration, queues, ErhaiSkywalkQueues::kQueues,
                                                            queues_.txPool(), queues_.rxPool(), 0);
  if (registrationStatus != kIOReturnSuccess) return registrationStatus;
  registered_ = true;
  if (appleBSDInterface(this)) return kIOReturnBusy;
  report->setProperty("PianoAppleInfraSkywalkStage", "starting-stock-infra");
  started_ = IO80211InfraInterface::start(controller);
  if (!started_) return kIOReturnNotReady;
  report->setProperty("PianoAppleInfraSkywalkStage", "reading-started-interface-address");
  ether_addr startedAddress{};
  const IOReturn addressResult = getHardwareAddress(&startedAddress);
  report->setProperty("PianoAppleInfraAddressReadbackResult", uint32_t(addressResult), 32);
  if (addressResult != kIOReturnSuccess) return addressResult;
  const bool addressMatches = memcmp(&mac, &startedAddress, sizeof mac) == 0;
  report->setProperty("PianoAppleInfraAddressMatchesStation", addressMatches);
  if (!addressMatches) return kIOReturnIOError;
  if (appleBSDInterface(this)) return kIOReturnBusy;
  const char *stage = "registered-with-bsd-deferred";
#if defined(ERHAI_NATIVE_STA)
  if (adoptStation_) {
    report->setProperty("PianoAppleInfraSkywalkStage", "requesting-stock-bsd-attachment");
    const IOReturn adoption = adoptStation(loop);
    if (adoption != kIOReturnSuccess) return adoption;
    setProperty("PianoAppleInfraUnitBeforePublish", getProperty("IOInterfaceUnit") != nullptr);
    stage = "stock-bsd-attachment-requested";
  }
#endif
  report->setProperty("PianoAppleInfraSkywalkStage", stage);
  registerService();
#if defined(ERHAI_NATIVE_STA)
  if (adoptStation_) setProperty("PianoAppleInfraUnitAfterPublish", getProperty("IOInterfaceUnit") != nullptr);
#endif
  return kIOReturnSuccess;
}

IOReturn ErhaiAppleInfraInterface::retire()
{
#if defined(ERHAI_NATIVE_STA)
  detachStation();
#endif
  const IOReturn drained = queues_.quiesce();
  if (drained != kIOReturnSuccess) return drained;
  if (started_) {
    IO80211InfraInterface::stop(nativeController_);
    started_ = false;
    // Stock IO80211InfraInterface::stop reaches the IOSkywalkNetworkInterface
    // stop method, which deregisters its own network provider.
    registered_ = false;
  }
  if (registered_) {
    const IOReturn result = appleDeregisterEthernet(this, 0);
    if (result != kIOReturnSuccess) return result;
    registered_ = false;
  }
  const IOReturn queueStatus = queues_.close();
  if (queueStatus != kIOReturnSuccess) return queueStatus;
  if (primary_) nativeController_->detachInterface(this, false);
  if (nativeAttached_) detach(nativeController_);
  primary_ = nativeAttached_ = false;
  return kIOReturnSuccess;
}

#if defined(ERHAI_OBSERVE_REGULATORY)
extern "C" int piano_wifi_regulatory_country_snapshot(char *country, uint32_t *validPhyMask);
#endif

bool ErhaiAppleInfraInterface::serializeProperties(OSSerialize *serializer) const
{
  auto properties = dictionaryWithProperties();
  if (!properties) return false;
  const auto stats = queues_.statistics();
#if defined(ERHAI_OBSERVE_REGULATORY)
  char commonCountry[3] = {};
  uint32_t validPhys = 0;
  const bool commonCountryKnown = !piano_wifi_regulatory_country_snapshot(commonCountry, &validPhys);
#endif
#if defined(ERHAI_OBSERVE_REQUESTS)
  using erhai_sta_request_observation::sample;
  const auto &observed = erhai_sta_request_observation::counters;
#endif
  const struct { const char *name; uint32_t count; } counters[] = {
#if defined(ERHAI_OBSERVE_REGULATORY)
    {"PianoWifiRegulatoryValidPhyMask", validPhys},
    {"PianoWifiRegulatoryCommonCountryKnown", commonCountryKnown ? 1u : 0u},
#endif
    {"PianoAppleInfraRxDelivered", stats.rxDelivered}, {"PianoAppleInfraRxDropped", stats.rxDropped},
    {"PianoAppleInfraTxAccepted", stats.txAccepted}, {"PianoAppleInfraTxCompleted", stats.txCompleted},
    {"PianoAppleInfraTxDropped", stats.txDropped},
#if defined(ERHAI_OBSERVE_REQUESTS)
    {"PianoAppleWifiRequestStarts", sample(observed.starts)},
    {"PianoAppleWifiRequestGateEntered", sample(observed.gateEntered)},
    {"PianoAppleWifiRequestGateRejected", sample(observed.gateRejected)},
    {"PianoAppleWifiRequestGateAllowedPower", sample(observed.gateAllowedPower)},
    {"PianoAppleWifiRequestGateAllowedOpMode", sample(observed.gateAllowedOpMode)},
    {"PianoAppleWifiRequestRejectedCapabilities", sample(observed.rejectedCapabilities)},
    {"PianoAppleWifiRequestRejectedState", sample(observed.rejectedState)},
    {"PianoAppleWifiRequestRejectedOpMode", sample(observed.rejectedOpMode)},
    {"PianoAppleWifiRequestRejectedDriverVersion", sample(observed.rejectedDriverVersion)},
    {"PianoAppleWifiRequestRejectedHardwareVersion", sample(observed.rejectedHardwareVersion)},
    {"PianoAppleWifiRequestRejectedCountry", sample(observed.rejectedCountry)},
    {"PianoAppleWifiRequestRejectedVirtualCreate", sample(observed.rejectedVirtualCreate)},
    {"PianoAppleWifiRequestStartupPowerEntered", sample(observed.startupPower.entered)},
    {"PianoAppleWifiRequestStartupPowerSucceeded", sample(observed.startupPower.succeeded)},
    {"PianoAppleWifiRequestStartupPowerNotReady", sample(observed.startupPower.notReady)},
    {"PianoAppleWifiRequestPowerEntered", sample(observed.power.entered)},
    {"PianoAppleWifiRequestPowerSucceeded", sample(observed.power.succeeded)},
    {"PianoAppleWifiRequestPowerNotReady", sample(observed.power.notReady)},
    {"PianoAppleWifiRequestOpModeEntered", sample(observed.opMode.entered)},
    {"PianoAppleWifiRequestOpModeSucceeded", sample(observed.opMode.succeeded)},
    {"PianoAppleWifiRequestOpModeNotReady", sample(observed.opMode.notReady)},
#if defined(ERHAI_STA_ANSWERS)
    {"PianoAppleWifiRequestCapabilitiesEntered", sample(observed.capabilities.entered)},
    {"PianoAppleWifiRequestCapabilitiesSucceeded", sample(observed.capabilities.succeeded)},
    {"PianoAppleWifiRequestCapabilitiesNotReady", sample(observed.capabilities.notReady)},
    {"PianoAppleWifiRequestCountryEntered", sample(observed.country.entered)},
    {"PianoAppleWifiRequestCountrySucceeded", sample(observed.country.succeeded)},
    {"PianoAppleWifiRequestCountryNotReady", sample(observed.country.notReady)},
#endif
#if defined(ERHAI_STA_VERSION_INFO)
    {"PianoAppleWifiRequestDriverVersionEntered", sample(observed.driverVersion.entered)},
    {"PianoAppleWifiRequestDriverVersionSucceeded", sample(observed.driverVersion.succeeded)},
    {"PianoAppleWifiRequestHardwareVersionEntered", sample(observed.hardwareVersion.entered)},
    {"PianoAppleWifiRequestHardwareVersionSucceeded", sample(observed.hardwareVersion.succeeded)},
#endif
#endif
  };
  bool valid = true;
  for (const auto &counter : counters) {
    auto number = OSNumber::withNumber(counter.count, 32);
    valid = number && properties->setObject(counter.name, number) && valid;
#if !defined(IOKIT_ENABLE_SHARED_PTR)
    if (number) number->release();
#endif
  }
#if defined(ERHAI_STA_ANSWERS)
#ifndef ERHAI_STA_TALLY_TEXT
#define ERHAI_STA_TALLY_TEXT 160
#endif
  {
    // Rejected Apple80211 command numbers and counts only, e.g. "12:2,51:1".
    char tally[ERHAI_STA_TALLY_TEXT];
    erhai_sta_answers::formatTally(observed.rejectedTally, tally, sizeof tally);
    auto text = OSString::withCString(tally);
    valid = text && properties->setObject("PianoAppleWifiRequestRejectedCommands", text) && valid;
#if !defined(IOKIT_ENABLE_SHARED_PTR)
    if (text) text->release();
#endif
  }
#endif
#if defined(ERHAI_STA_STOCK_DEFAULTS)
  {
    // Allowed Apple80211 command numbers and counts, same format.
    char tally[ERHAI_STA_TALLY_TEXT];
    erhai_sta_answers::formatTally(observed.allowedTally, tally, sizeof tally);
    auto text = OSString::withCString(tally);
    valid = text && properties->setObject("PianoAppleWifiRequestAllowedCommands", text) && valid;
#if !defined(IOKIT_ENABLE_SHARED_PTR)
    if (text) text->release();
#endif
  }
#endif
#if defined(ERHAI_STA_DRIVER_AVAILABLE)
  {
    char status[224];
    erhai_sta_driver_available::formatStatus(driverAvail_, status, sizeof status);
    auto text = OSString::withCString(status);
    valid = text && properties->setObject("PianoAppleWifiDriverAvail", text) && valid;
#if !defined(IOKIT_ENABLE_SHARED_PTR)
    if (text) text->release();
#endif
  }
#endif
#if defined(ERHAI_STA_WCL_ASSOC_PROBE)
  {
    char status[256];
    erhai_sta_assoc_probe::formatStatusWith(assocProbe_, [&](auto... args) { snprintf(status, sizeof status, args...); });
    auto text = OSString::withCString(status);
    valid = text && properties->setObject("PianoAppleWifiAssocProbe", text) && valid;
#if !defined(IOKIT_ENABLE_SHARED_PTR)
    if (text) text->release();
#endif
  }
#endif
#if defined(ERHAI_STA_WCL_JOIN)
  {
    char status[256];
    erhai_sta_wcl_join::formatStatusWith(wclJoin_, [&](auto... args) { snprintf(status, sizeof status, args...); });
    auto text = OSString::withCString(status);
    valid = text && properties->setObject("PianoAppleWifiJoin", text) && valid;
#if !defined(IOKIT_ENABLE_SHARED_PTR)
    if (text) text->release();
#endif
  }
#endif
#if defined(ERHAI_STA_AWDL_CAP_PROBE)
  {
#if defined(ERHAI_STA_AWDL_CREATE)
    char status[320];
#else
    char status[192];
#endif
    erhai_sta_awdl_probe::formatStatusWith(awdlProbe_, [&](auto... args) { snprintf(status, sizeof status, args...); });
    auto text = OSString::withCString(status);
    valid = text && properties->setObject("PianoAppleWifiAwdlProbe", text) && valid;
#if !defined(IOKIT_ENABLE_SHARED_PTR)
    if (text) text->release();
#endif
  }
#endif
  valid = valid && properties->serialize(serializer);
#if !defined(IOKIT_ENABLE_SHARED_PTR)
  properties->release();
#endif
  return valid;
}

extern "C" IOReturn erhai_apple_wifi_infra_register(IOService *owner, IOWorkLoop *loop, const IOEthernetAddress *station,
                                                    IOService *radio, IOService **result)
{
  if (!owner || !owner->metaCast("ErhaiAppleWifiController") || !loop || !station || !radio || !result)
    return kIOReturnBadArgument;
  *result = nullptr;
  auto *infra = new ErhaiAppleInfraInterface;
  if (!infra) return kIOReturnNoMemory;
  const IOReturn status = infra->activate(static_cast<IO80211Controller *>(owner), loop, *station, radio);
  if (status == kIOReturnSuccess) {
    *result = infra;
  } else {
    const IOReturn cleanup = infra->retire();
    if (cleanup == kIOReturnSuccess) infra->release();
    else radio->setProperty("PianoAppleInfraSkywalkCleanup", uint32_t(cleanup), 32);
  }
  return status;
}

extern "C" IOReturn erhai_apple_wifi_infra_unregister(IOService *service)
{
  auto *infra = OSDynamicCast(ErhaiAppleInfraInterface, service);
  if (!infra) return kIOReturnBadArgument;
  const IOReturn result = infra->retire();
  if (result == kIOReturnSuccess) infra->release();
  return result;
}

#if defined(ERHAI_STA_DRIVER_AVAILABLE) && defined(ERHAI_STA_WCL_JOIN)
void ErhaiAppleInfraInterface::postPowerChanged()
{
  if (__atomic_load_n(&retiringStation_, __ATOMIC_ACQUIRE) || isInactive()) return;
  IOWorkLoop *loop = bsdLoop_;
  if (!loop) loop = __atomic_load_n(&driverAvail_.workLoop, __ATOMIC_ACQUIRE);
  if (loop) erhai_sta_driver_available::schedulePowerChanged(this, loop, driverAvail_);
}

extern "C" void erhai_apple_wifi_infra_post_power_changed(IOService *service)
{
  auto *infra = OSDynamicCast(ErhaiAppleInfraInterface, service);
  if (infra) infra->postPowerChanged();
}
#endif
#endif
