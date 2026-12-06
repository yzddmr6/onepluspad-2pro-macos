// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host UBSan unit tests for StaWclJoin.h (path B M1: 442->piano_wifi_profile, Events 211/216/213, setCIPHER_KEY).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "StaWclJoin.h"

using namespace erhai_sta_wcl_join;

static void putLe16At(uint8_t *p, size_t off, uint16_t v)
{
  p[off] = uint8_t(v & 0xffu);
  p[off + 1] = uint8_t((v >> 8) & 0xffu);
}

static void putLe32At(uint8_t *p, size_t off, uint32_t v)
{
  p[off] = uint8_t(v & 0xffu);
  p[off + 1] = uint8_t((v >> 8) & 0xffu);
  p[off + 2] = uint8_t((v >> 16) & 0xffu);
  p[off + 3] = uint8_t((v >> 24) & 0xffu);
}

static void makeBaseAssocReq(uint8_t buf[erhai_sta_assoc_probe::kAssocCandidatesBytes],
                             uint32_t authHi, const char *ssid, const uint8_t bssid[6], uint16_t cs)
{
  memset(buf, 0, erhai_sta_assoc_probe::kAssocCandidatesBytes);
  putLe32At(buf, erhai_sta_assoc_probe::kOffMagic, erhai_sta_assoc_probe::kExpectedMagic);
  putLe32At(buf, erhai_sta_assoc_probe::kOffAuthLo, 1u);
  putLe32At(buf, erhai_sta_assoc_probe::kOffAuthHi, authHi);
  const uint32_t slen = uint32_t(strlen(ssid));
  putLe32At(buf, erhai_sta_assoc_probe::kOffSsidLen, slen);
  memcpy(buf + 0x20u, ssid, slen);
  if (bssid) {
    putLe32At(buf, erhai_sta_assoc_probe::kOffCandCount, 1u);
    uint8_t *c0 = buf + erhai_sta_assoc_probe::kCandidatesOffset;
    memcpy(c0 + erhai_sta_assoc_probe::kCandOffBssid, bssid, 6);
    putLe16At(c0, erhai_sta_assoc_probe::kCandOffChanSpec, cs);
  }
}

int main()
{
  uint8_t req[erhai_sta_assoc_probe::kAssocCandidatesBytes];
  const uint8_t testBssid[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  struct piano_wifi_profile prof{};
  uint8_t bssid[6] = {};
  uint32_t fail = 0;

  // 1. Null / bad magic rejected cleanly
  assert(!parseWclAssociateToProfile(nullptr, prof, bssid, fail) && fail == kFailNull);
  memset(req, 0, sizeof req);
  assert(!parseWclAssociateToProfile(req, prof, bssid, fail) && fail == kFailMagic);

  // 2. Open network (auth_lo=1, auth_hi=0, key_len=0)
  makeBaseAssocReq(req, 0u, "LabOpenNet", testBssid, 0xd095u);
  assert(parseWclAssociateToProfile(req, prof, bssid, fail));
  assert(fail == kFailNone);
  assert(prof.security == PianoWifiSecOpen);
  assert(prof.ssid_len == 10 && memcmp(prof.ssid, "LabOpenNet", 10) == 0);
  assert((prof.flags & PianoWifiProfileBssid) != 0 && memcmp(prof.bssid, testBssid, 6) == 0);
  assert(prof.psk_len == 0);
  assert(piano_wifi_profile_problem(&prof, sizeof prof) == nullptr);

  // 3. WPA2-PSK with 32-byte PMK (key_cipher=6, key_len=32 -> 64 lowercase hex)
  makeBaseAssocReq(req, 0x08u, "LabWpa2Pmk", testBssid, 0xd095u);
  putLe32At(req + kAssocOffKeyBase, kKeyOffLen, 32u);
  putLe32At(req + kAssocOffKeyBase, kKeyOffCipher, 6u);
  for (uint32_t i = 0; i < 32u; ++i) req[kAssocOffKeyBase + kKeyOffData + i] = uint8_t(0xa0u + i);
  assert(parseWclAssociateToProfile(req, prof, bssid, fail));
  assert(fail == kFailNone);
  assert(prof.security == PianoWifiSecWpa2Psk);
  assert(prof.psk_len == 64u);
  assert(memcmp(prof.psk, "a0a1a2a3", 8) == 0);
  assert(memcmp(prof.psk + 60, "bebf", 4) == 0);
  assert(piano_wifi_profile_problem(&prof, sizeof prof) == nullptr);
  wipeBytes(&prof, sizeof prof);
  for (size_t i = 0; i < sizeof prof; ++i) assert(reinterpret_cast<const uint8_t *>(&prof)[i] == 0);

  // 4. WPA2-PSK with 8..63 byte passphrase (key_cipher=10)
  makeBaseAssocReq(req, 0x08u, "LabWpa2Pass", testBssid, 0x1006u);
  const char *pass = "correct-horse-battery";
  putLe32At(req + kAssocOffKeyBase, kKeyOffLen, uint32_t(strlen(pass)));
  putLe32At(req + kAssocOffKeyBase, kKeyOffCipher, 10u);
  memcpy(req + kAssocOffKeyBase + kKeyOffData, pass, strlen(pass));
  assert(parseWclAssociateToProfile(req, prof, bssid, fail));
  assert(prof.security == PianoWifiSecWpa2Psk && prof.psk_len == strlen(pass));
  assert(memcmp(prof.psk, pass, strlen(pass)) == 0);

  // 5. Reject mismatched auth/key or unsupported cipher
  makeBaseAssocReq(req, 0x00u, "BadAuth", testBssid, 0xd095u);
  putLe32At(req + kAssocOffKeyBase, kKeyOffLen, 32u);
  putLe32At(req + kAssocOffKeyBase, kKeyOffCipher, 6u);
  assert(!parseWclAssociateToProfile(req, prof, bssid, fail) && fail == kFailAuth);

  makeBaseAssocReq(req, 0x08u, "BadCipher", testBssid, 0xd095u);
  putLe32At(req + kAssocOffKeyBase, kKeyOffLen, 16u);
  putLe32At(req + kAssocOffKeyBase, kKeyOffCipher, 8u);
  assert(!parseWclAssociateToProfile(req, prof, bssid, fail) && fail == kFailKeyCipher);

  // 6. Event 211 (28 B), Event 216 (16 B), Event 213 (164 B) exact wire layouts
  uint8_t ev211[kEvent211Bytes];
  buildEvent211Assoc(ev211, 0u, 0u, false, testBssid);
  assert(sizeof ev211 == 0x1cu);
  assert(ev211[0] == 0 && ev211[1] == 0 && ev211[2] == 0 && ev211[3] == 0 && ev211[4] == 0);
  assert(memcmp(ev211 + 5, testBssid, 6) == 0);

  uint8_t ev216[kEvent216Bytes];
  buildEvent216LinkStatus(ev216, testBssid, true, false, 0u);
  assert(sizeof ev216 == 0x10u);
  assert(memcmp(ev216, testBssid, 6) == 0 && ev216[6] == 1 && ev216[7] == 0);
  buildEvent216LinkStatus(ev216, testBssid, false, false, 3u);
  assert(ev216[6] == 0 && ev216[12] == 3);

  uint8_t ev213[kEvent213Bytes];
  buildEvent213ConnectComplete(ev213, 0u, 0u);
  assert(sizeof ev213 == 0xa4u);
  assert(ev213[0] == 0 && ev213[1] == 0 && ev213[2] == 0 && ev213[3] == 0);

  // 7. setCIPHER_KEY sanitized observer (never reads key bytes) + M1b extended BSS / aux counters
  static_assert(kExtendedBssInfoBytes == 0x224u);
  State st{};
  st.extBssCalls = 3u;
  st.auxSetCalls = 7u;
  uint8_t keyBuf[0x94] = {};
  putLe32At(keyBuf, kKeyOffLen, 16u);
  putLe32At(keyBuf, kKeyOffCipher, 8u);
  assert(observeCipherKey(st, keyBuf) == kIOReturnSuccess);
  assert(st.cipherKeyCalls == 1 && st.lastCipherLen == 16 && st.lastCipherType == 8);
  assert(observeCipherKey(st, nullptr) == kIOReturnBadArgument);

  // 8. M1d Traffic counters (434, 0x38 B), Beacon info (346, 0x808 B), LQM event (39, 0x250 B) & LQM stats (568, 0x278 B)
  static_assert(kTrafficCountersBytes == 0x38u);
  static_assert(kBeaconInfoBytes == 0x808u);
  static_assert(kEventLqmBytes == 0x250u);
  static_assert(kLqmStatisticsBytes == 0x278u);

  uint8_t tc[kTrafficCountersBytes];
  buildTrafficCounters(tc, 1342ull, 3327ull, 5000000000ull);
  uint64_t tcTx = 0, tcRx = 0, tcNs = 0;
  memcpy(&tcTx, tc + 0x10u, 8);
  memcpy(&tcRx, tc + 0x18u, 8);
  memcpy(&tcNs, tc + 0x30u, 8);
  assert(tcTx == 1342ull && tcRx == 3327ull && tcNs == 5000000000ull);

  uint8_t bi[kBeaconInfoBytes];
  const uint8_t ssid[] = {'T', 'e', 's', 't', 'N', 'e', 't'};
  const uint32_t bLen = buildBeaconInfo(bi, testBssid, ssid, sizeof ssid, 0x0011u);
  assert(bLen == 38u + sizeof ssid);
  assert(erhai_sta_assoc_probe::readLe32(bi, 0u) == bLen);
  assert(bi[4] == 0x80u && bi[5] == 0x00u);
  assert(memcmp(bi + 4 + 10, testBssid, 6) == 0 && memcmp(bi + 4 + 16, testBssid, 6) == 0);
  // IO80211_BeaconIsHidden scans from +0x24 inside frame (bi + 4 + 36) for IE 0 (SSID)
  assert(bi[4 + 36] == 0u && bi[4 + 37] == sizeof ssid && memcmp(bi + 4 + 38, ssid, sizeof ssid) == 0);

  uint8_t lqmStats[kLqmStatisticsBytes];
  buildLqmStatistics(lqmStats, 100u, 250u, -48, 20u, 20u, 251u);
  assert(erhai_sta_assoc_probe::readLe32(lqmStats, 0x00u) == 100u);
  assert(erhai_sta_assoc_probe::readLe32(lqmStats, 0x04u) == 250u);
  const uint8_t *ev = lqmStats + 0x18u;
  assert(ev[0x00u] == 1u && int32_t(erhai_sta_assoc_probe::readLe32(ev, 0x04u)) == -48);
  assert(ev[0x0bu] == 1u && ev[0x0eu] == 1u && ev[0x12u] == 1u);
  assert(erhai_sta_assoc_probe::readLe32(ev, 0x64u) == 0u);   // beaconsLost
  assert(erhai_sta_assoc_probe::readLe32(ev, 0x6cu) == 20u);  // beaconsExpected > beaconsLost -> updates ivar[+0x158]
  assert(erhai_sta_assoc_probe::readLe32(ev, 0x74u) == 251u); // rxFrames != 0 -> updates ivar[+0x158]
  assert(erhai_sta_assoc_probe::readLe32(ev, 0x78u) == 20u);  // beaconsReceived != 0 + [0x80]=1 -> updates ivar[+0x150]
  assert(ev[0x80u] == 1u && ev[0x230u] == 1u && ev[0x231u] == 1u);

  st.beaconInfoCalls = 3u;
  st.lqmStatsCalls = 4u;
  st.lqmEventsPosted = 5u;

  char summary[256] = {};
  formatStatusWith(st, [&](const char *fmt, auto... args) { snprintf(summary, sizeof summary, fmt, args...); });
  assert(strstr(summary, "en=1 ") != nullptr && strstr(summary, "eb=3 ") != nullptr &&
         strstr(summary, "bi=3 ") != nullptr && strstr(summary, "lq=4/5 ") != nullptr &&
         strstr(summary, "ck=2(t=8,l=16)") != nullptr && strstr(summary, "aux=7") != nullptr);

  // 9. M1e GET/SET 19 PowerSwitch state machine (default 1 -> SET 0 -> GET 0 -> SET 1 -> GET 1)
  PowerSwitch ps{};
  ps.init();
  uint32_t outRadios = 0, outState[4] = {9, 9, 9, 9}, primary = 9;
  ps.applyGet(1u, 1u, outRadios, outState);
  assert(outRadios == 1u && outState[0] == 1u);
  const uint32_t offReq[4] = {0u, 0u, 0u, 0u};
  assert(ps.applySet(1u, offReq, primary) && primary == 0u);
  ps.applyGet(1u, 1u, outRadios, outState);
  assert(outRadios == 1u && outState[0] == 0u);
  const uint32_t onReq[4] = {1u, 1u, 1u, 1u};
  assert(ps.applySet(1u, onReq, primary) && primary == 1u);
  ps.applyGet(1u, 1u, outRadios, outState);
  assert(outRadios == 1u && outState[0] == 1u && ps.setCalls == 2u);
  assert(!ps.applySet(0u, onReq, primary) && !ps.applySet(5u, onReq, primary) && !ps.applySet(1u, nullptr, primary));

  printf("test-wcl-join PASS: %s\n", summary);
  return 0;
}
