// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <IOKit/IOReturn.h>
#include <stddef.h>
#include <stdint.h>

// The 26C5035r controller's typed reply has a 384-byte text field.
struct apple80211_version_data {
  uint32_t version;
  uint16_t string_len;
  char string[384];
};
static_assert(offsetof(apple80211_version_data, string) == 6);
static_assert(sizeof(apple80211_version_data) == 392);

namespace erhai_sta_version {

// These are bounded product labels. The caller supplies a NUL-terminated
// driver-owned string. A missing provider has no identity to report.
inline IOReturn reply(apple80211_version_data *out, const char *text)
{
  if (!out) return kIOReturnBadArgument;
  if (!text || !*text) return kIOReturnNotReady;
  size_t length = 0;
  while (length < sizeof out->string && text[length]) ++length;
  if (length == sizeof out->string) return kIOReturnBadArgument;
  out->version = 1;
  out->string_len = static_cast<uint16_t>(length);
  __builtin_memcpy(out->string, text, length + 1);
  return kIOReturnSuccess;
}

}  // namespace erhai_sta_version
