// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for StaDriverAvailable.h against PianoWifi's own headers (zero real device MACs).
#include "StaDriverAvailable.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

namespace {
int snapValid(char *cc, uint32_t *mask)
{
  cc[0] = 'U'; cc[1] = 'S'; cc[2] = 0;
  *mask = 3;
  return 0;
}
int snapOnePhy(char *cc, uint32_t *mask)
{
  cc[0] = 'U'; cc[1] = 'S'; cc[2] = 0;
  *mask = 1;
  return 0;
}
int snapInvalidCode(char *cc, uint32_t *mask)
{
  cc[0] = '0'; cc[1] = '0'; cc[2] = 0;
  *mask = 3;
  return 0;
}
int snapFailed(char *cc, uint32_t *mask)
{
  cc[0] = 'X'; cc[1] = 'X'; cc[2] = 0;
  *mask = 3;
  return -1;
}
}  // namespace

int main()
{
  using namespace erhai_sta_driver_available;

  // 1. 359 getHW_ADDR (12 B): synthetic locally-administered MAC only.
  uint8_t hwBuf[kHwMacAddrBytes];
  const uint8_t zeroMac[6] = {};
  const uint8_t synthMac[6] = {0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0xee};
  assert(hwMacAddress(nullptr, synthMac) == kIOReturnBadArgument);
  assert(hwMacAddress(hwBuf, nullptr) == kIOReturnBadArgument);
  assert(hwMacAddress(hwBuf, zeroMac) == kIOReturnNotReady);
  memset(hwBuf, 0x55, sizeof hwBuf);
  assert(hwMacAddress(hwBuf, synthMac) == kIOReturnSuccess);
  uint32_t ver = 0;
  memcpy(&ver, hwBuf, 4);
  assert(ver == 1);
  assert(memcmp(hwBuf + 4, synthMac, 6) == 0);
  assert(hwBuf[10] == 0 && hwBuf[11] == 0);

  // 2. 449 getWCL_CHANNELS_INFO (0xc86 B): 22 active 20 MHz channels + optional valid ISO country code.
  static uint8_t chBuf[kWclChannelsInfoBytes];
  assert(wclChannelsInfo(nullptr, snapValid) == kIOReturnBadArgument);

  bool ccFilled = true;
  memset(chBuf, 0xaa, sizeof chBuf);
  assert(wclChannelsInfo(chBuf, nullptr, &ccFilled) == kIOReturnSuccess);
  assert(!ccFilled);
  uint16_t count = 0;
  memcpy(&count, chBuf + 0xc80, 2);
  assert(count == pw::kChannelCount && count == 22);
  assert(chBuf[0xc82] == 0 && chBuf[0xc83] == 0 && chBuf[0xc84] == 0 && chBuf[0xc85] == 0);

  // Verify 2.4 GHz (entries 0..12 -> ch 1..13) and 5 GHz (entries 13..21 -> ch 36..165).
  uint32_t n2g = 0, n5g = 0;
  for (uint16_t i = 0; i < count; ++i) {
    const uint8_t *e = chBuf + i * 8;
    uint16_t cs = 0;
    memcpy(&cs, e, 2);
    const uint8_t ch = e[6];
    const uint8_t fl = e[7];
    assert(fl == 0);  // no DFS/passive flag claimed
    assert(e[2] == 0 && e[3] == 0 && e[4] == 0 && e[5] == 0);
    if ((cs >> 14) == 0) {
      assert(ch >= 1 && ch <= 13);
      assert(cs == (0x1000u | ch));
      ++n2g;
    } else {
      assert((cs >> 14) == 3);
      assert(ch == 36 || ch == 40 || ch == 44 || ch == 48 ||
             ch == 149 || ch == 153 || ch == 157 || ch == 161 || ch == 165);
      assert(cs == (0xd000u | ch));
      ++n5g;
    }
  }
  assert(n2g == 13 && n5g == 9);
  for (uint32_t i = count * 8; i < 0xc80; ++i) assert(chBuf[i] == 0);

  // Valid country code snapshot populates +0xc82..+0xc84.
  assert(wclChannelsInfo(chBuf, snapValid, &ccFilled) == kIOReturnSuccess);
  assert(ccFilled && chBuf[0xc82] == 'U' && chBuf[0xc83] == 'S' && chBuf[0xc84] == 0);

  // Partial mask / invalid alpha2 / failed snapshot must NOT invent a country code.
  const CountrySnapshot badSnaps[] = {snapOnePhy, snapInvalidCode, snapFailed};
  for (CountrySnapshot bad : badSnaps) {
    ccFilled = true;
    assert(wclChannelsInfo(chBuf, bad, &ccFilled) == kIOReturnSuccess);
    assert(!ccFilled && chBuf[0xc82] == 0 && chBuf[0xc83] == 0 && chBuf[0xc84] == 0);
  }

  // 3. Event 55 (APPLE80211_M_DRIVER_AVAILABLE, 0xf8 B).
  DriverAvailableData avail;
  memset(&avail, 0xcc, sizeof avail);
  fillDriverAvailable(avail);
  assert(avail.version == 1);
  assert(avail.flags == 0);
  assert(avail.available == 1);
  assert(avail.reserved == 0);
  assert(avail.reason == 0 && avail.reason != kReasonDriverReset);
  assert(avail.subreason == 0);
  assert(avail.reserved2 == 0);
  for (size_t i = 0; i < sizeof avail.reasonString; ++i) assert(avail.reasonString[i] == 0);

  puts("driver_available_offline=pass");
}
