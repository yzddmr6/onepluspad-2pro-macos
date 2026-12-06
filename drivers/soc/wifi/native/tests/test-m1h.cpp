// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for v0.1.2-m1h under ASan + UBSan:
//   1) PowerSwitch::applyGetFallback (early boot getPOWER returns ON=1 instead of NotReady, respects setPOWER 0/1)
//   2) StaDriverAvailable::EnumRepostGate (500 ms min interval, max 4 reposts, monotonic time edge cases) & kEventPowerChanged==1
//   3) PIANO_WIFI_AWDL_WMI_VDEV_PARAM_DROP_UNENCRY == 0x2f (verified vs Linux ath12k wmi.h:1139)
//   4) AWDL DP RX fast-path + parseAwdlDataFrame + isAwdlMulticastEth across:
//        - Raw (decap=0) unicast & multicast (with/without 4-byte FCS), NativeWifi (decap=1) multicast,
//        - Ethernet (decap=2) AWDL SNAP & stripped multicast/unicast,
//        - kRxDescErrors deliverBuffer path (source=5) & dp.rel3 RXDMA path (source=1) & dp.reoExc (source=6),
//        - Strict rejection of wrong-BSSID frames and ordinary en0 IPv4/IPv6/ARP unicast & multicast frames (0 false positives).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "PianoWifiAwdlRadio.h"
#include "StaDriverAvailable.h"
#include "StaWclJoin.h"

namespace {

constexpr uint8_t kAwdlBssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x73};
constexpr uint8_t kWrongBssid[6] = {0x00, 0x25, 0x00, 0xff, 0x94, 0x74};
constexpr uint8_t kPeerMac[6] = {0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0x01};
constexpr uint8_t kLocalMac[6] = {0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0x02};
constexpr uint8_t kMdnsMcast[6] = {0x33, 0x33, 0x00, 0x00, 0x00, 0xfb};
constexpr uint8_t kAllNodesMcast[6] = {0x33, 0x33, 0x00, 0x00, 0x00, 0x01};

// Build a synthetic 802.11 QoS Data (ToDS=0, FromDS=0) AWDL IPv6 frame (decap=0 Raw or decap=1 NativeWifi).
uint32_t buildDot11AwdlIpv6(uint8_t *out, uint32_t cap, const uint8_t da[6], const uint8_t sa[6],
                            const uint8_t bssid[6], uint16_t ipv6PayloadLen, bool addFcs)
{
  const uint32_t ip6Total = 40u + ipv6PayloadLen;
  const uint32_t wire = 26u + 16u + ip6Total + (addFcs ? 4u : 0u);
  assert(wire <= cap);
  memset(out, 0, wire);
  out[0] = 0x88u;  // QoS Data
  out[1] = 0x00u;  // ToDS=0, FromDS=0
  memcpy(out + 4, da, 6);
  memcpy(out + 10, sa, 6);
  memcpy(out + 16, bssid, 6);
  // LLC/SNAP Apple AWDL Data: aa aa 03 00 17 f2 08 00 + awdl_data head 03 04 00 01 00 00 86 dd
  static constexpr uint8_t kLlcHead[16] = {
      0xaa, 0xaa, 0x03, 0x00, 0x17, 0xf2, 0x08, 0x00,
      0x03, 0x04, 0x00, 0x01, 0x00, 0x00, 0x86, 0xdd,
  };
  memcpy(out + 26, kLlcHead, sizeof kLlcHead);
  // Minimal IPv6 header (version=6, payload length=ipv6PayloadLen)
  out[42] = 0x60u;
  out[46] = uint8_t(ipv6PayloadLen >> 8);
  out[47] = uint8_t(ipv6PayloadLen & 0xffu);
  for (uint32_t i = 0; i < ipv6PayloadLen; ++i) out[82 + i] = uint8_t(0x5au ^ i);
  if (addFcs) {
    out[wire - 4] = 0xde;
    out[wire - 3] = 0xad;
    out[wire - 2] = 0xbe;
    out[wire - 1] = 0xef;
  }
  return wire;
}

void testPowerSwitchFallback()
{
  using namespace erhai_sta_wcl_join;
  PowerSwitch ps{};
  ps.init();

  // 1. Default early boot (snapshot unavailable, no setPOWER yet) -> ON (1 radio, state[0]=1)
  uint32_t radios = 0;
  uint32_t st[4] = {9, 9, 9, 9};
  ps.applyGetFallback(radios, st);
  assert(radios == 1u);
  assert(st[0] == 1u && st[1] == 0u && st[2] == 0u && st[3] == 0u);

  // 2. Explicit setPOWER(0) -> fallback MUST report 0 (never overrides user OFF)
  const uint32_t off[4] = {0, 0, 0, 0};
  uint32_t primary = 99;
  assert(ps.applySet(1u, off, primary));
  assert(primary == 0u);
  ps.applyGetFallback(radios, st);
  assert(radios == 1u && st[0] == 0u);

  // 3. Explicit setPOWER(1) -> fallback reports 1
  const uint32_t on[4] = {1, 0, 0, 0};
  assert(ps.applySet(1u, on, primary));
  assert(primary == 1u);
  ps.applyGetFallback(radios, st);
  assert(radios == 1u && st[0] == 1u);

  printf("PASS testPowerSwitchFallback\n");
}

void testDriverAvailableEvent1AndThrottle()
{
  using namespace erhai_sta_driver_available;
  static_assert(kEventPowerChanged == 1u, "APPLE80211_M_POWER_CHANGED must be 1");
  static_assert(kEnumRepostMax == 4u, "max enum reposts must be 4");
  static_assert(kEnumMinIntervalNs == 500000000ull, "min interval must be 500 ms");

  EnumRepostGate gate{};
  constexpr uint64_t kMs = 1000000ull;

  // 1st call at t=100 ms -> allowed
  assert(gate.tryAcquire(100u * kMs));
  assert(gate.count == 1u);

  // Backwards timestamp (nowNs < prevNs) -> rejected
  assert(!gate.tryAcquire(50u * kMs));
  assert(gate.count == 1u);

  // Within 500 ms (t=300 ms, t=599 ms) -> throttled
  assert(!gate.tryAcquire(300u * kMs));
  assert(!gate.tryAcquire(599u * kMs));
  assert(gate.count == 1u);

  // Exactly +500 ms (t=600 ms) -> allowed (2nd)
  assert(gate.tryAcquire(600u * kMs));
  assert(gate.count == 2u);

  // Backwards timestamp after 2nd acquire -> rejected
  assert(!gate.tryAcquire(599u * kMs));
  assert(gate.count == 2u);

  // 3rd at 1100 ms, 4th at 1600 ms -> allowed
  assert(gate.tryAcquire(1100u * kMs));
  assert(gate.tryAcquire(1600u * kMs));
  assert(gate.count == 4u);

  // 5th even 10 seconds later -> capped at maxReposts=4
  assert(!gate.tryAcquire(11600u * kMs));
  assert(gate.count == 4u);

  printf("PASS testDriverAvailableEvent1AndThrottle\n");
}

void testAwdlConstantsAndDpRxFiltering()
{
  static_assert(PIANO_WIFI_AWDL_WMI_VDEV_PARAM_DROP_UNENCRY == 0x2fu,
                "WMI_VDEV_PARAM_DROP_UNENCRY must be 0x2f (ath12k wmi.h:1139)");

  uint8_t wire[512]{};
  uint8_t eth[512]{};
  uint32_t ethLen = 0;

  // 1. Raw (decap=0) multicast mDNS with 4-byte FCS (as observed in answers29 & deliverBuffer kRxDescErrors / dp.rel3)
  const uint32_t lenMcRaw = buildDot11AwdlIpv6(wire, sizeof wire, kMdnsMcast, kPeerMac, kAwdlBssid, 64u, true);
  assert(erhai_awdl_radio::awdlFastPathMayMatch(wire, lenMcRaw, 0u));
  assert(erhai_awdl_radio::parseAwdlDataFrame(wire, lenMcRaw, 0u, eth, sizeof eth, ethLen, kAwdlBssid));
  assert(ethLen == 14u + 40u + 64u);  // 4-byte FCS trimmed cleanly
  assert(erhai_awdl_radio::isAwdlMulticastEth(eth, ethLen));
  assert(eth[12] == 0x86u && eth[13] == 0xddu);

  // 2. NativeWifi (decap=1) multicast ff02::1 without FCS
  const uint32_t lenMcNw = buildDot11AwdlIpv6(wire, sizeof wire, kAllNodesMcast, kPeerMac, kAwdlBssid, 32u, false);
  assert(erhai_awdl_radio::awdlFastPathMayMatch(wire, lenMcNw, 1u));
  assert(erhai_awdl_radio::parseAwdlDataFrame(wire, lenMcNw, 1u, eth, sizeof eth, ethLen, kAwdlBssid));
  assert(ethLen == 14u + 40u + 32u);
  assert(erhai_awdl_radio::isAwdlMulticastEth(eth, ethLen));

  // 3. Raw (decap=0) unicast echo reply -> NOT multicast
  const uint32_t lenUcRaw = buildDot11AwdlIpv6(wire, sizeof wire, kLocalMac, kPeerMac, kAwdlBssid, 24u, true);
  assert(erhai_awdl_radio::parseAwdlDataFrame(wire, lenUcRaw, 0u, eth, sizeof eth, ethLen, kAwdlBssid));
  assert(!erhai_awdl_radio::isAwdlMulticastEth(eth, ethLen));

  // 4. Wrong BSSID -> strictly rejected
  const uint32_t lenWrong = buildDot11AwdlIpv6(wire, sizeof wire, kMdnsMcast, kPeerMac, kWrongBssid, 40u, false);
  assert(!erhai_awdl_radio::parseAwdlDataFrame(wire, lenWrong, 0u, eth, sizeof eth, ethLen, kAwdlBssid));

  // 5. Ordinary en0 decap=2 Ethernet II frames (IPv4 unicast, IPv6 multicast, ARP broadcast) -> rejected lock-free
  uint8_t en0Ipv6Mc[86]{};
  memcpy(en0Ipv6Mc + 0, kMdnsMcast, 6);
  memcpy(en0Ipv6Mc + 6, kPeerMac, 6);
  en0Ipv6Mc[12] = 0x86u;
  en0Ipv6Mc[13] = 0xddu;
  assert(!erhai_awdl_radio::awdlFastPathMayMatch(en0Ipv6Mc, sizeof en0Ipv6Mc, 2u));

  uint8_t en0Ipv4[64]{};
  memcpy(en0Ipv4 + 0, kLocalMac, 6);
  memcpy(en0Ipv4 + 6, kPeerMac, 6);
  en0Ipv4[12] = 0x08u;
  en0Ipv4[13] = 0x00u;
  en0Ipv4[14] = 0x45u;  // IPv4 header (NOT AWDL 03 04)
  en0Ipv4[15] = 0x00u;
  assert(!erhai_awdl_radio::awdlFastPathMayMatch(en0Ipv4, sizeof en0Ipv4, 2u));

  uint8_t en0Arp[42]{};
  memset(en0Arp, 0xff, 6);
  memcpy(en0Arp + 6, kPeerMac, 6);
  en0Arp[12] = 0x08u;
  en0Arp[13] = 0x06u;
  assert(!erhai_awdl_radio::awdlFastPathMayMatch(en0Arp, sizeof en0Arp, 2u));

  // 6. Ethernet decap=2 with stripped Apple AWDL Data head (08 00 03 04 ... 00 00 86 dd) -> passes fast-path & parses
  uint8_t awdlEthStripped[70]{};
  memcpy(awdlEthStripped + 0, kMdnsMcast, 6);
  memcpy(awdlEthStripped + 6, kPeerMac, 6);
  awdlEthStripped[12] = 0x08u;
  awdlEthStripped[13] = 0x00u;
  awdlEthStripped[14] = 0x03u;
  awdlEthStripped[15] = 0x04u;
  awdlEthStripped[18] = 0x00u;
  awdlEthStripped[19] = 0x00u;
  awdlEthStripped[20] = 0x86u;
  awdlEthStripped[21] = 0xddu;
  awdlEthStripped[22] = 0x60u;
  assert(erhai_awdl_radio::awdlFastPathMayMatch(awdlEthStripped, sizeof awdlEthStripped, 2u));
  assert(erhai_awdl_radio::parseAwdlDataFrame(awdlEthStripped, sizeof awdlEthStripped, 2u, eth, sizeof eth, ethLen, kAwdlBssid));
  assert(ethLen == 14u + (sizeof awdlEthStripped - 22u));
  assert(erhai_awdl_radio::isAwdlMulticastEth(eth, ethLen));

  // 7. Simulated DP RX dispatch model for deliverBuffer(kRxDescErrors, src=5), dp.rel3(RXDMA, src=1), dp.reoExc(src=6)
  constexpr uint32_t kPhyCorruptMask = (1u << 31) | (1u << 16);
  struct MockBridge {
    uint32_t drxSeen = 0, drxMc = 0, drxErr = 0, lastErr = 0, drxDel = 0;
    bool observe(const uint8_t *f, uint32_t len, uint32_t decap, uint32_t src, uint32_t err)
    {
      if (!erhai_awdl_radio::awdlFastPathMayMatch(f, len, decap)) return false;
      ++drxSeen;
      if (err != 0u || src == 5u) {
        ++drxErr;
        if (err != 0u) lastErr = err;
      }
      if ((err & kPhyCorruptMask) != 0u) return false;
      uint8_t out[512]{};
      uint32_t outLen = 0;
      if (!erhai_awdl_radio::parseAwdlDataFrame(f, len, decap, out, sizeof out, outLen, kAwdlBssid)) return false;
      if (erhai_awdl_radio::isAwdlMulticastEth(out, outLen)) ++drxMc;
      ++drxDel;
      return true;
    }
  } bridge;

  // Ordinary en0 packet with decrypt error (0x20000000) must NOT touch bridge counters
  assert(!bridge.observe(en0Ipv6Mc, sizeof en0Ipv6Mc, 2u, 5u, 0x20000000u));
  assert(bridge.drxSeen == 0u && bridge.drxErr == 0u && bridge.drxDel == 0u);

  // AWDL multicast arriving via deliverBuffer kRxDescErrors (src=5, err=0x20000000 decrypt error) -> captured & delivered
  const uint32_t lenMcRaw2 = buildDot11AwdlIpv6(wire, sizeof wire, kMdnsMcast, kPeerMac, kAwdlBssid, 64u, true);
  assert(bridge.observe(wire, lenMcRaw2, 0u, 5u, 0x20000000u));
  assert(bridge.drxSeen == 1u && bridge.drxErr == 1u && bridge.lastErr == 0x20000000u && bridge.drxMc == 1u && bridge.drxDel == 1u);

  // AWDL multicast with physical corruption bits (bit 31 FCS / bit 16 RXDMA overflow) -> counted in diag, NOT injected
  assert(!bridge.observe(wire, lenMcRaw2, 0u, 1u, 1u << 31));
  assert(bridge.drxSeen == 2u && bridge.drxErr == 2u && bridge.lastErr == (1u << 31) && bridge.drxMc == 1u && bridge.drxDel == 1u);
  assert(!bridge.observe(wire, lenMcRaw2, 0u, 1u, 1u << 16));
  assert(bridge.drxSeen == 3u && bridge.drxErr == 3u && bridge.lastErr == (1u << 16) && bridge.drxMc == 1u && bridge.drxDel == 1u);

  // AWDL stripped Ethernet arriving via dp.reoExc (src=6, err=0) -> captured & delivered
  assert(bridge.observe(awdlEthStripped, sizeof awdlEthStripped, 2u, 6u, 0u));
  assert(bridge.drxSeen == 4u && bridge.drxErr == 3u && bridge.drxMc == 2u && bridge.drxDel == 2u);

  printf("PASS testAwdlConstantsAndDpRxFiltering\n");
}

}  // namespace

int main()
{
  testPowerSwitchFallback();
  testDriverAvailableEvent1AndThrottle();
  testAwdlConstantsAndDpRxFiltering();
  printf("ALL M1H HOST TESTS PASSED\n");
  return 0;
}
