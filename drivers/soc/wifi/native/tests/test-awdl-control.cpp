// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host UBSan unit test for StaAwdlControl.h (answers14 --sta-awdl-control).
#include "StaAwdlControl.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main()
{
  using namespace erhai_sta_awdl_control;
  State s{};

  // Null argument guards
  assert(!handleSetBssid(s, nullptr));
  assert(!handleSetSyncEnabled(s, nullptr));
  assert(!handleGetSyncEnabled(s, nullptr));
  assert(!handleGetPeerCacheMaxSize(s, nullptr));
  assert(!handleGetSecondaryPayloadCaps(s, nullptr));
  assert(!handleSetSyncState(s, nullptr));
  assert(!handleSetPeerTrafficReg(s, nullptr));
  assert(s.nullArgs == 7);

  // 125: AWDL_BSSID (16 B: +0x00 ver, +0x04 bssid[6], +0x0a old[6])
  uint8_t bssidBuf[16]{};
  uint32_t ver = 1;
  memcpy(bssidBuf, &ver, 4);
  const uint8_t sampleBssid[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  memcpy(bssidBuf + 0x04, sampleBssid, 6);
  assert(handleSetBssid(s, bssidBuf));
  assert(s.bssidSet == 1 && s.bssidNz == 1);

  // 122: AWDL_ELECTION_ID (8 B)
  uint8_t eidIn[8]{}, eidOut[8]{};
  uint32_t eidVal = 0x12345678u;
  memcpy(eidIn + 4, &eidVal, 4);
  assert(handleSetElectionId(s, eidIn));
  assert(handleGetElectionId(s, eidOut));
  uint32_t gotEid = 0;
  memcpy(&gotEid, eidOut + 4, 4);
  assert(gotEid == eidVal);

  // 126: AWDL_ELECTION_METRIC (12 B)
  uint8_t metIn[12]{}, metOut[12]{};
  uint32_t metVal = 420u;
  memcpy(metIn + 4, &metVal, 4);
  metIn[8] = 1;
  assert(handleSetElectionMetric(s, metIn));
  assert(handleGetElectionMetric(s, metOut));
  uint32_t gotMet = 0;
  memcpy(&gotMet, metOut + 4, 4);
  assert(gotMet == metVal && metOut[8] == 1);

  // 130: PEER_CACHE_MAXIMUM_SIZE (8 B, must be 1..8)
  uint8_t pcBuf[8]{};
  assert(handleGetPeerCacheMaxSize(s, pcBuf));
  uint32_t pcVer = 0, pcMax = 0;
  memcpy(&pcVer, pcBuf, 4);
  memcpy(&pcMax, pcBuf + 4, 4);
  assert(pcVer == 1 && pcMax == 8);

  // 132: AWDL_MASTER_CHANNEL (8 B)
  uint8_t mchIn[8]{}, mchOut[8]{};
  uint32_t ch = 149u;
  memcpy(mchIn + 4, &ch, 4);
  assert(handleSetMasterChannel(s, mchIn));
  assert(handleGetMasterChannel(s, mchOut));
  uint32_t gotCh = 0;
  memcpy(&gotCh, mchOut + 4, 4);
  assert(gotCh == 149u);

  // 134: AWDL_SYNC_STATE (20 B: +0x04 state, +0x08 bssid[6], +0x10 flags)
  uint8_t ssIn[20]{}, ssOut[20]{};
  uint32_t ssVal = 1u, ssFlags = 1u;
  memcpy(ssIn + 0x04, &ssVal, 4);
  memcpy(ssIn + 0x08, sampleBssid, 6);
  memcpy(ssIn + 0x10, &ssFlags, 4);
  assert(handleSetSyncState(s, ssIn));
  assert(handleGetSyncState(s, ssOut));
  uint32_t gotSs = 0, gotFlags = 0;
  memcpy(&gotSs, ssOut + 0x04, 4);
  memcpy(&gotFlags, ssOut + 0x10, 4);
  assert(gotSs == 1u && gotFlags == 1u && memcmp(ssOut + 0x08, sampleBssid, 6) == 0);

  // 117: AWDL_SYNC_ENABLED (12 B: +0x08 enabled)
  uint8_t senIn[12]{}, senOut[12]{};
  uint32_t enVal = 1u;
  memcpy(senIn + 0x08, &enVal, 4);
  assert(handleSetSyncEnabled(s, senIn));
  assert(handleGetSyncEnabled(s, senOut));
  uint32_t gotEn = 0;
  memcpy(&gotEn, senOut + 0x08, 4);
  assert(gotEn == 1u);

  // 136: AWDL_PRESENCE_MODE (8 B)
  uint8_t presIn[8]{}, presOut[8]{};
  uint32_t pmode = 4u;
  memcpy(presIn + 4, &pmode, 4);
  assert(handleSetPresenceMode(s, presIn));
  assert(handleGetPresenceMode(s, presOut));
  uint32_t gotPmode = 0;
  memcpy(&gotPmode, presOut + 4, 4);
  assert(gotPmode == 4u);

  // 213: AWDL_MIN_RATE (8 B: +0x04 u8)
  uint8_t mrIn[8]{}, mrOut[8]{};
  mrIn[4] = 12;
  assert(handleSetMinRate(s, mrIn));
  assert(handleGetMinRate(s, mrOut));
  assert(mrOut[4] == 12);

  // 341: AWDL_AF_SECONDARY_PAYLOAD_CAPABILITIES (8 B: u16 ver=1, u16 len=8, u8 cap=0)
  uint8_t capOut[8];
  memset(capOut, 0xff, sizeof capOut);
  assert(handleGetSecondaryPayloadCaps(s, capOut));
  uint16_t cver = 0, clen = 0;
  memcpy(&cver, capOut, 2);
  memcpy(&clen, capOut + 2, 2);
  assert(cver == 1 && clen == 8 && capOut[4] == 0);

  // 135, 118, 116, 129, 151, 155, 164, 143, 205, 208, 220, 414, 418
  uint8_t scratch[32]{};
  assert(handleSetElectionRssiThresholds(s, scratch));
  assert(handleGetElectionRssiThresholds(s, scratch));
  assert(handleSetExtensionParams(s, scratch));
  assert(handleGetExtensionParams(s, scratch));
  assert(handleSetSyncParams(s, scratch));
  assert(handleGetSyncParams(s, scratch));
  assert(handleSetChanSeq(s, scratch));
  assert(handleGetChanSeq(s, scratch));
  assert(handleSetSyncFrameTemplate(s, scratch));
  assert(handleSetElectionParams(s, scratch));
  assert(handleGetElectionParams(s, scratch));
  assert(handleSetPeerTrafficReg(s, scratch));
  assert(handleSetPeerCacheControl(s, scratch));
  assert(handleSetSecondaryMasterChannel(s, scratch));
  assert(handleGetSecondaryMasterChannel(s, scratch));
  assert(handleSetAfTxMode(s, scratch));
  assert(handleGetAfTxMode(s, scratch));
  assert(handleSetEncryptionType(s, scratch));
  assert(handleGetEncryptionType(s, scratch));
  assert(handleSetP2pCoexProtection(s, scratch));
  assert(handleSetPsfDwell(s, scratch));

  // Verify sanitized summary contains counters and NEVER leaks sample BSSID bytes
  char summary[512]{};
  const size_t n = formatSummary(s, summary, sizeof summary);
  assert(n > 0 && n < sizeof summary);
  assert(strstr(summary, "bssid=1 bssid_nz=1") != nullptr);
  assert(strstr(summary, "mch=1/1(v=149)") != nullptr);
  assert(strstr(summary, "sstate=1/1(v=1)") != nullptr);
  assert(strstr(summary, "sen=1/1(v=1)") != nullptr);
  assert(strstr(summary, "pres=1/1(v=4)") != nullptr);
  assert(strstr(summary, "minr=1/1(v=12)") != nullptr);
  assert(strstr(summary, "tpl=1") != nullptr);
  assert(strstr(summary, "ptr=1") != nullptr);
  assert(strstr(summary, "cap=1 pcmax=1 pcctrl=1 coex=1 psf=1") != nullptr);
  assert(strstr(summary, "11:22") == nullptr);
  assert(strstr(summary, "33:44") == nullptr);
  printf("test-awdl-control PASS: %s\n", summary);
  return 0;
}
