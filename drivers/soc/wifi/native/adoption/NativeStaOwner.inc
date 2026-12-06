// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included with ERHAI_NATIVE_STA by the concrete stock Infra translation unit.
namespace {
extern "C" IOReturn appleReportLinkStatus(IOSkywalkNetworkInterface *, uint32_t, uint32_t)
  __asm__("__ZN25IOSkywalkNetworkInterface16reportLinkStatusEjj");
#if defined(ERHAI_STA_WCL_JOIN)
extern "C" IOReturn appleReportLinkQuality(IOSkywalkNetworkInterface *, uint32_t)
  __asm__("__ZN25IOSkywalkNetworkInterface17reportLinkQualityEj");
extern "C" bool appleStaInterfaceIsEnabled(IOSkywalkNetworkInterface *)
  __asm__("__ZN25IOSkywalkNetworkInterface9isEnabledEv");
#endif

constexpr uint32_t kBsdAttachPollMS = 100;
constexpr uint32_t kBsdAttachChecks = 100;
constexpr uint32_t kBsdRecheckMS = 500;
constexpr auto kBsdAdoptionProperty = "PianoAppleInfraBSDAdoption";

bool en0Present()
{
  ifnet_t interface = nullptr;
  const bool present = ifnet_find_by_name("en0", &interface) == 0 && interface;
  if (interface) ifnet_release(interface);
  return present;
}

IOReturn releaseBootEthernet()
{
  IOService *resources = IOService::getResourceService();
  if (!resources) return kIOReturnNotReady;
  OSIterator *children = resources->getChildIterator(gIOServicePlane);
  if (!children) return kIOReturnNotReady;
  IOReturn status = kIOReturnNotFound;
  while (OSObject *entry = children->getNextObject()) {
    auto *control = OSDynamicCast(IOService, entry);
    if (!control || !control->metaCast("PianoNullEthernet")) continue;
    const OSSymbol *method = OSSymbol::withCString("PianoNullEthernetStandDown");
    status = method ? control->callPlatformFunction(method, true, nullptr, nullptr, nullptr, nullptr)
                    : kIOReturnNoMemory;
    if (method) method->release();
    break;
  }
  children->release();
  if (status != kIOReturnSuccess) return status;
  for (uint32_t attempt = 0; attempt < 20 && en0Present(); ++attempt) IOSleep(50);
  return en0Present() ? kIOReturnBusy : kIOReturnSuccess;
}

void clearStationLinkReport(IOService *port)
{
  port->removeProperty("PianoAppleInfraStaLinkReport");
  port->removeProperty("PianoAppleInfraStaAuthorized");
}
}

#if defined(ERHAI_STA_AWDL_CREATE)
#include "NativeAwdlInterface.inc"
#endif
#if defined(ERHAI_STA_WCL_JOIN)
#include "NativeWclJoin.inc"
#endif

void ErhaiAppleInfraInterface::readStationFrame(void *context, const uint8_t *bytes, uint32_t length)
{
  auto *port = static_cast<ErhaiAppleInfraInterface *>(context);
  if (__atomic_load_n(&port->lowerOwnsTx_, __ATOMIC_ACQUIRE) &&
      !__atomic_load_n(&port->retiringStation_, __ATOMIC_ACQUIRE)) port->queues_.receive(bytes, length);
}

void ErhaiAppleInfraInterface::readStationLink(void *context, int up, const uint8_t *mac)
{
  auto *port = static_cast<ErhaiAppleInfraInterface *>(context);
  // The radio holds its callback lock. Only copy state and wake our loop.
  port->queues_.linkChanged(up && mac && !memcmp(mac, port->station_.bytes, sizeof port->station_.bytes));
}

#if defined(ERHAI_STA_WCL_JOIN)
void ErhaiAppleInfraInterface::syncStaQueues()
{
  if (!bsdAttached_ || __atomic_load_n(&retiringStation_, __ATOMIC_ACQUIRE)) return;
  const bool enabled = appleStaInterfaceIsEnabled(this);
  if (enabled && !staQueuesEnabled_) {
    IOSkywalkPacketQueue *qs[ErhaiSkywalkQueues::kQueues]{};
    queues_.registrationQueues(qs);
    // Enable RX & completion queues before TX submission queue.
    for (uint32_t i = ErhaiSkywalkQueues::kQueues; i-- > 0;) {
      if (qs[i]) reinterpret_cast<IOEventSource *>(qs[i])->enable();
    }
    staQueuesEnabled_ = true;
    setProperty("PianoAppleInfraStaQueuesEnabled", true);
  } else if (!enabled && staQueuesEnabled_) {
    IOSkywalkPacketQueue *qs[ErhaiSkywalkQueues::kQueues]{};
    queues_.registrationQueues(qs);
    for (uint32_t i = 0; i < ErhaiSkywalkQueues::kQueues; ++i) {
      if (qs[i]) reinterpret_cast<IOEventSource *>(qs[i])->disable();
    }
    staQueuesEnabled_ = false;
    setProperty("PianoAppleInfraStaQueuesEnabled", false);
  }
}
#endif

void ErhaiAppleInfraInterface::applyStationLink(void *context, bool up)
{
  auto *port = static_cast<ErhaiAppleInfraInterface *>(context);
  if (__atomic_load_n(&port->retiringStation_, __ATOMIC_ACQUIRE)) return;
  port->wifiLinkUp_ = up;
  if (!port->bsdAttached_) return;
#if defined(ERHAI_STA_WCL_JOIN)
  port->syncStaQueues();
#endif
  const uint32_t link = kIONetworkLinkValid | (up ? kIONetworkLinkActive : 0u);
  const IOReturn result = appleReportLinkStatus(port, link, 0);
#if defined(ERHAI_STA_WCL_JOIN)
  (void)appleReportLinkQuality(port, up ? 100u : uint32_t(-1));
  if (up && port->staQueuesEnabled_) {
    IOSkywalkPacketQueue *qs[ErhaiSkywalkQueues::kQueues]{};
    port->queues_.registrationQueues(qs);
    if (qs[0]) {
      reinterpret_cast<IOEventSource *>(qs[0])->disable();
      reinterpret_cast<IOEventSource *>(qs[0])->enable();
    }
  }
#endif
  port->setProperty("PianoAppleInfraStaLinkReport", uint32_t(result), 32);
  port->setProperty("PianoAppleInfraStaAuthorized", up);
}

void ErhaiAppleInfraInterface::observeBsdAttachment(OSObject *owner, IOTimerEventSource *timer)
{
  auto *port = static_cast<ErhaiAppleInfraInterface *>(owner);
  if (__atomic_load_n(&port->retiringStation_, __ATOMIC_ACQUIRE)) return;

  // The stock getter can expose an allocated ifnet before it enters the BSD
  // list. Compare it to a referenced global en0 without dereferencing the getter.
  ifnet_t registered = nullptr;
  const bool found = ifnet_find_by_name("en0", &registered) == 0 && registered;
  const auto stock = static_cast<ifnet_t>(appleBSDInterface(port));
  const bool matches = found && registered == stock;
  const char *missing = !stock ? "stock-client-timeout" :
                        !found ? "stock-en0-not-registered" : "stock-en0-object-mismatch";
  if (registered) ifnet_release(registered);
  if (__atomic_load_n(&port->retiringStation_, __ATOMIC_ACQUIRE)) return;

  if (matches && timer->setTimeoutMS(kBsdRecheckMS) == kIOReturnSuccess) {
    if (!port->bsdAttached_) {
      port->bsdAttached_ = true;
      port->setProperty(kBsdAdoptionProperty, "stock-en0-attached");
      __atomic_store_n(&port->lowerOwnsTx_, true, __ATOMIC_RELEASE);
      applyStationLink(port, port->wifiLinkUp_);
#if defined(ERHAI_STA_DRIVER_AVAILABLE)
      erhai_sta_driver_available::scheduleBootReady(port, port->bsdLoop_, port->driverAvail_);
#endif
    }
#if defined(ERHAI_STA_WCL_JOIN)
    port->syncStaQueues();
    port->maybePostWclLqmHeartbeat();
#endif
    return;
  }

  if (port->bsdAttached_) {
    // Fail closed for this attachment after loss, including a replacement en0.
    __atomic_store_n(&port->lowerOwnsTx_, false, __ATOMIC_RELEASE);
    port->bsdAttached_ = false;
    clearStationLinkReport(port);
    missing = "stock-en0-lost";
  } else if (!matches && ++port->bsdChecks_ < kBsdAttachChecks) {
    if (timer->setTimeoutMS(kBsdAttachPollMS) == kIOReturnSuccess) return;
    missing = "stock-en0-observer-failed";
  }
  port->setProperty(kBsdAdoptionProperty, matches ? "stock-en0-observer-failed" : missing);
}

IOReturn ErhaiAppleInfraInterface::adoptStation(IOWorkLoop *loop)
{
  bsdTimer_ = IOTimerEventSource::timerEventSource(this, observeBsdAttachment);
  if (!bsdTimer_) return kIOReturnNoMemory;
  const IOReturn timerAdded = loop->addEventSource(bsdTimer_);
  if (timerAdded != kIOReturnSuccess) return timerAdded;
  bsdLoop_ = loop;
  const piano_wifi_net_client client{PIANO_WIFI_NET_VERSION, this, readStationFrame, readStationLink};
  const int attached = piano_wifi_net_attach(&client);
  setProperty("PianoAppleInfraStaAttach", uint32_t(attached), 32);
  if (attached) return attached == EBUSY ? kIOReturnBusy : kIOReturnNotReady;
  lowerAttached_ = true;
#if defined(ERHAI_STA_WCL_JOIN)
  const piano_wifi_apple_join_client joinClient{PIANO_WIFI_APPLE_JOIN_VERSION, this, onRadioJoinEvent};
  if (piano_wifi_apple_join_attach(&joinClient) == 0) joinAttached_ = true;
#endif

  const IOReturn released = releaseBootEthernet();
  setProperty("PianoAppleInfraBootEthernetRelease", uint32_t(released), 32);
  if (released != kIOReturnSuccess) return released;
  if (!setProperty("IOBuiltin", true) || !setProperty("IOPrimaryInterface", true)) return kIOReturnNoMemory;
  // The stock clients publish the BSD unit as part of attaching the interface.
  setProperty("PianoAppleInfraUnitBeforeDefer", getProperty("IOInterfaceUnit") != nullptr);
  setProperty(kBsdAdoptionProperty, "waiting-for-stock-bsd-client");
  const IOReturn result = appleDeferBSD(this, false);
  setProperty("PianoAppleInfraUnitAfterDefer", getProperty("IOInterfaceUnit") != nullptr);
  if (result != kIOReturnSuccess) return result;
#if defined(ERHAI_STA_AWDL_CREATE)
  awdlCreateTimer_ = IOTimerEventSource::timerEventSource(this, onAwdlCreateTimer);
  if (awdlCreateTimer_) {
    if (loop->addEventSource(awdlCreateTimer_) != kIOReturnSuccess) {
      awdlCreateTimer_->release();
      awdlCreateTimer_ = nullptr;
    }
  }
#endif
  return bsdTimer_->setTimeoutMS(kBsdAttachPollMS);
}

void ErhaiAppleInfraInterface::detachStation()
{
  __atomic_store_n(&retiringStation_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&lowerOwnsTx_, false, __ATOMIC_RELEASE);
#if defined(ERHAI_STA_AWDL_CREATE)
  if (awdlCreateTimer_) {
    awdlCreateTimer_->cancelTimeout();
    if (bsdLoop_) bsdLoop_->removeEventSource(awdlCreateTimer_);
    awdlCreateTimer_->release();
    awdlCreateTimer_ = nullptr;
  }
  if (awdlPort_) {
    auto *awdl = static_cast<ErhaiAppleAwdlInterface *>(awdlPort_);
    awdl->retire();
    awdl->release();
    awdlPort_ = nullptr;
  }
#endif
#if defined(ERHAI_STA_WCL_JOIN)
  if (staQueuesEnabled_) {
    IOSkywalkPacketQueue *qs[ErhaiSkywalkQueues::kQueues]{};
    queues_.registrationQueues(qs);
    for (uint32_t i = 0; i < ErhaiSkywalkQueues::kQueues; ++i) {
      if (qs[i]) reinterpret_cast<IOEventSource *>(qs[i])->disable();
    }
    staQueuesEnabled_ = false;
  }
  if (joinAttached_) {
    piano_wifi_apple_join_detach(this);
    joinAttached_ = false;
  }
#endif
  if (lowerAttached_) {
    piano_wifi_net_detach(this);
    lowerAttached_ = false;
  }
  if (!bsdTimer_) return;
  bsdTimer_->cancelTimeout();
  if (bsdLoop_) {
    bsdLoop_->removeEventSource(bsdTimer_);
    bsdLoop_ = nullptr;
    // The previous action may have started before retirement. Removal waits
    // for the work loop, so it can no longer republish attachment or link state.
    __atomic_store_n(&lowerOwnsTx_, false, __ATOMIC_RELEASE);
    bsdAttached_ = false;
    clearStationLinkReport(this);
    setProperty(kBsdAdoptionProperty, "stock-en0-retired");
  }
  bsdTimer_->release();
  bsdTimer_ = nullptr;
}

#if defined(ERHAI_STA_AWDL_CREATE)
void ErhaiAppleInfraInterface::onAwdlCreateTimer(OSObject *owner, IOTimerEventSource *)
{
  auto *port = static_cast<ErhaiAppleInfraInterface *>(owner);
  if (!port || __atomic_load_n(&port->retiringStation_, __ATOMIC_ACQUIRE)) return;
  if (port->awdlPort_ || !port->nativeController_ || !port->bsdLoop_) return;
  auto *awdl = new ErhaiAppleAwdlInterface;
  if (!awdl) {
    erhai_sta_awdl_probe::noteCreateFailed(port->awdlProbe_, 0, kIOReturnNoMemory);
    return;
  }
  const IOReturn status = awdl->activate(port->nativeController_, port->bsdLoop_, port->awdlPendingMac_, &port->awdlProbe_);
  if (status == kIOReturnSuccess) {
    port->awdlPort_ = awdl;
  } else {
    awdl->retire();
    awdl->release();
  }
}

IOReturn ErhaiAppleInfraInterface::handleAwdlCreate(const apple80211_virt_if_create_data *request)
{
  uint8_t macBytes[6]{};
  bool shouldSchedule = false;
  const IOReturn rc = erhai_sta_awdl_probe::acceptCreateRequest(awdlProbe_, request, macBytes, shouldSchedule);
  if (rc != kIOReturnSuccess || !shouldSchedule) return rc;
  if (!bsdLoop_ || !awdlCreateTimer_ || __atomic_load_n(&retiringStation_, __ATOMIC_ACQUIRE)) {
    erhai_sta_awdl_probe::noteCreateFailed(awdlProbe_, 0, kIOReturnNotReady);
    return kIOReturnNotReady;
  }
  memcpy(awdlPendingMac_.octet, macBytes, sizeof awdlPendingMac_.octet);
  const IOReturn armed = awdlCreateTimer_->setTimeoutMS(10);
  if (armed != kIOReturnSuccess) {
    erhai_sta_awdl_probe::noteCreateFailed(awdlProbe_, 0, armed);
    return armed;
  }
  return kIOReturnSuccess;
}
#endif
