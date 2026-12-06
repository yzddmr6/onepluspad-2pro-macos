// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOService.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include "PianoWifiStaRequests.h"

class PianoWifiStaStatus : public IOService {
  OSDeclareDefaultStructors(PianoWifiStaStatus)

public:
  bool start(IOService *provider) override;
  bool serializeProperties(OSSerialize *serializer) const override;
};

OSDefineMetaClassAndStructors(PianoWifiStaStatus, IOService)

bool PianoWifiStaStatus::start(IOService *provider)
{
  if (!provider || !provider->metaCast("PianoWifi") || !IOService::start(provider)) return false;
  registerService();
  return true;
}

static bool addNumber(OSDictionary *properties, const char *key, uint32_t value)
{
  auto number = OSNumber::withNumber(value, 32);
  if (!number) return false;
  const bool ok = properties->setObject(key, number);
#if !defined(IOKIT_ENABLE_SHARED_PTR)
  number->release();
#endif
  return ok;
}

bool PianoWifiStaStatus::serializeProperties(OSSerialize *serializer) const
{
  using namespace piano_sta_provider;
  auto properties = dictionaryWithProperties();
  if (!properties) return false;
  const Station station(isInactive() ? nullptr : piano_wifi_assoc_snapshot);
  Power power;
  Scalar state, mode;
  const bool ready = station.getPower(power) == Status::Success && station.getState(state) == Status::Success &&
                     station.getOpMode(mode) == Status::Success;
  bool ok = addNumber(properties, "PianoStaStatusVersion", 1) && addNumber(properties, "PianoStaBackendReady", ready);
  if (ok && ready)
    ok = addNumber(properties, "PianoStaPower", power.state[0]) && addNumber(properties, "PianoStaState", state.value) &&
         addNumber(properties, "PianoStaOpMode", mode.value);
  ok = ok && properties->serialize(serializer);
#if !defined(IOKIT_ENABLE_SHARED_PTR)
  properties->release();
#endif
  return ok;
}
