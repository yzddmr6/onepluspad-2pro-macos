// SPDX-License-Identifier: BSD-2-Clause-Patent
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
#include "AppleController26C5035r.h"
#include "PianoWifiStaRequests.h"
#if defined(ERHAI_STA_VERSION_INFO)
#include "adoption/StaVersion.h"
#endif
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#if defined(ERHAI_NATIVE_STA)
#include "adoption/StaNetMode.h"
#include <IOKit/network/IONetworkMedium.h>
#include <libkern/c++/OSDictionary.h>
#endif
#if defined(ERHAI_STA_WCL_JOIN)
#include "adoption/StaWclJoin.h"
extern "C" int piano_wifi_user_control(uint32_t operation);
#endif
#if defined(ERHAI_OBSERVE_REQUESTS)
#include "adoption/StaRequestObservation.h"

namespace erhai_sta_request_observation {
Counters counters{};
}
#endif

struct apple80211_power_data {
  uint32_t version;
  uint32_t num_radios;
  uint32_t power_state[4];
};

#if defined(ERHAI_INFRA_INIT_PROBE)
extern "C" IOReturn erhai_apple_wifi_infra_init_probe(IOService *);
extern "C" IOReturn erhai_apple_wifi_infra_bind_probe(IOService *, const IOEthernetAddress *, uint32_t *);
#endif
#if defined(ERHAI_SKYWALK_PORT)
extern "C" IOReturn erhai_apple_wifi_infra_register(IOService *, IOWorkLoop *, const IOEthernetAddress *, IOService *, IOService **);
extern "C" IOReturn erhai_apple_wifi_infra_unregister(IOService *);
#if defined(ERHAI_STA_WCL_JOIN)
extern "C" void erhai_apple_wifi_infra_post_power_changed(IOService *);
#endif
#endif

namespace {
// Layouts and imported entry points of the same corecapture build. Only the
// documented object lifetime is used after allocation, through OSObject.
struct PipeOptions {
  uint64_t type, logType, size, minimumNotify;
  uint32_t notifyThreshold;
  char filename[0x100], channel[0x100];
  uint32_t fileLimit, fileCount;
  uint64_t fileOptions, logPolicy;
  uint32_t reserved;
  char directory[0x100];
  uint8_t padding[12];
};
struct StreamOptions { uint64_t type, consoleLevel; uint8_t padding[0x348]; };
static_assert(sizeof(PipeOptions) == 0x350 && offsetof(PipeOptions, directory) == 0x244);
static_assert(sizeof(StreamOptions) == 0x358);

extern "C" IOWorkLoop *appleWorkQueue() __asm__("__ZN16IO80211WorkQueue9workQueueEv");
extern "C" IOService *applePipe(IOService *, const char *, const char *, const PipeOptions *)
  __asm__("__ZN6CCPipe21withOwnerNameCapacityEP9IOServicePKcS3_PK13CCPipeOptions");
extern "C" bool appleStartPipe(IOService *) __asm__("__ZN6CCPipe9startPipeEv");
extern "C" void appleStopPipe(IOService *) __asm__("__ZN6CCPipe8stopPipeEv");
extern "C" OSObject *appleStream(IOService *, const char *, const StreamOptions *)
  __asm__("__ZN8CCStream15withPipeAndNameEP6CCPipePKcPK15CCStreamOptions");
extern "C" OSObject *appleFaultStream(OSObject *, IOWorkLoop *)
  __asm__("__ZN15CCFaultReporter18withStreamWorkloopEP12CCDataStreamP10IOWorkLoop");
extern "C" OSObject *appleFaultReporter(OSObject *)
  __asm__("__ZN20IO80211FaultReporter15allocWithParamsEP15CCFaultReporter");
}

class ErhaiAppleWifiController : public IO80211Controller {
  OSDeclareDefaultStructors(ErhaiAppleWifiController)

  IOService *radio = nullptr;
  IOWorkLoop *workQueue = nullptr;
  IOService *pipes[3] = {};
  bool pipeStarted[3] = {};
  OSObject *logStream = nullptr;
  OSObject *faultData = nullptr;
  OSObject *captureFault = nullptr;
  OSObject *fault = nullptr;
  mutable bool baseTookLogger = false;
#if defined(ERHAI_SKYWALK_PORT)
  IOService *infraPort_ = nullptr;
#endif
#if defined(ERHAI_STA_WCL_JOIN)
  erhai_sta_wcl_join::PowerSwitch powerSwitch_{};
#endif

  bool startReporting();
  void stopReporting();
  bool startFailed(const char *stage);
#if defined(ERHAI_OBSERVE_REQUESTS)
  IOReturn readStationPower(apple80211_power_data *);
#endif
#if defined(ERHAI_NATIVE_STA)
  void publishStationMedia();
#endif

public:
  IOService *probe(IOService *, SInt32 *) override;
  bool start(IOService *) override;
  void stop(IOService *) override;
  void free() override;
  bool createWorkQueue() override;
  IO80211WorkQueue *getWorkQueue() const override;
  bool getLogPipes(CCPipe **, CCPipe **, CCPipe **) override;
  IOReturn getHardwareAddress(IOEthernetAddress *) override;
  bool isCommandProhibited(int) override;
  SInt32 handleCardSpecific(IO80211SkywalkInterface *, unsigned long, void *, bool) override;
  IOReturn getDRIVER_VERSION(IO80211SkywalkInterface *, apple80211_version_data *) override;
  IOReturn getHARDWARE_VERSION(IO80211SkywalkInterface *, apple80211_version_data *) override;
  IOReturn getCARD_CAPABILITIES(IO80211SkywalkInterface *, apple80211_capability_data *) override;
  IOReturn getPOWER(IO80211SkywalkInterface *, apple80211_power_data *) override;
  IOReturn setPOWER(IO80211SkywalkInterface *, apple80211_power_data *) override;
  IOReturn getCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *) override;
  IOReturn setCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *) override;
  IOReturn setGET_DEBUG_INFO(IO80211SkywalkInterface *, apple80211_debug_command *) override;
  CCLogStream *getLogger() const override;
  CommonFaultReporter *getFaultReporterFromDriver() override;
  IO80211VirtualInterface *createVirtualInterface(ether_addr *, unsigned int) override;
};

OSDefineMetaClassAndStructors(ErhaiAppleWifiController, IO80211Controller)

IOService *ErhaiAppleWifiController::probe(IOService *provider, SInt32 *score)
{
  int enabled = 0;
  if (!PE_parse_boot_argn("piano-apple-wifi-controller", &enabled, sizeof enabled) || enabled != 1)
    return nullptr;
  return IO80211Controller::probe(provider, score);
}

#if defined(ERHAI_NATIVE_STA)
void ErhaiAppleWifiController::publishStationMedia()
{
  OSDictionary *dictionary = OSDictionary::withCapacity(1);
  IONetworkMedium *automatic = IONetworkMedium::medium(kIOMediumIEEE80211Auto, 0);
  const bool published = dictionary && automatic && IONetworkMedium::addMedium(dictionary, automatic) &&
                         publishMediumDictionary(dictionary);
  const bool selected = published && setSelectedMedium(automatic);
  setProperty("PianoAppleWifiAutoMediumPublished", published);
  setProperty("PianoAppleWifiAutoMediumSelected", selected);
  OSSafeReleaseNULL(automatic);
  OSSafeReleaseNULL(dictionary);
}
#endif

bool ErhaiAppleWifiController::start(IOService *provider)
{
#if defined(ERHAI_OBSERVE_REQUESTS)
  using namespace erhai_sta_request_observation;
  bump(counters.starts);
#endif
  if (!provider || !provider->metaCast("PianoWifi")) return false;
  radio = provider;
#if defined(ERHAI_STA_WCL_JOIN)
  powerSwitch_.init();
#endif
  IOEthernetAddress address;
  if (getHardwareAddress(&address) != kIOReturnSuccess) return startFailed("missing-station-address");
  if (!createWorkQueue()) return startFailed("work-queue-unavailable");
  if (!startReporting()) return startFailed("corecapture-unavailable");
  radio->setProperty("PianoAppleWifiLifecycle", "entering-apple-start");
  IOLog("ErhaiAppleWifiController: entering stock controller start\n");
  if (!IO80211Controller::start(provider)) {
    // The stock start assigns its global logger only after the superclass has
    // started. Its matching stop clears that borrowed pointer.
    if (baseTookLogger) IO80211Controller::stop(provider);
    return startFailed("apple-start-returned-false");
  }
  if (!getWorkLoop() || !getWorkQueue() || !getIO80211CommandGate()) {
    IO80211Controller::stop(provider);
    return startFailed("apple-start-missing-resources");
  }
  setProperty("PianoAppleWifiLifecycle", "base-started");
  radio->setProperty("PianoAppleWifiLifecycle", "base-started");
  apple80211_power_data power{};
#if defined(ERHAI_OBSERVE_REQUESTS)
  const IOReturn startupPower = observeRead(counters.startupPower, [&] { return readStationPower(&power); });
  if (startupPower == kIOReturnSuccess) {
#else
  if (getPOWER(nullptr, &power) == kIOReturnSuccess) {
#endif
    setProperty("PianoAppleWifiPowerAtStart", power.power_state[0], 32);
    radio->setProperty("PianoAppleWifiPowerAtStart", power.power_state[0], 32);
  }
#if defined(ERHAI_INFRA_INIT_PROBE)
  int infraProbe = 0;
  if (PE_parse_boot_argn("piano-apple-wifi-infra-probe", &infraProbe, sizeof infraProbe) &&
      (infraProbe == 1 || infraProbe == 2)) {
    const bool bind = infraProbe == 2;
    radio->setProperty("PianoAppleInfraInitStage", bind ? "entering-stock-infra-bind" : "entering-stock-infra-init");
    uint32_t milestones = 0;
    const IOReturn result = bind ? erhai_apple_wifi_infra_bind_probe(this, &address, &milestones)
                                : erhai_apple_wifi_infra_init_probe(this);
    if (bind) radio->setProperty("PianoAppleInfraAttachMask", milestones, 32);
    radio->setProperty("PianoAppleInfraInitResult", uint32_t(result), 32);
    const char *pass = bind ? "bound-primary-then-detached" : "allocated-initialized-released";
    radio->setProperty("PianoAppleInfraInitStage", result == kIOReturnSuccess ? pass : "failed");
  }
#endif
#if defined(ERHAI_SKYWALK_PORT)
  int registerNativeInfra = 0;
  if (PE_parse_boot_argn("piano-apple-wifi-native-infra", &registerNativeInfra, sizeof registerNativeInfra) &&
      registerNativeInfra == 1) {
#if defined(ERHAI_NATIVE_STA)
    if (pianoAppleOwnsStation()) publishStationMedia();
#endif
    const IOReturn result = erhai_apple_wifi_infra_register(this, getWorkLoop(), &address, radio, &infraPort_);
    radio->setProperty("PianoAppleInfraSkywalkResult", uint32_t(result), 32);
    if (result == kIOReturnSuccess) registerService();
  }
#endif
  // Keep the lifecycle probe private to the registry pending a real primary
  // interface and a complete data plane.
  return true;
}

bool ErhaiAppleWifiController::startFailed(const char *stage)
{
  radio->setProperty("PianoAppleWifiLifecycle", stage);
  IOLog("ErhaiAppleWifiController: %s\n", stage);
  radio = nullptr;
  return false;
}

void ErhaiAppleWifiController::stop(IOService *provider)
{
#if defined(ERHAI_SKYWALK_PORT)
  if (infraPort_) {
    const IOReturn result = erhai_apple_wifi_infra_unregister(infraPort_);
    radio->setProperty("PianoAppleInfraSkywalkCleanup", uint32_t(result), 32);
    if (result == kIOReturnSuccess) infraPort_ = nullptr;
  }
#endif
  IO80211Controller::stop(provider);
  radio = nullptr;
}

void ErhaiAppleWifiController::free()
{
  stopReporting();
  if (auto *queue = workQueue) {
    workQueue = nullptr;
    queue->release();
  }
  IO80211Controller::free();
}

bool ErhaiAppleWifiController::createWorkQueue()
{
  if (workQueue) return true;
  IOWorkLoop *created = appleWorkQueue();
  if (!created) return false;
  if (!created->metaCast("IO80211WorkQueue")) {
    created->release();
    return false;
  }
  workQueue = created;
  return true;
}

IO80211WorkQueue *ErhaiAppleWifiController::getWorkQueue() const
{
  return reinterpret_cast<IO80211WorkQueue *>(workQueue);
}

bool ErhaiAppleWifiController::startReporting()
{
  static const char *const names[] = {"DriverLogs", "DatapathEvents", "StateSnapshots"};
  for (unsigned i = 0; i < 3; ++i) {
    PipeOptions options{};
    options.type = i == 2 ? 0x200000001ULL : 0;
    options.logType = i == 0 ? 1 : i == 2 ? 2 : 0;
    options.size = i == 2 ? 128 : 0x200000;
    if (i != 2) {
      options.minimumNotify = 0xccccc;
      options.notifyThreshold = 1000;
      options.fileLimit = 0x1000000;
      options.fileCount = 2;
    }
    strlcpy(options.filename, names[i], sizeof options.filename);
    strlcpy(options.channel, "Erhai", sizeof options.channel);
    strlcpy(options.directory, "WiFi", sizeof options.directory);
    pipes[i] = applePipe(this, "com.unixnu.driver.PianoWifi", names[i], &options);
    if (!pipes[i] || !pipes[i]->metaCast("CCPipe")) return false;
    pipeStarted[i] = appleStartPipe(pipes[i]);
    if (!pipeStarted[i]) return false;
  }

  const StreamOptions ordinary{};
  const StreamOptions snapshot{1, 0, {}};
  logStream = appleStream(pipes[0], "ErhaiAppleWifi", &ordinary);
  faultData = appleStream(pipes[2], "FaultReporter", &snapshot);
  if (!logStream || !logStream->metaCast("CCLogStream") || !faultData || !faultData->metaCast("CCDataStream"))
    return false;
  captureFault = appleFaultStream(faultData, workQueue);
  if (!captureFault || !captureFault->metaCast("CCFaultReporter")) return false;
  fault = appleFaultReporter(captureFault);
  return fault && fault->metaCast("CommonFaultReporter");
}

void ErhaiAppleWifiController::stopReporting()
{
  if (fault) fault->release();
  if (captureFault) captureFault->release();
  if (faultData) faultData->release();
  if (logStream) logStream->release();
  for (unsigned i = 3; i-- > 0;) {
    if (pipeStarted[i]) appleStopPipe(pipes[i]);
    if (pipes[i]) pipes[i]->release();
  }
}

bool ErhaiAppleWifiController::getLogPipes(CCPipe **log, CCPipe **event, CCPipe **snapshot)
{
  if (log) *log = reinterpret_cast<CCPipe *>(pipes[0]);
  if (event) *event = reinterpret_cast<CCPipe *>(pipes[1]);
  if (snapshot) *snapshot = reinterpret_cast<CCPipe *>(pipes[2]);
  return log || event || snapshot;
}

IOReturn ErhaiAppleWifiController::getHardwareAddress(IOEthernetAddress *address)
{
  if (!address) return kIOReturnBadArgument;
  if (!radio) return kIOReturnNotReady;
  auto property = radio->copyProperty("piano-wifi-mac");
#if defined(IOKIT_ENABLE_SHARED_PTR)
  auto *data = OSDynamicCast(OSData, property.get());
#else
  auto *data = OSDynamicCast(OSData, property);
#endif
  const bool valid = data && data->getLength() == sizeof address->bytes;
  if (valid) memcpy(address->bytes, data->getBytesNoCopy(), sizeof address->bytes);
#if !defined(IOKIT_ENABLE_SHARED_PTR)
  if (property) property->release();
#endif
  return valid ? kIOReturnSuccess : kIOReturnNotReady;
}

bool ErhaiAppleWifiController::isCommandProhibited(int command)
{
  if (command == 19) return erhai_sta_request_observation::observeGate(command, false);  // POWER
  if (command == 43 || command == 44) return erhai_sta_request_observation::observeGate(command, false);
  if (command == 12 || command == 51) return erhai_sta_request_observation::observeGate(command, false);  // CAPABILITIES, COUNTRY_CODE
  if (command == 28 || command == 534) return erhai_sta_request_observation::observeGate(command, false);  // LOCALE, PLATFORM_CONFIG
  if (command == 4 || command == 27 || command == 5 || command == 57 || command == 115 ||
      command == 469 || command == 512 || command == 575) return erhai_sta_request_observation::observeGate(command, false);
  if (command == 16 || command == 8 || command == 353 || command == 207) return erhai_sta_request_observation::observeGate(command, false);
  if (command == 441 || command == 435) return erhai_sta_request_observation::observeGate(command, false);
  if (command == 359 || command == 449) return erhai_sta_request_observation::observeGate(command, false);
  if (command == 368 || command == 442) return erhai_sta_request_observation::observeGate(command, false);
  if (command == 94) return erhai_sta_request_observation::observeGate(command, false);
  if (command == 116 || command == 117 || command == 118 || command == 122 || command == 125 ||
      command == 126 || command == 129 || command == 130 || command == 132 || command == 134 ||
      command == 135 || command == 136 || command == 143 || command == 151 || command == 155 ||
      command == 164 || command == 205 || command == 208 || command == 213 || command == 220 ||
      command == 341 || command == 414 || command == 418) return erhai_sta_request_observation::observeGate(command, false);
  if (command == 154 || command == 214 || command == 458) return erhai_sta_request_observation::observeGate(command, false);
  if (command == 225 || command == 229 || command == 503) return erhai_sta_request_observation::observeGate(command, false);
  if (command == 3 || command == 22 || command == 191 || command == 346 || command == 372 ||
      command == 392 || command == 425 || command == 427 || command == 428 || command == 429 ||
      command == 430 || command == 433 || command == 434 || command == 436 || command == 437 ||
      command == 438 || command == 443 || command == 444 || command == 446 || command == 454 ||
      command == 460 || command == 477 || command == 489 || command == 502 || command == 504 ||
      command == 568) return erhai_sta_request_observation::observeGate(command, false);
  if (!infraPort_) return erhai_sta_request_observation::observeGate(command, true);
  if (command == 15) return erhai_sta_request_observation::observeGate(command, false);  // OP_MODE, read-only real STA status
  int mode = 0;
  return erhai_sta_request_observation::observeGate(command, command != 94 || !PE_parse_boot_argn("piano-apple-awdl-vdev", &mode, sizeof mode) || mode != 2);
}
SInt32 ErhaiAppleWifiController::handleCardSpecific(IO80211SkywalkInterface *, unsigned long, void *, bool)
{ return kIOReturnUnsupported; }
#if defined(ERHAI_STA_VERSION_INFO)
IOReturn ErhaiAppleWifiController::getDRIVER_VERSION(IO80211SkywalkInterface *, apple80211_version_data *out)
{
  using namespace erhai_sta_request_observation;
  return observeRead(counters.driverVersion, [&] {
    return erhai_sta_version::reply(out, radio ? "PianoWifi 1.0.0" : nullptr);
  });
}

IOReturn ErhaiAppleWifiController::getHARDWARE_VERSION(IO80211SkywalkInterface *, apple80211_version_data *out)
{
  using namespace erhai_sta_request_observation;
  return observeRead(counters.hardwareVersion, [&] {
    return erhai_sta_version::reply(out, radio ? "Qualcomm WCN7860" : nullptr);
  });
}
#else
IOReturn ErhaiAppleWifiController::getDRIVER_VERSION(IO80211SkywalkInterface *, apple80211_version_data *)
{ return kIOReturnUnsupported; }
IOReturn ErhaiAppleWifiController::getHARDWARE_VERSION(IO80211SkywalkInterface *, apple80211_version_data *)
{ return kIOReturnUnsupported; }
#endif
IOReturn ErhaiAppleWifiController::getCARD_CAPABILITIES(IO80211SkywalkInterface *, apple80211_capability_data *out)
{
  using namespace erhai_sta_request_observation;
  return observeRead(counters.capabilities, [&] {
    piano_sta_provider::Power power;
    const bool up = radio && piano_sta_provider::Station(piano_wifi_assoc_snapshot).getPower(power) ==
                             piano_sta_provider::Status::Success;
    return erhai_sta_answers::capabilities(out, up);
  });
}
#if defined(ERHAI_OBSERVE_REQUESTS)
IOReturn ErhaiAppleWifiController::getPOWER(IO80211SkywalkInterface *, apple80211_power_data *reply)
{
  using namespace erhai_sta_request_observation;
  return observeRead(counters.power, [&] { return readStationPower(reply); });
}

IOReturn ErhaiAppleWifiController::readStationPower(apple80211_power_data *reply)
#else
IOReturn ErhaiAppleWifiController::getPOWER(IO80211SkywalkInterface *, apple80211_power_data *reply)
#endif
{
  using namespace piano_sta_provider;
  if (!reply) return kIOReturnBadArgument;
  Power answer;
  if (Station(radio ? piano_wifi_assoc_snapshot : nullptr).getPower(answer) != Status::Success) {
#if defined(ERHAI_STA_WCL_JOIN)
    if (!radio) return kIOReturnNotReady;
    *reply = {1u, 1u, {1u, 0u, 0u, 0u}};
    powerSwitch_.applyGetFallback(reply->num_radios, reply->power_state);
    return kIOReturnSuccess;
#else
    return kIOReturnNotReady;
#endif
  }
  *reply = {answer.version, answer.radios, {answer.state[0]}};
#if defined(ERHAI_STA_WCL_JOIN)
  powerSwitch_.applyGet(answer.radios, answer.state[0], reply->num_radios, reply->power_state);
#endif
  return kIOReturnSuccess;
}
IOReturn ErhaiAppleWifiController::setPOWER(IO80211SkywalkInterface *, apple80211_power_data *req)
{
#if defined(ERHAI_STA_WCL_JOIN)
  if (!req) return kIOReturnBadArgument;
  uint32_t primary = 1u;
  if (!powerSwitch_.applySet(req->num_radios, req->power_state, primary)) return kIOReturnBadArgument;
  setProperty("PianoAppleWifiPowerState", primary, 32);
  if (primary == 0u) (void)piano_wifi_user_control(PIANO_WIFI_USER_LEAVE);
#if defined(ERHAI_SKYWALK_PORT)
  if (infraPort_) erhai_apple_wifi_infra_post_power_changed(infraPort_);
#endif
  return kIOReturnSuccess;
#else
  (void)req;
  return kIOReturnUnsupported;
#endif
}
extern "C" int piano_wifi_regulatory_country_snapshot(char *country, uint32_t *validPhyMask);
IOReturn ErhaiAppleWifiController::getCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *out)
{
  using namespace erhai_sta_request_observation;
  return observeRead(counters.country, [&] {
    return erhai_sta_answers::country(out, radio ? piano_wifi_regulatory_country_snapshot : nullptr);
  });
}
IOReturn ErhaiAppleWifiController::setCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *)
{ return kIOReturnUnsupported; }
IOReturn ErhaiAppleWifiController::setGET_DEBUG_INFO(IO80211SkywalkInterface *, apple80211_debug_command *)
{ return kIOReturnUnsupported; }
CCLogStream *ErhaiAppleWifiController::getLogger() const
{
  baseTookLogger = true;
  return reinterpret_cast<CCLogStream *>(logStream);
}
CommonFaultReporter *ErhaiAppleWifiController::getFaultReporterFromDriver()
{
  return reinterpret_cast<CommonFaultReporter *>(fault);
}
IO80211VirtualInterface *ErhaiAppleWifiController::createVirtualInterface(ether_addr *, unsigned int) { return nullptr; }
