// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Fix A skeleton (2026-12-03, offline): answer the startup queries the native controller used to reject,
// from real driver/firmware state only, and record the numbers of the still-unclassified commands.
// Nothing here invents a capability: an unknown fact stays unset, a missing source returns NotReady.

#include <IOKit/IOReturn.h>
#include <stddef.h>
#include <stdint.h>

// Layouts verified against stock 26C5035r IO80211Family: getCARD_CAPABILITIES (command 12) allocates a 0x1c
// stack buffer and copies up to 0x17 (23) capability bytes from offset +4; getCountryCode (command 51) is 8 bytes.
struct apple80211_capability_data {
  uint32_t version;
  uint8_t capabilities[23];
};
static_assert(offsetof(apple80211_capability_data, capabilities) == 4, "capability offset");
static_assert(sizeof(apple80211_capability_data) == 0x1c, "WCL capability ABI (26C5035r)");

struct apple80211_country_code_data {
  uint32_t version;
  uint8_t cc[3];  // APPLE80211_MAX_CC_LEN
};
static_assert(offsetof(apple80211_country_code_data, cc) == 4, "country offset");
static_assert(sizeof(apple80211_country_code_data) == 8, "country ABI (26C5035r)");

namespace erhai_sta_answers {

// Capability bits (APPLE80211_CAP_*), each with the on-device evidence that backs it.
// Only bits proven on this tablet are set. Everything else stays zero until it has its own evidence.
enum : unsigned {
  CAP_AES_CCM = 3,          // round 4: joined the user's WPA2 (CCMP) AP on en0, 16/16 ping
  CAP_WPA2 = 14,            // same run: WPA2-PSK association and authorised data
  CAP_DUAL_BAND = 29,       // 26C5035r configureValidAWDLChannels (+0xd8) checks capabilities[3] bit 5 for 5 GHz AWDL channels (WCN7860 2.4G+5G proven in answers9-14)
  CAP_AWDL = 32,            // 26C5035r wifip2pd (0x10004b93c..0x10004b9fc) checks capabilities[4] bit 0 before sending 94 VIRTUAL_IF_CREATE
  CAP_SCAN_DONE_EVENT = 46, // 26C5035r IO80211 Apple80211Scan (+0x3b0/+0x494) checks capabilities[5] bit 6 before waiting for SCAN_DONE
};
constexpr unsigned kProvenCaps[] = {
  CAP_AES_CCM,
  CAP_WPA2,
#ifdef ERHAI_STA_AWDL_DUALBAND
  CAP_DUAL_BAND,
#endif
#ifdef ERHAI_STA_AWDL_CAP_PROBE
  CAP_AWDL,
#endif
#ifdef ERHAI_STA_SCAN_DONE_CAP
  CAP_SCAN_DONE_EVENT,
#endif
};

// radioUp: the real PianoWifi provider is attached and its STA backend reports ready.
inline IOReturn capabilities(apple80211_capability_data *out, bool radioUp)
{
  if (!out) return kIOReturnBadArgument;
  if (!radioUp) return kIOReturnNotReady;
  __builtin_memset(out, 0, sizeof *out);
  out->version = 1;
  for (unsigned bit : kProvenCaps) out->capabilities[bit / 8] |= uint8_t(1u << (bit % 8));
  return kIOReturnSuccess;
}

// snapshot: piano_wifi_regulatory_country_snapshot(alpha2[3], &mask) from radio-country-observer.patch.
// Answer only when both PHYs report the same valid ISO code (mask 3, return 0).
using CountrySnapshot = int (*)(char *alpha2, uint32_t *validPhyMask);
inline IOReturn country(apple80211_country_code_data *out, CountrySnapshot snapshot)
{
  if (!out) return kIOReturnBadArgument;
  if (!snapshot) return kIOReturnNotReady;
  char cc[3] = {};
  uint32_t mask = 0;
  if (snapshot(cc, &mask) != 0 || mask != 3) return kIOReturnNotReady;
  for (int i = 0; i < 2; ++i)
    if (cc[i] < 'A' || cc[i] > 'Z') return kIOReturnNotReady;
  __builtin_memset(out, 0, sizeof *out);
  out->version = 1;
  out->cc[0] = uint8_t(cc[0]);
  out->cc[1] = uint8_t(cc[1]);
  return kIOReturnSuccess;
}

// Rejected-command recorder: command number and count only, no payload, caller or direction.
// The first kSlots distinct numbers are kept; later distinct numbers only raise overflow.
#ifndef ERHAI_STA_TALLY_SLOTS
#define ERHAI_STA_TALLY_SLOTS 8
#endif
struct CommandTally {
  static constexpr unsigned kSlots = ERHAI_STA_TALLY_SLOTS;
  uint32_t command[kSlots];
  uint32_t count[kSlots];
  uint32_t used;
  uint32_t overflow;
};

inline void recordRejected(CommandTally &t, int command)
{
  const uint32_t c = uint32_t(command);
  const uint32_t used = __atomic_load_n(&t.used, __ATOMIC_ACQUIRE);
  for (uint32_t i = 0; i < used; ++i)
    if (t.command[i] == c) { __atomic_fetch_add(&t.count[i], 1u, __ATOMIC_RELAXED); return; }
  // Gate calls run on the controller work loop; a single writer is assumed for new slots.
  if (used < CommandTally::kSlots) {
    t.command[used] = c;
    t.count[used] = 1;
    __atomic_store_n(&t.used, used + 1, __ATOMIC_RELEASE);
  } else {
    __atomic_fetch_add(&t.overflow, 1u, __ATOMIC_RELAXED);
  }
}

// "12:2,51:1,77:1" style text for one registry property; returns the length written (without NUL).
inline size_t formatTally(const CommandTally &t, char *buf, size_t size)
{
  if (!buf || size == 0) return 0;
  size_t n = 0;
  auto put = [&](char ch) { if (n + 1 < size) buf[n++] = ch; };
  auto num = [&](uint32_t v) {
    char tmp[10]; int k = 0;
    do { tmp[k++] = char('0' + v % 10); v /= 10; } while (v);
    while (k) put(tmp[--k]);
  };
  const uint32_t used = __atomic_load_n(&t.used, __ATOMIC_ACQUIRE);
  for (uint32_t i = 0; i < used; ++i) {
    if (i) put(',');
    num(t.command[i]); put(':'); num(__atomic_load_n(&t.count[i], __ATOMIC_RELAXED));
  }
  if (t.overflow) { put(','); put('+'); num(t.overflow); }
  buf[n] = 0;
  return n;
}

}  // namespace erhai_sta_answers
