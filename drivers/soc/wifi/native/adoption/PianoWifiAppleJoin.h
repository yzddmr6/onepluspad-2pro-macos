// SPDX-License-Identifier: BSD-2-Clause-Patent
// Narrow C boundary for PianoWifi -> ErhaiAppleInfraInterface WCL join lifecycle callbacks (path B M1).
// Zero static data buffers; callbacks are invoked without holding PianoWifi's profile lock and
// ErhaiAppleInfraInterface marshals postMessage() onto bsdLoop_ (IO80211WorkQueue gate).
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_WIFI_APPLE_JOIN_VERSION 1u

enum {
  PIANO_WIFI_JOIN_EVT_ASSOC_DONE = 1u,       // level-7 reached VDEV_UP (post WCL 211 + 216 up=1)
  PIANO_WIFI_JOIN_EVT_CONNECT_COMPLETE = 2u, // 4-way/open authorized (post WCL 213 status=0)
  PIANO_WIFI_JOIN_EVT_JOIN_FAILED = 3u,      // join ended before authorized (post WCL 211/213 failure)
  PIANO_WIFI_JOIN_EVT_DISCONNECTED = 4u,     // authorized link ended (post WCL 216 up=0)
};

struct piano_wifi_apple_join_client {
  uint32_t version;
  void *ctx;
  void (*on_event)(void *ctx, uint32_t kind, uint32_t generation, uint32_t status, const uint8_t bssid[6]);
};

int piano_wifi_apple_join_attach(const struct piano_wifi_apple_join_client *client);
void piano_wifi_apple_join_detach(void *ctx);

#ifdef __cplusplus
}
#endif
