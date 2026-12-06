// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only station request handlers for the PianoWifi-backed STA.
#pragma once

#include "WifiAssocSnapshot.h"
#include <stdint.h>

namespace piano_sta_provider {

// Apple80211 request data words common to the pinned stock family and the
// existing Erhai Apple80211 front end. Keep these independent of user pointers.
struct Scalar {
  uint32_t version;
  uint32_t value;
};
struct Power {
  uint32_t version;
  uint32_t radios;
  uint32_t state[4];
};
struct Ssid {
  uint32_t version;
  uint32_t length;
  uint8_t bytes[PIANO_WIFI_ASSOC_SSID_MAX];
};
static_assert(sizeof(Scalar) == 8 && sizeof(Power) == 24 && sizeof(Ssid) == 40);

enum class Status : uint8_t { Success, BackendUnavailable, NotAssociated };

class Station {
  using Reader = int (*)(struct piano_wifi_assoc_snapshot *);
  struct piano_wifi_assoc_snapshot current{};
  bool available;

public:
  explicit Station(Reader read) :
    available(read && !read(&current) && current.version == PIANO_WIFI_ASSOC_SNAPSHOT_VERSION) {}

  Status getPower(Power &answer) const
  {
    answer = {};
    if (!available) return Status::BackendUnavailable;
    answer = {1, 1, {current.power ? 1u : 0u}};
    return Status::Success;
  }

  Status getState(Scalar &answer) const
  {
    answer = {};
    if (!available) return Status::BackendUnavailable;
    answer = {1, current.state};
    return Status::Success;
  }

  Status getOpMode(Scalar &answer) const
  {
    answer = {};
    if (!available) return Status::BackendUnavailable;
    answer = {1, current.op_mode};
    return Status::Success;
  }

  Status getSsid(Ssid &answer) const
  {
    answer = {};
    if (!available) return Status::BackendUnavailable;
    if (!current.authorized || !current.associated) return Status::NotAssociated;
    if (!current.ssid_length || current.ssid_length > sizeof answer.bytes) return Status::BackendUnavailable;
    answer.version = 1;
    answer.length = current.ssid_length;
    for (uint32_t i = 0; i < answer.length; ++i) answer.bytes[i] = current.ssid[i];
    return Status::Success;
  }
};
}  // namespace piano_sta_provider
