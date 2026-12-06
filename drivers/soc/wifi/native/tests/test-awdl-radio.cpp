// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host UBSan unit tests for answers17-awdl-radio (PianoWifiAwdlRadio.h + StaAwdlControl.h + StaAwdlProbe.h).
#define ERHAI_STA_AWDL_CREATE 1
#define ERHAI_STA_AWDL_CONTROL 1
#define ERHAI_STA_AWDL_DUALBAND 1
#define ERHAI_STA_AWDL_CLAIM 1
#define ERHAI_STA_AWDL_RADIO 1

#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "PianoWifiAwdlRadio.h"
#include "StaAwdlControl.h"
#include "StaAwdlProbe.h"

// Re-use StaAwdlProbe.h without kernel IOKit headers by testing its radio additions directly.
static void testChannelMath()
{
  using namespace erhai_awdl_radio;
  assert(channelToFreqMHz(1) == 2412);
  assert(channelToFreqMHz(6) == 2437);
  assert(channelToFreqMHz(11) == 2462);
  assert(channelToFreqMHz(13) == 2472);
  assert(channelToFreqMHz(14) == 0);  // Japan-only, excluded
  assert(channelToFreqMHz(36) == 5180);
  assert(channelToFreqMHz(44) == 5220);
  assert(channelToFreqMHz(48) == 5240);
  assert(channelToFreqMHz(52) == 0);   // DFS excluded
  assert(channelToFreqMHz(100) == 0);  // DFS excluded
  assert(channelToFreqMHz(144) == 0);  // DFS excluded
  assert(channelToFreqMHz(149) == 5745);
  assert(channelToFreqMHz(165) == 5825);
  assert(channelToFreqMHz(0) == 0);

  assert(freqToChannel(2437) == 6);
  assert(freqToChannel(5220) == 44);
  assert(freqToChannel(5745) == 149);
  assert(freqToChannel(5955) == 0);

  assert(isOrdinaryFreq(2437));
  assert(isOrdinaryFreq(5220));
  assert(isOrdinaryFreq(5745));
  assert(!isOrdinaryFreq(5260));  // ch 52 DFS
  assert(!isOrdinaryFreq(5500));  // ch 100 DFS

  // 5 GHz social channel priority (answers18: smch=149 preferred over mch=6)
  assert(selectPreferredFreqMHz(6, 149) == 5745);
  assert(selectPreferredFreqMHz(6, 44) == 5220);
  assert(selectPreferredFreqMHz(149, 6) == 5745);
  assert(selectPreferredFreqMHz(6, 52) == 2437);  // DFS secondary rejected -> fallback to mch=6
  assert(selectPreferredFreqMHz(6, 0) == 2437);
  assert(selectPreferredFreqMHz(0, 0) == 2437);

  // 5 GHz VHT80 center frequency helper (UNII-1/2A/2C/3 + clean 20 MHz fallback on 2.4 GHz & ch 165)
  assert(vht80CenterFreqMHz(5180) == 5210);
  assert(vht80CenterFreqMHz(5200) == 5210);
  assert(vht80CenterFreqMHz(5220) == 5210);
  assert(vht80CenterFreqMHz(5240) == 5210);
  assert(vht80CenterFreqMHz(5260) == 5290);
  assert(vht80CenterFreqMHz(5320) == 5290);
  assert(vht80CenterFreqMHz(5500) == 5530);
  assert(vht80CenterFreqMHz(5580) == 5610);
  assert(vht80CenterFreqMHz(5660) == 5690);
  assert(vht80CenterFreqMHz(5745) == 5775);  // ch 149 -> ch 155 (5775 MHz)
  assert(vht80CenterFreqMHz(5765) == 5775);
  assert(vht80CenterFreqMHz(5785) == 5775);
  assert(vht80CenterFreqMHz(5805) == 5775);
  assert(vht80CenterFreqMHz(5825) == 0);     // ch 165 has no 80 MHz block -> 20 MHz fallback
  assert(vht80CenterFreqMHz(2412) == 0);     // 2.4 GHz -> 20 MHz fallback
  assert(vht80CenterFreqMHz(2437) == 0);
  assert(vht80CenterFreqMHz(5185) == 0);     // invalid / non-20-MHz-aligned
  assert(vht80CenterFreqMHz(5750) == 0);
  assert(vht80CenterFreqMHz(0) == 0);

  // answers19/20: patchStartScanFlags verifies tag 0x04d and ORs word 14 scan_ctrl_flags + word 34 scan_ctrl_flags_ext
  uint8_t scanBuf[4 + 4 + 39 * 4]{};
  uint32_t tlvHdr = (0x04du << 16) | (39u * 4u);
  uint32_t baseFlags = 0x11u;
  memcpy(scanBuf + 4, &tlvHdr, 4);
  memcpy(scanBuf + 8 + 14 * 4, &baseFlags, 4);
  assert(patchStartScanFlags(
      scanBuf, sizeof scanBuf,
      PIANO_WIFI_AWDL_SCAN_FILTER_PROMISCUOS | PIANO_WIFI_AWDL_SCAN_OFFCHAN_MGMT_TX,
      PIANO_WIFI_AWDL_SCAN_EXT_FILTER_PUBLIC_ACTION | PIANO_WIFI_AWDL_SCAN_EXT_P2P_SCAN));
  uint32_t patched = 0, patchedExt = 0;
  memcpy(&patched, scanBuf + 8 + 14 * 4, 4);
  memcpy(&patchedExt, scanBuf + 8 + 34 * 4, 4);
  assert(patched == 0x2111u);
  assert(patchedExt == 0x00100004u);
  // Reject bad tag or truncated buffer (including too short for word 34)
  uint32_t badHdr = (0x04eu << 16) | (39u * 4u);
  memcpy(scanBuf + 4, &badHdr, 4);
  assert(!patchStartScanFlags(scanBuf, sizeof scanBuf, 0x2100u, 0x00100004u));
  uint32_t shortHdr = (0x04du << 16) | (20u * 4u);
  memcpy(scanBuf + 4, &shortHdr, 4);
  assert(!patchStartScanFlags(scanBuf, sizeof scanBuf, 0x2100u, 0x00100004u));
  assert(patchStartScanCtrlFlags(scanBuf, sizeof scanBuf, 0x2100u));  // word 14 only still ok when tlvLen >= 15*4
  memcpy(scanBuf + 4, &tlvHdr, 4);
  assert(!patchStartScanFlags(scanBuf, 40u, 0x2100u, 0x00100004u));
}

static void testActionFrameBuildAndParse()
{
  using namespace erhai_awdl_radio;
  const uint8_t localMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  const uint8_t bssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
  uint8_t tlvs[139];
  for (size_t i = 0; i < sizeof tlvs; ++i) tlvs[i] = static_cast<uint8_t>(i ^ 0x5au);

  uint8_t frame[PIANO_WIFI_AWDL_MAX_FRAME_BYTES]{};
  const uint32_t len = buildAwdlActionFrame(frame, sizeof frame, localMac, bssid, 0x123u, 0u /* PSF */,
                                            0x11223344u, 0x55667788u, tlvs, sizeof tlvs);
  assert(len == 24u + 16u + 139u);
  assert(frame[0] == 0xd0 && frame[1] == 0x00);
  for (int i = 0; i < 6; ++i) assert(frame[4 + i] == 0xff);
  assert(memcmp(frame + 10, localMac, 6) == 0);
  assert(memcmp(frame + 16, bssid, 6) == 0);
  assert(frame[22] == 0x30 && frame[23] == 0x12);  // (0x123 << 4) = 0x1230
  assert(frame[24] == 0x7f && frame[25] == 0x00 && frame[26] == 0x17 && frame[27] == 0xf2);
  assert(frame[28] == 0x08 && frame[29] == 0x10 && frame[30] == 0x00 && frame[31] == 0x00);
  uint32_t phyTx = 0, tgtTx = 0;
  memcpy(&phyTx, frame + 32, 4);
  memcpy(&tgtTx, frame + 36, 4);
  assert(phyTx == 0x11223344u && tgtTx == 0x55667788u);
  assert(memcmp(frame + 40, tlvs, sizeof tlvs) == 0);

  uint8_t sub = 0xff;
  assert(isAppleAwdlActionFrame(frame, len, sub) && sub == 0u);

  // MIF (subtype=3)
  frame[30] = 3u;
  assert(isAppleAwdlActionFrame(frame, len, sub) && sub == 3u);

  // Negative cases: short, wrong subtype, protected, fragmented, wrong OUI
  assert(!isAppleAwdlActionFrame(frame, 39u, sub));
  frame[0] = 0x80;
  assert(!isAppleAwdlActionFrame(frame, len, sub));
  frame[0] = 0xd0;
  frame[1] = 0x40;  // protected
  assert(!isAppleAwdlActionFrame(frame, len, sub));
  frame[1] = 0x00;
  frame[22] |= 0x01;  // fragment != 0
  assert(!isAppleAwdlActionFrame(frame, len, sub));
  frame[22] &= ~0x0fu;
  frame[26] = 0x18;  // wrong OUI
  assert(!isAppleAwdlActionFrame(frame, len, sub));
  frame[26] = 0x17;
  assert(isAppleAwdlActionFrame(frame, len, sub));

  // Capacity rejection
  assert(buildAwdlActionFrame(frame, 100, localMac, bssid, 1, 0, 0, 0, tlvs, sizeof tlvs) == 0);
  assert(buildAwdlActionFrame(frame, sizeof frame, localMac, bssid, 1, 0, 0, 0, tlvs, 0) == 0);
}

static void testActFrmHdrAndRxRing()
{
  using namespace erhai_awdl_radio;
  const uint8_t peerMac[6] = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01};
  const uint8_t bssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
  uint8_t tlvs[64];
  for (size_t i = 0; i < sizeof tlvs; ++i) tlvs[i] = static_cast<uint8_t>(i + 1);

  uint8_t frame[256]{};
  const uint32_t len = buildAwdlActionFrame(frame, sizeof frame, peerMac, bssid, 7u, 0u, 100u, 200u, tlvs, sizeof tlvs);
  assert(len == 104u);

  RxRing ring{};
  for (uint32_t i = 0; i < RxRing::kSlots; ++i) {
    assert(ring.push(frame, len, 6u, -52 - int32_t(i), 1000000ull + i));
  }
  assert(ring.count == RxRing::kSlots && ring.enqueued == RxRing::kSlots && ring.dropped == 0);
  // Overflow push is dropped cleanly
  assert(!ring.push(frame, len, 6u, -50, 2000000ull));
  assert(ring.dropped == 1);
  // Short frame rejected cleanly
  assert(!ring.push(frame, 20u, 6u, -50, 2000000ull));
  assert(ring.dropped == 2);

  for (uint32_t i = 0; i < RxRing::kSlots; ++i) {
    assert(ring.pop(ring.drainScratch));
    assert(ring.drainScratch.bodyLen == len - 24u);
    assert(memcmp(ring.drainScratch.body, frame + 24, len - 24u) == 0);
    // Verify 72-byte apple80211_act_frm_hdr fields
    assert(memcmp(ring.drainScratch.actHdr + 0x00, peerMac, 6) == 0);
    for (int j = 0; j < 6; ++j) assert(ring.drainScratch.actHdr[0x06 + j] == 0xff);
    uint32_t ch = 0;
    uint64_t fwTs = 0, hostTs = 0;
    int32_t rssi = 0;
    memcpy(&ch, ring.drainScratch.actHdr + 0x10, 4);
    memcpy(&fwTs, ring.drainScratch.actHdr + 0x18, 8);
    memcpy(&hostTs, ring.drainScratch.actHdr + 0x20, 8);
    memcpy(&rssi, ring.drainScratch.actHdr + 0x2c, 4);
    assert(ch == 6u);
    assert(fwTs == 1000000ull + i && hostTs == 1000000ull + i);
    assert(rssi == -52 - int32_t(i));
  }
  assert(!ring.pop(ring.drainScratch));
}

static void testControlExtensions()
{
  using namespace erhai_sta_awdl_control;
  State s{};
  uint8_t secBuf[8]{};
  storeU32(secBuf, 0x00, 1u);
  storeU32(secBuf, 0x04, 44u);
  assert(handleSetSecondaryMasterChannel(s, secBuf));
  assert(s.secondaryMasterChannel == 44u);

  uint8_t oobBuf[16]{};
  assert(handleSetOobAutoRequest(s, oobBuf));
  assert(handleSetOobAutoRequest(s, oobBuf));
  assert(!handleSetOobAutoRequest(s, nullptr));
  assert(handleSetAwdlAdvertisers(s, oobBuf));
  assert(!handleSetAwdlAdvertisers(s, nullptr));
  assert(s.oobSet == 2u && s.advSet == 1u && s.nullArgs == 2u);

  // 151 setAWDL_SYNC_FRAME_TEMPLATE pointer extraction: +0x00 ver, +0x04 len, +0x08 const uint8_t *
  uint8_t payload[139]{};
  payload[0] = 0x12;
  payload[138] = 0x34;
  struct {
    uint32_t version;
    uint32_t length;
    const uint8_t *ptr;
  } tpl{1u, 139u, payload};
  const uint8_t *outPtr = nullptr;
  uint32_t outLen = 0;
  assert(handleSetSyncFrameTemplate(s, &tpl));
  assert(s.tplLastLen == 139u);
  assert(extractSyncFrameTemplate(&tpl, outPtr, outLen));
  assert(outPtr == payload && outLen == 139u);

  tpl.length = 0;
  assert(!extractSyncFrameTemplate(&tpl, outPtr, outLen));
  tpl.length = 600;
  assert(!extractSyncFrameTemplate(&tpl, outPtr, outLen));
  tpl.length = 139;
  tpl.ptr = nullptr;
  assert(!extractSyncFrameTemplate(&tpl, outPtr, outLen));

  char summary[512]{};
  formatSummary(s, summary, sizeof summary);
  assert(strstr(summary, "smch=0/1(v=44)") != nullptr);
  assert(strstr(summary, "oob=2 adv=1") != nullptr);
  assert(strstr(summary, "tpl=1(len=139)") != nullptr);
}

static void testProbeVifState()
{
  using namespace erhai_sta_awdl_probe;
  State s{};
  uint8_t dummy[20]{};
  assert(observeVifState(s, nullptr) == kIOReturnBadArgument);
  assert(observeVifState(s, dummy) == kIOReturnSuccess);
  assert(observeVifState(s, dummy) == kIOReturnSuccess);
  assert(observeVifState(s, dummy) == kIOReturnSuccess);
  assert(s.vifState == 3u && s.vifStateNull == 1u);
  char buf[512]{};
  formatStatusWith(s, [&](const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
  });
  assert(strstr(buf, "vif_state=3") != nullptr);
}

static void testSyncTlvsAndPromiscCmd()
{
  using namespace erhai_awdl_radio;
  // 1. WMI_PDEV_SET_RX_FILTER_PROMISCUOUS_CMDID (0x04033, tag 0x2ba, 2 words)
  uint8_t cmd[16]{};
  assert(buildPdevSetRxFilterPromiscuous(cmd, 15u, 0u, true) == 0u);
  assert(buildPdevSetRxFilterPromiscuous(cmd, sizeof cmd, 0u, true) == 16u);
  uint32_t w0 = 0, w1 = 0, w2 = 0, w3 = 0;
  memcpy(&w0, cmd + 0, 4);
  memcpy(&w1, cmd + 4, 4);
  memcpy(&w2, cmd + 8, 4);
  memcpy(&w3, cmd + 12, 4);
  assert(w0 == 0x04033u && w1 == ((0x02bau << 16) | 8u) && w2 == 0u && w3 == 1u);
  assert(buildPdevSetRxFilterPromiscuous(cmd, sizeof cmd, 0u, false) == 16u);
  memcpy(&w3, cmd + 12, 4);
  assert(w3 == 0u);

  // 2. Operating classes
  assert(awdlOpClassForChannel(6u) == 0x51u);
  assert(awdlOpClassForChannel(44u) == 0x80u);
  assert(awdlOpClassForChannel(149u) == 0x80u);
  assert(awdlOpClassForChannel(0u) == 0x00u);

  // 3. Synthetic 151 template containing TLV 6 (len 9) + TLV 21 (len 2) -> total 17 bytes, missing TLV 4/5/18
  uint8_t staticTpl[17]{};
  staticTpl[0] = 6u;
  staticTpl[1] = 9u;
  staticTpl[2] = 0u;
  staticTpl[12] = 21u;
  staticTpl[13] = 2u;
  staticTpl[14] = 0u;
  staticTpl[15] = 0x41u;
  staticTpl[16] = 0x01u;
  assert(awdlTlvChainHasType(staticTpl, sizeof staticTpl, 6u));
  assert(awdlTlvChainHasType(staticTpl, sizeof staticTpl, 21u));
  assert(!awdlTlvChainHasType(staticTpl, sizeof staticTpl, 4u));
  assert(!awdlTlvChainHasType(staticTpl, sizeof staticTpl, 5u));
  assert(!awdlTlvChainHasType(staticTpl, sizeof staticTpl, 18u));

  char sum[64]{};
  assert(summarizeAwdlTlvChain(staticTpl, sizeof staticTpl, sum, sizeof sum) == 2u);
  assert(strcmp(sum, "6:9,21:2") == 0);

  // 4. Full PSF assembly prepends TLV 4 (76) + TLV 5 (24) + TLV 18 (44) before staticTpl (17)
  const uint8_t localMac[6] = {0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0xee};
  const uint8_t bssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
  uint8_t frame[PIANO_WIFI_AWDL_MAX_FRAME_BYTES]{};
  // nowUs = 1000 * 1024 us => totalTu = 1000 => nextAwSeq = 62, elapsedInEaw = 40, txDownCounter = 24, remainingAw = 0
  const uint64_t nowUs = 1000ull * 1024ull;
  const uint32_t flen = buildAwdlSyncActionFrame(frame, sizeof frame, localMac, bssid, 149u, 0x42u, 0u,
                                                 nowUs, staticTpl, sizeof staticTpl);
  assert(flen == 40u + 76u + 24u + 44u + sizeof staticTpl);
  uint8_t sub = 0xffu;
  assert(isAppleAwdlActionFrame(frame, flen, sub) && sub == 0u);
  // Check TLV 4 at offset 40
  const uint8_t *tlv4 = frame + 40;
  assert(tlv4[0] == 4u && tlv4[1] == 73u && tlv4[2] == 0u);
  assert(tlv4[3] == 149u && tlv4[6] == 149u);
  assert(tlv4[4] == 24u && tlv4[5] == 0u);      // tx_down_counter = 24
  assert(tlv4[8] == 16u && tlv4[9] == 0u);      // aw_period = 16
  assert(tlv4[10] == 110u && tlv4[11] == 0u);   // af_period = 110
  assert(tlv4[12] == 0x00u && tlv4[13] == 0x18u);  // flags = 0x1800
  assert(tlv4[18] == 0u && tlv4[19] == 0u);     // remaining_aw_length = 0 (elapsed 40 >= 16)
  assert(memcmp(tlv4 + 24, localMac, 6) == 0);  // master_addr
  assert(tlv4[30] == 4u);                       // presence_mode = 4
  assert(tlv4[32] == 62u && tlv4[33] == 0u);    // next_aw_seq = 62
  assert(tlv4[36] == 15u && tlv4[37] == 3u && tlv4[39] == 3u && tlv4[40] == 0xffu && tlv4[41] == 0xffu);
  for (uint32_t i = 0; i < 16u; ++i) {
    assert(tlv4[42u + i * 2u] == 149u && tlv4[43u + i * 2u] == 0x80u);
  }
  // Check TLV 5 at offset 116
  const uint8_t *tlv5 = frame + 40 + 76;
  assert(tlv5[0] == 5u && tlv5[1] == 21u && tlv5[2] == 0u);
  assert(memcmp(tlv5 + 8, localMac, 6) == 0);
  uint32_t m1 = 0, m2 = 0;
  memcpy(&m1, tlv5 + 14, 4);
  memcpy(&m2, tlv5 + 18, 4);
  assert(m1 == 60u && m2 == 60u);
  // Check TLV 18 at offset 140
  const uint8_t *tlv18 = frame + 40 + 76 + 24;
  assert(tlv18[0] == 18u && tlv18[1] == 41u && tlv18[2] == 0u);
  assert(tlv18[3] == 15u && tlv18[4] == 3u && tlv18[9] == 149u && tlv18[10] == 0x80u);
  // Check staticTpl appended right after TLV 18
  assert(memcmp(frame + 40 + 76 + 24 + 44, staticTpl, sizeof staticTpl) == 0);
  // Full TLV chain in frame+40 parses cleanly as 4:73,5:21,18:41,6:9,21:2
  assert(summarizeAwdlTlvChain(frame + 40, flen - 40, sum, sizeof sum) == 5u);
  assert(strcmp(sum, "4:73,5:21,18:41,6:9,21:2") == 0);

  // 5. Non-duplication guard: if template already contains TLV 4, do not prepend TLV 4 again
  const uint32_t flen2 = buildAwdlSyncActionFrame(frame, sizeof frame, localMac, bssid, 149u, 0x43u, 3u,
                                                  nowUs, frame + 40, 76u);
  assert(flen2 == 40u + 24u + 44u + 76u);
  assert(isAppleAwdlActionFrame(frame, flen2, sub) && sub == 3u);

  // 6. Self-verification mirroring 26C5035r IO80211AWDLPeerManager / IO80211AWDLPeer exact parser assertions:
  //    real 139 B template (6:9,24:40,12:47,7:9,17:14,21:2) -> 323 B full frame
  uint8_t realTpl[139]{};
  uint32_t off = 0;
  const struct { uint8_t t; uint16_t l; } kRealTlvs[] = {
      {6, 9}, {24, 40}, {12, 47}, {7, 9}, {17, 14}, {21, 2},
  };
  for (const auto &e : kRealTlvs) {
    realTpl[off] = e.t;
    realTpl[off + 1] = uint8_t(e.l & 0xffu);
    realTpl[off + 2] = uint8_t(e.l >> 8);
    off += 3u + e.l;
  }
  assert(off == 139u);
  const uint32_t flen323 = buildAwdlSyncActionFrame(frame, sizeof frame, localMac, bssid, 149u, 0x1u, 0u,
                                                    nowUs, realTpl, sizeof realTpl);
  assert(flen323 == 323u);
  // Mirror 26C5035r actionFrameHasCorrectOUI (+24 body, len >= 0x10, [1..5] = 00 17 f2 08 !=0)
  const uint8_t *body = frame + 24;
  assert(flen323 - 24u >= 0x10u);
  assert(body[0] == 0x7fu && body[1] == 0x00u && body[2] == 0x17u && body[3] == 0xf2u && body[4] == 0x08u && body[5] != 0u);
  // Mirror 26C5035r parseAwdlSyncParamsTlv (+40 TLV4: len>=0x2a, [0x0e]==0x10, [0x1e]!=0)
  const uint8_t *pT4 = frame + 40;
  assert(PIANO_WIFI_AWDL_TLV4_BYTES >= 0x2au);
  assert((uint16_t(pT4[0x0e]) | (uint16_t(pT4[0x0f]) << 8)) == 0x10u);
  assert(pT4[0x1e] != 0u);
  // Mirror 26C5035r parseAwdlChanSeqFromSyncParamsTLV ([0x24]+1 <= 0x20, [0x25]==3 -> 2 B/slot, rem >= 2*(count+1))
  const uint32_t cnt = uint32_t(pT4[0x24]) + 1u;
  assert(cnt == 16u && cnt <= 0x20u && pT4[0x25] == 3u);
  assert(PIANO_WIFI_AWDL_TLV4_BYTES - 0x2au >= cnt * 2u);
  // Mirror 26C5035r parseAwdlElectionParamsV1 (+116 TLV5: len>=0x18)
  const uint8_t *pT5 = frame + 40 + 76;
  assert(pT5[0] == 5u && PIANO_WIFI_AWDL_TLV5_BYTES >= 0x18u);
  // Mirror 26C5035r isValidChanSeqTlv (+140 TLV18: len>=9, payload>=6, count<=0x1f)
  const uint8_t *pT18 = frame + 40 + 76 + 24;
  assert(pT18[0] == 18u && PIANO_WIFI_AWDL_TLV18_BYTES >= 9u && pT18[3] <= 0x1fu);
}

static void testAwdlDataCodecAndRing()
{
  using namespace erhai_awdl_radio;
  const uint8_t dstMac[6] = {0x33, 0x33, 0x00, 0x00, 0x00, 0xfb};
  const uint8_t srcMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  const uint8_t bssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};

  // Build Ethernet II IPv6 frame (14 B hdr + 48 B payload = 62 B)
  uint8_t eth[62]{};
  memcpy(eth + 0, dstMac, 6);
  memcpy(eth + 6, srcMac, 6);
  eth[12] = 0x86u;
  eth[13] = 0xddu;
  eth[14] = 0x60u;
  for (uint32_t i = 15; i < sizeof eth; ++i) eth[i] = uint8_t(i ^ 0xa5u);

  // 1. TX wrap -> 40 + 48 = 88 B NativeWifi 802.11 Data frame
  uint8_t wire[PIANO_WIFI_AWDL_MAX_DATA_WIRE_BYTES]{};
  const uint32_t wlen = buildAwdlDataFrame(wire, sizeof wire, eth, sizeof eth, srcMac, bssid, 0x321u, 0x1234u);
  assert(wlen == 40u + 48u);
  assert(wire[0] == 0x08u && wire[1] == 0x00u);  // Data, ToDS=0, FromDS=0
  assert(memcmp(wire + 4, dstMac, 6) == 0);
  assert(memcmp(wire + 10, srcMac, 6) == 0);
  assert(memcmp(wire + 16, bssid, 6) == 0);
  assert(wire[22] == 0x10u && wire[23] == 0x32u);
  assert(isAwdlDataLlcAndHead(wire + 24));
  assert(wire[34] == 0x34u && wire[35] == 0x12u);  // awdlSeq LE
  assert(wire[38] == 0x86u && wire[39] == 0xddu);  // etherType BE

  // 2. RX decode: NativeWifi (decap=1) & Raw (decap=0) round-trip exact match
  uint8_t decoded[PIANO_WIFI_AWDL_MAX_DATA_ETH_BYTES]{};
  uint32_t dlen = 0u;
  assert(parseAwdlDataFrame(wire, wlen, 1u, decoded, sizeof decoded, dlen, bssid));
  assert(dlen == sizeof eth && memcmp(decoded, eth, sizeof eth) == 0);
  assert(parseAwdlDataFrame(wire, wlen, 0u, decoded, sizeof decoded, dlen, bssid));
  assert(dlen == sizeof eth && memcmp(decoded, eth, sizeof eth) == 0);

  // 2b. RX decode: Raw (decap=0) with valid IPv6 header (payload_len=8 -> ip6Total=48) + 4-byte 802.11 FCS tail trimmed cleanly
  uint8_t ethIp6[62]{};
  memcpy(ethIp6, eth, sizeof ethIp6);
  ethIp6[14] = 0x60u;
  ethIp6[18] = 0x00u; ethIp6[19] = 0x08u;  // ip6_plen = 8 -> total IPv6 = 48 B, eth = 62 B
  uint8_t wireFcs[128]{};
  const uint32_t wlenIp6 = buildAwdlDataFrame(wireFcs, sizeof wireFcs, ethIp6, sizeof ethIp6, srcMac, bssid, 0x322u, 0x1235u);
  assert(wlenIp6 == 88u);
  wireFcs[wlenIp6 + 0] = 0xdeu; wireFcs[wlenIp6 + 1] = 0xadu;
  wireFcs[wlenIp6 + 2] = 0xbeu; wireFcs[wlenIp6 + 3] = 0xefu;
  assert(parseAwdlDataFrame(wireFcs, wlenIp6 + 4u, 0u, decoded, sizeof decoded, dlen, bssid));
  assert(dlen == sizeof ethIp6 && memcmp(decoded, ethIp6, sizeof ethIp6) == 0);
  // Without FCS on Raw (decap=0), exact length is preserved without over-trimming
  assert(parseAwdlDataFrame(wireFcs, wlenIp6, 0u, decoded, sizeof decoded, dlen, bssid));
  assert(dlen == sizeof ethIp6 && memcmp(decoded, ethIp6, sizeof ethIp6) == 0);

  // 3. RX decode: QoS Data (FC=0x88, +2 B QoS ctrl) AND QoS + 2 B NativeWifi alignment pad
  uint8_t qosWire[128]{};
  memcpy(qosWire, wire, 24);
  qosWire[0] = 0x88u;
  qosWire[24] = 0x00u; qosWire[25] = 0x00u;
  memcpy(qosWire + 26, wire + 24, wlen - 24);
  assert(parseAwdlDataFrame(qosWire, wlen + 2u, 1u, decoded, sizeof decoded, dlen, bssid));
  assert(dlen == sizeof eth && memcmp(decoded, eth, sizeof eth) == 0);

  uint8_t qosPadWire[128]{};
  memcpy(qosPadWire, qosWire, 26);
  qosPadWire[26] = 0x00u; qosPadWire[27] = 0x00u;
  memcpy(qosPadWire + 28, wire + 24, wlen - 24);
  assert(parseAwdlDataFrame(qosPadWire, wlen + 4u, 1u, decoded, sizeof decoded, dlen, bssid));
  assert(dlen == sizeof eth && memcmp(decoded, eth, sizeof eth) == 0);

  // 4. RX decode: 802.3 (decap=3) with LLC/SNAP + awdl_data, AND Ethernet (decap=2) with 0x0800 + awdl_data
  uint8_t dot3[128]{};
  memcpy(dot3 + 0, dstMac, 6);
  memcpy(dot3 + 6, srcMac, 6);
  dot3[12] = 0x00u; dot3[13] = 64u;
  memcpy(dot3 + 14, wire + 24, wlen - 24);
  assert(parseAwdlDataFrame(dot3, 14u + wlen - 24u, 3u, decoded, sizeof decoded, dlen, bssid));
  assert(dlen == sizeof eth && memcmp(decoded, eth, sizeof eth) == 0);

  uint8_t ethStrip[128]{};
  memcpy(ethStrip + 0, dstMac, 6);
  memcpy(ethStrip + 6, srcMac, 6);
  ethStrip[12] = 0x08u; ethStrip[13] = 0x00u;
  memcpy(ethStrip + 14, wire + 32, wlen - 32);
  assert(parseAwdlDataFrame(ethStrip, 14u + wlen - 32u, 2u, decoded, sizeof decoded, dlen, bssid));
  assert(dlen == sizeof eth && memcmp(decoded, eth, sizeof eth) == 0);

  // 5. Negative cases: normal en0 IPv4 packet (0x0800 + 0x45) MUST NOT match AWDL; wrong BSSID MUST NOT match
  uint8_t ipv4[64]{};
  ipv4[12] = 0x08u; ipv4[13] = 0x00u; ipv4[14] = 0x45u; ipv4[15] = 0x00u;
  assert(!parseAwdlDataFrame(ipv4, sizeof ipv4, 2u, decoded, sizeof decoded, dlen, bssid));
  wire[16] = 0x01u;
  assert(!parseAwdlDataFrame(wire, wlen, 1u, decoded, sizeof decoded, dlen, bssid));

  // 6. DataTxRing push/pop & overflow
  DataTxRing txRing{};
  for (uint32_t i = 0; i < DataTxRing::kSlots; ++i) assert(txRing.push(eth, sizeof eth));
  assert(!txRing.push(eth, sizeof eth));
  DataTxSlot slot{};
  for (uint32_t i = 0; i < DataTxRing::kSlots; ++i) {
    assert(txRing.pop(slot) && slot.length == sizeof eth && memcmp(slot.eth, eth, sizeof eth) == 0);
  }
  assert(!txRing.pop(slot));
}

static void testTdlsBuildersAndNdpMatch()
{
  using namespace erhai_awdl_radio;
  const uint8_t peerMac[6] = {0x02, 0xaa, 0xbb, 0x12, 0x34, 0x56};
  const uint8_t localMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  const uint8_t bssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};

  // 1. WMI_TDLS_SET_STATE_CMDID (0x20001, tag 0x00cc, 64 B payload -> 72 B total)
  uint8_t stateCmd[128]{};
  assert(buildTdlsSetStateCmd(stateCmd, 71u, 1u, PIANO_WIFI_AWDL_WMI_TDLS_STATE_ENABLE_PASSIVE) == 0u);
  const uint32_t slen = buildTdlsSetStateCmd(stateCmd, sizeof stateCmd, 1u, PIANO_WIFI_AWDL_WMI_TDLS_STATE_ENABLE_PASSIVE);
  assert(slen == 72u);
  uint32_t cmdId = 0, tlvHdr = 0, vdev = 0, state = 0;
  memcpy(&cmdId, stateCmd + 0, 4);
  memcpy(&tlvHdr, stateCmd + 4, 4);
  memcpy(&vdev, stateCmd + 8, 4);
  memcpy(&state, stateCmd + 12, 4);
  assert(cmdId == 0x20001u && tlvHdr == ((0x00ccu << 16) | 64u) && vdev == 1u && state == 1u);

  // 2. WMI_TDLS_PEER_UPDATE_CMDID (0x20002, fixed 0x00cd/16B + caps 0x00cf/76B + empty array 0x000c/0B = 108 B)
  uint8_t updCmd[160]{};
  assert(buildTdlsPeerUpdateCmd(updCmd, 107u, 1u, peerMac, 1u, 0x80u) == 0u);
  const uint32_t ulen = buildTdlsPeerUpdateCmd(updCmd, sizeof updCmd, 1u, peerMac,
                                               PIANO_WIFI_AWDL_WMI_TDLS_PEER_CONNECTED, 0x80u);
  assert(ulen == 108u);
  uint32_t uCmd = 0, uHdr = 0, uVdev = 0, uState = 0, cHdr = 0, peerOp = 0, selfOp = 0, aHdr = 0;
  memcpy(&uCmd, updCmd + 0, 4);
  memcpy(&uHdr, updCmd + 4, 4);
  memcpy(&uVdev, updCmd + 8, 4);
  memcpy(&uState, updCmd + 20, 4);
  memcpy(&cHdr, updCmd + 24, 4);
  memcpy(&peerOp, updCmd + 28 + 12, 4);
  memcpy(&selfOp, updCmd + 28 + 16, 4);
  memcpy(&aHdr, updCmd + 104, 4);
  assert(uCmd == 0x20002u && uHdr == ((0x00cdu << 16) | 16u) && uVdev == 1u && uState == 1u);
  assert(memcmp(updCmd + 12, peerMac, 6) == 0);
  assert(cHdr == ((0x00cfu << 16) | 76u) && peerOp == 0x80u && selfOp == 0x80u);
  assert(aHdr == ((0x000cu << 16) | 0u));

  // 3. patchPeerCreateType on synthetic assocBuildPeerCreate buffer
  uint8_t pcBuf[32]{};
  const uint32_t pcCmd = 0x06001u, pcHdr = (0x0065u << 16) | 16u;
  memcpy(pcBuf + 0, &pcCmd, 4);
  memcpy(pcBuf + 4, &pcHdr, 4);
  assert(patchPeerCreateType(pcBuf, sizeof pcBuf, PIANO_WIFI_AWDL_WMI_PEER_TYPE_TDLS));
  uint32_t pt = 0;
  memcpy(&pt, pcBuf + 20, 4);
  assert(pt == 2u);
  // Reject wrong command or tag
  const uint32_t badCmd = 0x06002u;
  memcpy(pcBuf + 0, &badCmd, 4);
  assert(!patchPeerCreateType(pcBuf, sizeof pcBuf, 2u));

  // 4. IPv6 solicited-node multicast matching & Addr1 override in buildAwdlDataFrame
  const uint8_t snMatch[6] = {0x33, 0x33, 0xff, 0x12, 0x34, 0x56};
  const uint8_t snMiss[6] = {0x33, 0x33, 0xff, 0x12, 0x34, 0x57};
  const uint8_t allNodes[6] = {0x33, 0x33, 0x00, 0x00, 0x00, 0x01};
  assert(isIpv6SolicitedNodeForPeer(snMatch, peerMac));
  assert(!isIpv6SolicitedNodeForPeer(snMiss, peerMac));
  assert(!isIpv6SolicitedNodeForPeer(allNodes, peerMac));

  uint8_t eth[62]{};
  memcpy(eth + 0, snMatch, 6);
  memcpy(eth + 6, localMac, 6);
  eth[12] = 0x86u;
  eth[13] = 0xddu;
  uint8_t wire[128]{};
  const uint32_t wlen = buildAwdlDataFrame(wire, sizeof wire, eth, sizeof eth, localMac, bssid, 10u, 20u, peerMac);
  assert(wlen == 40u + 48u);
  assert(memcmp(wire + 4, peerMac, 6) == 0);   // Addr1 rewritten to unicast peer MAC
  assert(memcmp(wire + 10, localMac, 6) == 0);
  assert(memcmp(wire + 16, bssid, 6) == 0);

  // 5. Raw 802.11 QoS Data builder (FC=0x0088, 26 B QoS hdr + 8 B LLC + 8 B awdl_data = 42 B + payload)
  uint8_t rawUcast[128]{};
  const uint32_t rulen = buildAwdlRawQosDataFrame(rawUcast, sizeof rawUcast, eth, sizeof eth, localMac, bssid, 11u, 21u, peerMac);
  assert(rulen == 42u + 48u);
  assert(rawUcast[0] == 0x88u && rawUcast[1] == 0x00u);   // QoS Data, ToDS=0, FromDS=0
  assert(memcmp(rawUcast + 4, peerMac, 6) == 0);          // Unicast Addr1 preserved
  assert(rawUcast[24] == 0x00u && rawUcast[25] == 0x00u); // QoS Control: TID=0, Normal Ack
  assert(isAwdlDataLlcAndHead(rawUcast + 26));
  uint8_t decRaw[128]{};
  uint32_t decRawLen = 0u;
  assert(parseAwdlDataFrame(rawUcast, rulen, 0u, decRaw, sizeof decRaw, decRawLen, bssid));
  assert(decRawLen == sizeof eth && memcmp(decRaw + 0, peerMac, 6) == 0 && memcmp(decRaw + 6, localMac, 6) == 0);

  uint8_t rawMcast[128]{};
  const uint32_t rmlen = buildAwdlRawQosDataFrame(rawMcast, sizeof rawMcast, eth, sizeof eth, localMac, bssid, 12u, 22u, nullptr);
  assert(rmlen == 42u + 48u);
  assert(rawMcast[0] == 0x88u && rawMcast[1] == 0x00u);
  assert(memcmp(rawMcast + 4, snMatch, 6) == 0);          // Multicast Addr1 preserved
  assert(rawMcast[24] == 0x20u && rawMcast[25] == 0x00u); // QoS Control: TID=0, No Ack for multicast
}

static void testDataWmiPipelineAndFullMtu()
{
  using namespace erhai_awdl_radio;
  // 1. 64-slot DataTxRing + lossless peek()/consume() backpressure semantics
  static DataTxRing ring{};
  ring = DataTxRing{};
  uint8_t tiny[20]{};
  tiny[12] = 0x86u;
  tiny[13] = 0xddu;
  for (uint32_t i = 0; i < DataTxRing::kSlots; ++i) {
    tiny[14] = static_cast<uint8_t>(i);
    assert(ring.push(tiny, sizeof tiny));
  }
  assert(ring.count == 64u);
  assert(!ring.push(tiny, sizeof tiny));  // Full at 64
  DataTxSlot peeked{};
  assert(ring.peek(peeked) && peeked.length == sizeof tiny && peeked.eth[14] == 0u);
  assert(ring.count == 64u);  // peek() does NOT drop on credit backpressure
  assert(ring.peek(peeked) && peeked.eth[14] == 0u);
  assert(ring.consume() && ring.count == 63u);
  assert(ring.pop(peeked) && peeked.eth[14] == 1u && ring.count == 62u);

  // 2. 6-slot concurrent DataWmiPipeline: allocation, disjoint descId, out-of-order completion, timeout & stale reject
  DataWmiPipeline<6> pipe{};
  uint32_t descs[6]{};
  for (uint32_t i = 0; i < 6u; ++i) {
    uint32_t slot = 99u;
    assert(pipe.findFreeSlot(slot) && slot == i);
    descs[i] = makeDataWmiDescId(slot, static_cast<uint16_t>(100u + i));
    assert(isDataWmiDescId(descs[i]));
    assert((descs[i] & 0xc000u) == 0xc000u);  // Strictly disjoint from 0x8000 PSF/MIF & 1..0x7fff WifiSta
    assert(dataWmiDescSlot(descs[i]) == slot);
    assert(pipe.markInFlight(slot, descs[i], (i % 2u) ? 2u : 1u, 100u + i * 250u, 1000ull + i * 10ull));
  }
  assert(pipe.activeCount() == 6u);
  uint32_t noSlot = 99u;
  assert(!pipe.findFreeSlot(noSlot));  // 7th rejected while all 6 in flight

  // Complete slot 3 out-of-order
  uint32_t cKind = 0u, cLen = 0u;
  assert(pipe.complete(descs[3], cKind, cLen));
  assert(cKind == 2u && cLen == 850u && pipe.activeCount() == 5u);
  // Duplicate completion rejected
  assert(!pipe.complete(descs[3], cKind, cLen));
  // Non-data descId (PSF/MIF 0x8001, WifiSta 0x0042) rejected
  assert(!pipe.complete(0x8001u, cKind, cLen));
  assert(!pipe.complete(0x0042u, cKind, cLen));

  // Reallocate freed slot 3 with a new generation
  uint32_t reused = 99u;
  assert(pipe.findFreeSlot(reused) && reused == 3u);
  const uint32_t newDesc3 = makeDataWmiDescId(3u, 500u);
  assert(newDesc3 != descs[3]);
  assert(pipe.markInFlight(3u, newDesc3, 2u, 1524u, 1200ull));
  // Stale completion for old generation on slot 3 MUST NOT corrupt new slot 3!
  assert(!pipe.complete(descs[3], cKind, cLen));
  assert(pipe.activeCount() == 6u);

  // Timeout reclamation at now = 1525 ms (timeout = 500 ms -> slots 0,1,2 at 1000,1010,1020 expire; slots 3,4,5 survive)
  assert(pipe.reclaimTimeouts(1525ull, 500u) == 3u);
  assert(pipe.activeCount() == 3u);
  // Stale completion for timed-out slot 0 rejected cleanly
  assert(!pipe.complete(descs[0], cKind, cLen));
  // Active full-MTU slot 3 still completes accurately
  assert(pipe.complete(newDesc3, cKind, cLen) && cKind == 2u && cLen == 1524u);
  assert(pipe.activeCount() == 2u);

  // 3. Full-MTU 1,484 B IPv6 (1,498 B Ethernet II -> 1,524 B 802.11 Data wire frame) build & Raw+FCS RX roundtrip
  const uint8_t peerMac[6] = {0x02, 0xaa, 0xbb, 0x12, 0x34, 0x56};
  const uint8_t localMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  const uint8_t bssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
  uint8_t fullEth[14u + 1484u]{};  // 1498 B Ethernet II (1484 B IPv6 MTU)
  memcpy(fullEth + 0, peerMac, 6);
  memcpy(fullEth + 6, localMac, 6);
  fullEth[12] = 0x86u;
  fullEth[13] = 0xddu;
  // Valid IPv6 header with payload length = 1484 - 40 = 1444 B
  fullEth[14] = 0x60u;
  fullEth[18] = static_cast<uint8_t>((1444u >> 8) & 0xffu);
  fullEth[19] = static_cast<uint8_t>(1444u & 0xffu);
  for (uint32_t i = 54u; i < sizeof fullEth; ++i) fullEth[i] = static_cast<uint8_t>((i * 37u) ^ 0xa5u);

  uint8_t wire[2048]{};
  const uint32_t wlen = buildAwdlDataFrame(wire, sizeof wire, fullEth, sizeof fullEth, localMac, bssid, 77u, 88u);
  assert(wlen == 1524u);  // 24 B dot11 + 8 B LLC + 8 B awdl_data + 1484 B IPv6
  assert(wlen <= PIANO_WIFI_AWDL_MAX_DATA_WIRE_BYTES);
  assert(wire[0] == 0x08u && wire[1] == 0x00u);
  assert(memcmp(wire + 4, peerMac, 6) == 0);
  assert(memcmp(wire + 10, localMac, 6) == 0);
  assert(memcmp(wire + 16, bssid, 6) == 0);

  // Append synthetic 4 B FCS to emulate HAL_RX_DECAP_RAW (0) full-MTU frame (1528 B) and roundtrip decode
  wire[wlen + 0] = 0xde;
  wire[wlen + 1] = 0xad;
  wire[wlen + 2] = 0xbe;
  wire[wlen + 3] = 0xef;
  uint8_t decoded[PIANO_WIFI_AWDL_MAX_DATA_ETH_BYTES]{};
  uint32_t decLen = 0u;
  assert(parseAwdlDataFrame(wire, wlen + 4u, 0u, decoded, sizeof decoded, decLen, bssid));
  assert(decLen == sizeof fullEth);
  assert(memcmp(decoded, fullEth, sizeof fullEth) == 0);
}

static void testSyncFrameConsistencyWithAppleTemplate()
{
  using namespace erhai_awdl_radio;
  const uint8_t localMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  const uint8_t bssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};

  // Simulate Apple IO80211AWDLPeerManager's static template containing TLV 24 (Election Params v2)
  // and TLV 21 (Version) without TLV 4/5/18.
  uint8_t appleTpl[48]{};
  appleTpl[0] = 24u;  // AWDL_ELECTION_PARAMETERS_V2_TLV
  appleTpl[1] = 40u;
  appleTpl[2] = 0u;
  appleTpl[3] = 0x55u;
  appleTpl[43] = 21u;  // AWDL_VERSION_TLV
  appleTpl[44] = 2u;
  appleTpl[45] = 0u;
  appleTpl[46] = 0x41u;
  appleTpl[47] = 0x01u;

  const uint64_t nowUs = 1000ull * 1024ull;
  uint8_t outFrame[PIANO_WIFI_AWDL_MAX_FRAME_BYTES]{};
  const uint32_t outLen = buildAwdlSyncActionFrame(outFrame, sizeof outFrame, localMac, bssid, 149u, 2u, 0u, nowUs,
                                                   appleTpl, sizeof appleTpl);
  assert(outLen == 40u + PIANO_WIFI_AWDL_TLV4_BYTES + PIANO_WIFI_AWDL_TLV5_BYTES + PIANO_WIFI_AWDL_TLV18_BYTES +
                       sizeof appleTpl);

  const uint8_t *t4 = outFrame + 40u;
  const uint8_t *t5 = outFrame + 40u + PIANO_WIFI_AWDL_TLV4_BYTES;
  const uint8_t *tplOut = outFrame + 40u + PIANO_WIFI_AWDL_TLV4_BYTES + PIANO_WIFI_AWDL_TLV5_BYTES +
                          PIANO_WIFI_AWDL_TLV18_BYTES;
  // Synthesized TLV 4 & TLV 5 remain self-consistent (localMac, distancetop=0, metric=60) and preserve Apple TLV 24 verbatim.
  assert(t4[0] == 4u && t4[3] == 149u && t4[6] == 149u);
  assert(memcmp(t4 + 24u, localMac, 6) == 0);
  assert(t5[0] == 5u && t5[6] == 0u);
  assert(memcmp(t5 + 8u, localMac, 6) == 0);
  assert(memcmp(tplOut, appleTpl, sizeof appleTpl) == 0);
}

int main()
{
  testChannelMath();
  testActionFrameBuildAndParse();
  testActFrmHdrAndRxRing();
  testControlExtensions();
  testProbeVifState();
  testSyncTlvsAndPromiscCmd();
  testAwdlDataCodecAndRing();
  testTdlsBuildersAndNdpMatch();
  testDataWmiPipelineAndFullMtu();
  testSyncFrameConsistencyWithAppleTemplate();
  puts("test-awdl-radio: PASS");
  return 0;
}
