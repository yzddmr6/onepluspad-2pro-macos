// SPDX-License-Identifier: BSD-2-Clause-Patent
// C ABI and pure-C++ helpers bridging ErhaiAppleAwdlInterface (IO80211AWDLProtocol)
// to PianoWifi's WCN7860 second STA vdev bound directly to Apple's universal AWDL BSSID
// (00:25:00:ff:94:73) via VDEV_CREATE(STA) + 12 setup params (9 kStaParams + 3 BMISS guards)
// + PEER_CREATE(BSSID) + VDEV_START(5745 MHz) + PEER_ASSOC + VDEV_UP(BSSID) + AUTHORIZE,
// transmitting complete 323 B Apple AWDL PSF/MIF (TLV 4+5+18+151) and receiving in-BSS
// Filter-Pass Broadcast-DA Vendor Action (0xd0/0x7f) frames via WMI_MGMT_RX_EVENTID
// for answers22-awdl-radio6.
// Zero static __DATA; fully host-testable under UBSan.
#ifndef PIANO_WIFI_AWDL_RADIO_H
#define PIANO_WIFI_AWDL_RADIO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  PIANO_WIFI_AWDL_RADIO_VERSION = 12,
  PIANO_WIFI_AWDL_MAX_TPL_BYTES = 512,
  PIANO_WIFI_AWDL_MAX_FRAME_BYTES = 768,
  PIANO_WIFI_AWDL_MAX_DATA_ETH_BYTES = 1518,
  PIANO_WIFI_AWDL_MAX_DATA_WIRE_BYTES = 1600,
  PIANO_WIFI_AWDL_DATA_LLC_BYTES = 8,
  PIANO_WIFI_AWDL_DATA_HDR_BYTES = 8,
  PIANO_WIFI_AWDL_DOT11_HDR_BYTES = 24,
  PIANO_WIFI_AWDL_DOT11_QOS_HDR_BYTES = 26,
  // 16-byte Apple AWDL Action header: Category(1) + OUI(3) + Type(1) + Ver(1) + Subtype(1) + Rsv(1)
  // + PhyTxTime(4) + TargetTxTime(4). Matches WifiAwdlPeer.h (>= 40 B total) & 26C5035r actionFrameHasCorrectOUI (>= 0x10).
  PIANO_WIFI_AWDL_FIXED_HDR_BYTES = 16,
  PIANO_WIFI_AWDL_MIN_RX_BYTES = 40,
  // 72-byte apple80211_act_frm_hdr (verified in 26C5035r isValidAF >= 0x48 & postAFToP2pd 0x48 copy).
  PIANO_WIFI_AWDL_ACT_FRM_HDR_BYTES = 0x48,
  // Linux ath12k wmi.h:3534 & 3539 scan_ctrl_flags bits (retained for pure-C++ helper compatibility)
  PIANO_WIFI_AWDL_SCAN_FILTER_PROMISCUOS = 0x0100u,
  PIANO_WIFI_AWDL_SCAN_OFFCHAN_MGMT_TX = 0x2000u,
  PIANO_WIFI_AWDL_SCAN_EXT_FILTER_PUBLIC_ACTION = 0x00000004u,
  PIANO_WIFI_AWDL_SCAN_EXT_P2P_SCAN = 0x00100000u,
  // OnePlus SM8750 / Linux ath12k wmi.h:1139 WMI_VDEV_PARAM_DROP_UNENCRY (0x2f, right before TX_ENCAP_TYPE 0x30):
  PIANO_WIFI_AWDL_WMI_VDEV_PARAM_DROP_UNENCRY = 0x2fu,
  // OnePlus SM8750 WCN7860 wmi_unified.h VDEV BMISS guard params (00:25:00:ff:94:73 sends Action, not Beacons):
  PIANO_WIFI_AWDL_WMI_VDEV_PARAM_BMISS_COUNT_MAX = 0x11u,
  PIANO_WIFI_AWDL_WMI_VDEV_PARAM_BMISS_FIRST_BCNT = 0x12u,
  PIANO_WIFI_AWDL_WMI_VDEV_PARAM_BMISS_FINAL_BCNT = 0x13u,
  // Retained WMI RX promiscuous constants (tested in answers21)
  PIANO_WIFI_AWDL_WMI_CMD_PDEV_SET_RX_FILTER_PROMISCUOUS = 0x04033u,
  PIANO_WIFI_AWDL_WMI_TAG_PDEV_SET_RX_FILTER_PROMISCUOUS = 0x02bau,
  PIANO_WIFI_AWDL_WMI_PDEV_PARAM_SET_PROMISC_MODE = 0x62u,
  // OnePlus SM8750 WCN7860 WMI TDLS constants (oneplus_wmi_unified.h & wmi_tlv_defs.h):
  //   WMI_CMD_GRP_START_ID(WMI_GRP_TDLS=0x20) = (0x20 << 12) | 1 = 0x20001
  PIANO_WIFI_AWDL_WMI_PEER_TYPE_TDLS = 2u,
  PIANO_WIFI_AWDL_WMI_CMD_TDLS_SET_STATE = 0x20001u,
  PIANO_WIFI_AWDL_WMI_CMD_TDLS_PEER_UPDATE = 0x20002u,
  PIANO_WIFI_AWDL_WMI_EVT_TDLS_PEER = 0x20001u,
  PIANO_WIFI_AWDL_WMI_TAG_TDLS_SET_STATE = 0x00ccu,
  PIANO_WIFI_AWDL_WMI_TAG_TDLS_PEER_UPDATE = 0x00cdu,
  PIANO_WIFI_AWDL_WMI_TAG_TDLS_PEER_CAPS = 0x00cfu,
  PIANO_WIFI_AWDL_WMI_TAG_ARRAY_STRUCT = 0x000cu,
  PIANO_WIFI_AWDL_WMI_TDLS_STATE_ENABLE_PASSIVE = 1u,
  PIANO_WIFI_AWDL_WMI_TDLS_PEER_CONNECTED = 1u,
  // Core firmware-synthesized Apple AWDL TLV sizes (SEEMOO owl + 26C5035r parseAwdlSyncParamsTlv/ElectionV1/ChanSeq):
  //   TLV 4  Synchronization Parameters (36 B fixed + 38 B opclass chanseq + 2 B pad = 76 B, len = 73)
  //   TLV 5  Election Parameters v1     (3 B TL + 21 B payload = 24 B, len = 21)
  //   TLV 18 Channel Sequence           (3 B TL + 38 B opclass chanseq + 3 B pad = 44 B, len = 41)
  PIANO_WIFI_AWDL_CHANSEQ_BYTES = 38,
  PIANO_WIFI_AWDL_TLV4_BYTES = 76,
  PIANO_WIFI_AWDL_TLV5_BYTES = 24,
  PIANO_WIFI_AWDL_TLV18_BYTES = 44,
};

struct piano_wifi_awdl_radio_rx {
  const uint8_t *frame;  // Full 802.11 Management Action frame starting at 0xd0
  uint32_t length;
  uint32_t freq_mhz;
  uint32_t channel;
  int32_t rssi_dbm;
  uint64_t host_ts_us;
};

struct piano_wifi_awdl_radio_client {
  uint32_t version;
  void *context;
  // Invoked on PianoWifi's WMI worker thread. Copy synchronously; never call back into PianoWifi here.
  void (*rx_action)(void *context, const struct piano_wifi_awdl_radio_rx *pkt);
  // Invoked on PianoWifi's DP worker thread for decoded AWDL Data frames (standard Ethernet II).
  void (*rx_data)(void *context, const uint8_t *ethernet, uint32_t length);
};

struct piano_wifi_awdl_radio_config {
  uint32_t version;
  uint8_t sync_enabled;
  uint8_t has_mac;
  uint8_t has_bssid;
  uint8_t reserved;
  uint8_t local_mac[6];
  uint8_t bssid[6];
  uint32_t master_channel;
  uint32_t secondary_channel;
};

struct piano_wifi_awdl_radio_stats {
  uint32_t vdev_phase;
  uint32_t vdev_id;
  uint32_t freq_mhz;
  uint32_t channel;
  uint32_t fw_status;
  uint32_t sync_enabled;
  uint32_t tpl_len;
  uint32_t vdev_starts;
  uint32_t vdev_ups;
  uint32_t peer_created;
  uint32_t peer_deleted;
  uint32_t peer_assoc_conf;
  uint32_t vdev_roam_seen;
  uint32_t tx_submitted;
  uint32_t tx_mif_submitted;
  uint32_t tx_psf_len;
  uint32_t tx_compl_seen;
  uint32_t tx_any_compl;
  uint32_t tx_compl_parse_fail;
  uint32_t tx_acked;
  uint32_t tx_failed;
  uint32_t tx_timeout;
  uint32_t tx_bundle_seen;
  uint32_t tx_freq_zero;
  uint32_t last_tx_status;
  uint32_t last_compl_desc;
  uint32_t last_unexp_evt;
  uint32_t rx_mgmt_total;
  uint32_t rx_bcn;
  uint32_t rx_prb;
  uint32_t rx_action_total;
  uint32_t rx_other;
  uint32_t rx_bad_act;
  uint32_t last_bad_status;
  uint32_t last_act_cat;
  uint32_t last_act_oui;
  uint32_t rx_awdl_total;
  uint32_t rx_awdl_psf;
  uint32_t rx_awdl_mif;
  uint32_t rx_self_skipped;
  uint32_t rx_cb_delivered;
  uint32_t last_rx_channel;
  int32_t last_rx_rssi;
  // Data-plane TX/RX X-ray telemetry (answers23-awdl-radio7)
  uint32_t data_tx_enq;
  uint32_t data_tx_drop;
  uint32_t data_tx_sent;
  uint32_t data_tx_no_peer;
  uint32_t data_tx_ring_err;
  uint32_t dp_tx_acked;
  uint32_t dp_tx_nack;
  uint32_t dp_tx_fwrel;
  uint32_t dp_tx_last_src;
  uint32_t dp_tx_last_rsn;
  uint32_t dp_rx_seen;
  uint32_t dp_rx_nwifi;
  uint32_t dp_rx_rxdma;
  uint32_t dp_rx_last_decap;
  uint32_t dp_rx_last_src_err;
  uint32_t data_rx_awdl;
  uint32_t data_rx_self_skip;
  uint32_t data_rx_delivered;
  // Data TX unicast/NDP & WBM2SW0 completion X-ray telemetry (answers26-awdl-radio10)
  uint32_t peer_mac_learned;
  uint32_t data_tx_unicast;
  uint32_t data_tx_ndp_conv;
  uint32_t data_tx_mcast;
  uint32_t dp_tx_ucast_ack;
  uint32_t dp_tx_ucast_nack;
  uint32_t dp_tx_last_tries;
  uint32_t dp_tx_last_rssi;
  // Multi-slot WMI Data TX pipeline & full-MTU telemetry (answers29-awdl-radio13)
  uint32_t dp_tx_max_len;
  uint32_t dp_tx_big_ack;
  uint32_t dp_tx_credit_waits;
  uint32_t dp_tx_peak_inflight;
};

int piano_wifi_awdl_radio_attach(const struct piano_wifi_awdl_radio_client *client);
void piano_wifi_awdl_radio_detach(void *context);
void piano_wifi_awdl_radio_set_config(const struct piano_wifi_awdl_radio_config *cfg);
void piano_wifi_awdl_radio_set_template(const uint8_t *tlvs, uint32_t length);
int piano_wifi_awdl_radio_send_data(const uint8_t *ethernet, uint32_t length);
int piano_wifi_awdl_radio_get_stats(struct piano_wifi_awdl_radio_stats *out);
void piano_wifi_awdl_radio_get_dp_diag(uint32_t *rx_mcast, uint32_t *rx_err, uint32_t *last_rx_err);

#ifdef __cplusplus
}  // extern "C"

namespace erhai_awdl_radio {

// Ordinary non-DFS US/FCC channels only (never start a transmitter on a passive or DFS channel).
inline uint32_t channelToFreqMHz(uint32_t ch)
{
  if (ch >= 1 && ch <= 13) return 2407u + ch * 5u;
  if (ch == 36 || ch == 40 || ch == 44 || ch == 48) return 5000u + ch * 5u;
  if (ch == 149 || ch == 153 || ch == 157 || ch == 161 || ch == 165) return 5000u + ch * 5u;
  return 0;
}

inline uint32_t freqToChannel(uint32_t freq)
{
  if (freq >= 2412 && freq <= 2472 && ((freq - 2407) % 5) == 0) return (freq - 2407) / 5;
  if (freq >= 5180 && freq <= 5825 && ((freq - 5000) % 5) == 0) return (freq - 5000) / 5;
  return 0;
}

inline bool isOrdinaryFreq(uint32_t freq)
{
  return (freq >= 2412 && freq <= 2472) || (freq >= 5180 && freq <= 5240) || (freq >= 5745 && freq <= 5825);
}

// Prefer 5 GHz non-DFS AWDL social channel (e.g. smch=149 -> 5745 MHz or 44 -> 5220 MHz) over 2.4 GHz ch 6
// when STA is idle, matching modern Mac/iPhone AirDrop/AWDL behavior.
inline uint32_t selectPreferredFreqMHz(uint32_t masterCh, uint32_t secondaryCh)
{
  const uint32_t fSec = channelToFreqMHz(secondaryCh);
  const uint32_t fMas = channelToFreqMHz(masterCh);
  if (fSec >= 5000u) return fSec;
  if (fMas >= 5000u) return fMas;
  if (fMas != 0u) return fMas;
  if (fSec != 0u) return fSec;
  return 2437u;
}

// IEEE 802.11ac 5 GHz 80 MHz segment center frequency for a primary 20 MHz frequency.
// Returns 0 for 2.4 GHz or 5 GHz channels without an 80 MHz block (e.g. ch 165 / 5825 MHz).
inline uint32_t vht80CenterFreqMHz(uint32_t freqMhz)
{
  if (freqMhz >= 5180u && freqMhz <= 5240u && ((freqMhz - 5180u) % 20u) == 0u) return 5210u;
  if (freqMhz >= 5260u && freqMhz <= 5320u && ((freqMhz - 5260u) % 20u) == 0u) return 5290u;
  if (freqMhz >= 5500u && freqMhz <= 5560u && ((freqMhz - 5500u) % 20u) == 0u) return 5530u;
  if (freqMhz >= 5580u && freqMhz <= 5640u && ((freqMhz - 5580u) % 20u) == 0u) return 5610u;
  if (freqMhz >= 5660u && freqMhz <= 5720u && ((freqMhz - 5660u) % 20u) == 0u) return 5690u;
  if (freqMhz >= 5745u && freqMhz <= 5805u && ((freqMhz - 5745u) % 20u) == 0u) return 5775u;
  return 0u;
}

// Safely OR extra scan_ctrl_flags (word 14) and scan_ctrl_flags_ext (word 34) into a built
// WMI_START_SCAN_CMD (tag 0x04d, 39 fixed words), leaving WifiWmi.h untouched.
inline bool patchStartScanFlags(uint8_t *buf, uint32_t length, uint32_t extraFlags, uint32_t extraFlagsExt)
{
  // Layout: 4 B WMI cmd header + 4 B TLV header (tag in bits 31:16, len in bits 15:0) + 39*4 B fixed struct.
  constexpr uint32_t kHdrOff = 4u;
  constexpr uint32_t kFixedOff = 8u;
  constexpr uint32_t kFlagsOff = kFixedOff + 14u * 4u;
  constexpr uint32_t kFlagsExtOff = kFixedOff + 34u * 4u;
  constexpr uint32_t kTagStartScanCmd = 0x04du;
  const uint32_t minWords = extraFlagsExt ? 35u : 15u;
  if (!buf || length < kFixedOff + minWords * 4u) return false;
  uint32_t tlvHdr = 0;
  __builtin_memcpy(&tlvHdr, buf + kHdrOff, sizeof tlvHdr);
  const uint32_t tag = tlvHdr >> 16;
  const uint32_t tlvLen = tlvHdr & 0xffffu;
  if (tag != kTagStartScanCmd || tlvLen < minWords * 4u || kFixedOff + tlvLen > length) return false;
  if (extraFlags) {
    uint32_t flags = 0;
    __builtin_memcpy(&flags, buf + kFlagsOff, sizeof flags);
    flags |= extraFlags;
    __builtin_memcpy(buf + kFlagsOff, &flags, sizeof flags);
  }
  if (extraFlagsExt) {
    uint32_t ext = 0;
    __builtin_memcpy(&ext, buf + kFlagsExtOff, sizeof ext);
    ext |= extraFlagsExt;
    __builtin_memcpy(buf + kFlagsExtOff, &ext, sizeof ext);
  }
  return true;
}

inline bool patchStartScanCtrlFlags(uint8_t *buf, uint32_t length, uint32_t extraFlags)
{
  return patchStartScanFlags(buf, length, extraFlags, 0u);
}

// Build WMI_PDEV_SET_RX_FILTER_PROMISCUOUS_CMDID (0x04033, tag 0x02ba, 2 fixed words: pdev_id, enable).
inline uint32_t buildPdevSetRxFilterPromiscuous(uint8_t *buf, uint32_t capacity, uint32_t pdevId, bool enable)
{
  constexpr uint32_t kTotal = 16u;
  if (!buf || capacity < kTotal) return 0u;
  const uint32_t cmdId = PIANO_WIFI_AWDL_WMI_CMD_PDEV_SET_RX_FILTER_PROMISCUOUS;
  const uint32_t tlvHdr = (PIANO_WIFI_AWDL_WMI_TAG_PDEV_SET_RX_FILTER_PROMISCUOUS << 16) | 8u;
  const uint32_t val = enable ? 1u : 0u;
  __builtin_memcpy(buf + 0, &cmdId, 4);
  __builtin_memcpy(buf + 4, &tlvHdr, 4);
  __builtin_memcpy(buf + 8, &pdevId, 4);
  __builtin_memcpy(buf + 12, &val, 4);
  return kTotal;
}

// Build WMI_TDLS_SET_STATE_CMDID (0x20001, tag 0x00cc, 16 fixed payload words = 64 B -> 72 B total).
inline uint32_t buildTdlsSetStateCmd(uint8_t *buf, uint32_t capacity, uint32_t vdevId, uint32_t state)
{
  constexpr uint32_t kPayloadBytes = 16u * 4u;
  constexpr uint32_t kTotal = 4u + 4u + kPayloadBytes;  // 72 B
  if (!buf || capacity < kTotal) return 0u;
  __builtin_memset(buf, 0, kTotal);
  const uint32_t cmdId = PIANO_WIFI_AWDL_WMI_CMD_TDLS_SET_STATE;
  const uint32_t tlvHdr = (PIANO_WIFI_AWDL_WMI_TAG_TDLS_SET_STATE << 16) | kPayloadBytes;
  __builtin_memcpy(buf + 0, &cmdId, 4);
  __builtin_memcpy(buf + 4, &tlvHdr, 4);
  __builtin_memcpy(buf + 8, &vdevId, 4);
  __builtin_memcpy(buf + 12, &state, 4);
  return kTotal;
}

// Build WMI_TDLS_PEER_UPDATE_CMDID (0x20002):
//   fixed_param (tag 0x00cd, 4 words = 16 B) + peer_caps (tag 0x00cf, 19 words = 76 B) + empty peer_chan_list (tag 0x000c, 0 B)
//   = 4 + (4+16) + (4+76) + 4 = 108 B total.
inline uint32_t buildTdlsPeerUpdateCmd(uint8_t *buf, uint32_t capacity, uint32_t vdevId,
                                       const uint8_t peerMac[6], uint32_t peerState, uint32_t opClass)
{
  constexpr uint32_t kFixedBytes = 4u * 4u;   // 16 B
  constexpr uint32_t kCapsBytes = 19u * 4u;   // 76 B
  constexpr uint32_t kTotal = 4u + (4u + kFixedBytes) + (4u + kCapsBytes) + 4u;  // 108 B
  if (!buf || !peerMac || capacity < kTotal) return 0u;
  __builtin_memset(buf, 0, kTotal);
  const uint32_t cmdId = PIANO_WIFI_AWDL_WMI_CMD_TDLS_PEER_UPDATE;
  const uint32_t fixedHdr = (PIANO_WIFI_AWDL_WMI_TAG_TDLS_PEER_UPDATE << 16) | kFixedBytes;
  __builtin_memcpy(buf + 0, &cmdId, 4);
  __builtin_memcpy(buf + 4, &fixedHdr, 4);
  __builtin_memcpy(buf + 8, &vdevId, 4);
  __builtin_memcpy(buf + 12, peerMac, 6);
  __builtin_memcpy(buf + 20, &peerState, 4);

  const uint32_t capsOff = 24u;
  const uint32_t capsHdr = (PIANO_WIFI_AWDL_WMI_TAG_TDLS_PEER_CAPS << 16) | kCapsBytes;
  __builtin_memcpy(buf + capsOff, &capsHdr, 4);
  // peer_caps words: +0 peer_qos=0, +4 buff_sta=0, +8 off_chan=0, +12 peer_curr_operclass, +16 self_curr_operclass
  __builtin_memcpy(buf + capsOff + 4u + 12u, &opClass, 4);
  __builtin_memcpy(buf + capsOff + 4u + 16u, &opClass, 4);

  const uint32_t arrOff = capsOff + 4u + kCapsBytes;  // 104
  const uint32_t arrHdr = (PIANO_WIFI_AWDL_WMI_TAG_ARRAY_STRUCT << 16) | 0u;
  __builtin_memcpy(buf + arrOff, &arrHdr, 4);
  return kTotal;
}

// Safely patch peer_type (word 3 of wmi_peer_create_cmd_fixed_param, tag 0x0065) built by assocBuildPeerCreate.
inline bool patchPeerCreateType(uint8_t *buf, uint32_t length, uint32_t peerType)
{
  constexpr uint32_t kCmdPeerCreate = 0x06001u;
  constexpr uint32_t kTagPeerCreate = 0x0065u;
  if (!buf || length < 24u) return false;
  uint32_t cmdId = 0u, tlvHdr = 0u;
  __builtin_memcpy(&cmdId, buf + 0, 4);
  __builtin_memcpy(&tlvHdr, buf + 4, 4);
  const uint32_t tag = tlvHdr >> 16;
  const uint32_t tlvLen = tlvHdr & 0xffffu;
  if (cmdId != kCmdPeerCreate || tag != kTagPeerCreate || tlvLen < 16u || 8u + tlvLen > length) return false;
  __builtin_memcpy(buf + 8u + 3u * 4u, &peerType, 4);
  return true;
}

// True when Ethernet DA is an IPv6 solicited-node multicast (33:33:ff:xx:xx:xx) targeting peerMac's EUI-64 lower 24 bits.
inline bool isIpv6SolicitedNodeForPeer(const uint8_t ethDst[6], const uint8_t peerMac[6])
{
  if (!ethDst || !peerMac) return false;
  return ethDst[0] == 0x33u && ethDst[1] == 0x33u && ethDst[2] == 0xffu &&
         ethDst[3] == peerMac[3] && ethDst[4] == peerMac[4] && ethDst[5] == peerMac[5];
}

// IEEE 802.11 / Apple AWDL operating class matching SEEMOO owl channel.h:
//   2.4 GHz (ch 1..13, e.g. ch 6)       -> 0x51 (81, 20 MHz)
//   5 GHz   (ch 36..165, e.g. 44 / 149) -> 0x80 (128, 80 MHz)
inline uint8_t awdlOpClassForChannel(uint32_t ch)
{
  if (ch >= 1u && ch <= 13u) return 0x51u;
  if (ch >= 36u && ch <= 165u) return 0x80u;
  return 0x00u;
}

inline void putLe16(uint8_t *p, uint16_t v)
{
  p[0] = static_cast<uint8_t>(v & 0xffu);
  p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
}

inline void putLe32(uint8_t *p, uint32_t v)
{
  p[0] = static_cast<uint8_t>(v & 0xffu);
  p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
  p[2] = static_cast<uint8_t>((v >> 16) & 0xffu);
  p[3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

// 38-byte static 16-slot AWDL channel sequence (AWDL_CHAN_ENC_OPCLASS = 3, matching SEEMOO owl tx.c:80-96).
inline uint32_t buildAwdlChanSeq(uint8_t *out, uint32_t capacity, uint8_t chanNum, uint8_t opClass)
{
  if (!out || capacity < PIANO_WIFI_AWDL_CHANSEQ_BYTES) return 0u;
  out[0] = 15u;   // count = 16 - 1
  out[1] = 3u;    // AWDL_CHAN_ENC_OPCLASS (2 bytes per slot: chan_num, opclass)
  out[2] = 0u;    // duplicate_count
  out[3] = 3u;    // step_count
  out[4] = 0xffu; // fill_channel = 0xffff (repeat current)
  out[5] = 0xffu;
  for (uint32_t i = 0; i < 16u; ++i) {
    out[6u + i * 2u] = chanNum;
    out[7u + i * 2u] = opClass;
  }
  return PIANO_WIFI_AWDL_CHANSEQ_BYTES;
}

// 76-byte TLV 4 (AWDL_SYNCHRONIZATON_PARAMETERS_TLV, len=73) matching SEEMOO owl frame.h & tx.c:98-147.
inline uint32_t buildAwdlSyncParamsTlv(uint8_t *out, uint32_t capacity, uint8_t chanNum, uint8_t opClass,
                                       const uint8_t masterMac[6], uint64_t nowUs, uint16_t afPeriodTu = 110u)
{
  if (!out || !masterMac || capacity < PIANO_WIFI_AWDL_TLV4_BYTES) return 0u;
  constexpr uint16_t kAwPeriodTu = 16u;
  constexpr uint8_t kPresenceMode = 4u;
  constexpr uint16_t kEawTu = uint16_t(kAwPeriodTu * kPresenceMode);  // 64 TU = 65536 us
  const uint64_t totalTu = nowUs >> 10;
  const uint16_t nextAwSeq = static_cast<uint16_t>(totalTu / kAwPeriodTu);
  const uint16_t elapsedInEaw = static_cast<uint16_t>(totalTu % kEawTu);
  const uint16_t txDownCounter = static_cast<uint16_t>(kEawTu - elapsedInEaw);
  const uint16_t remainingAw = (elapsedInEaw < kAwPeriodTu) ? static_cast<uint16_t>(kAwPeriodTu - elapsedInEaw) : 0u;

  out[0] = 4u;                                            // AWDL_SYNCHRONIZATON_PARAMETERS_TLV
  putLe16(out + 1, PIANO_WIFI_AWDL_TLV4_BYTES - 3u);      // length = 73
  out[3] = chanNum;                                       // next_aw_channel
  putLe16(out + 4, txDownCounter);                        // tx_down_counter (TUs to next EAW)
  out[6] = chanNum;                                       // master_channel
  out[7] = 0u;                                            // guard_time
  putLe16(out + 8, kAwPeriodTu);                          // aw_period (16 TU)
  putLe16(out + 10, afPeriodTu);                          // af_period (110 TU)
  putLe16(out + 12, 0x1800u);                             // flags (owl tx.c:117)
  putLe16(out + 14, kAwPeriodTu);                         // aw_ext_length
  putLe16(out + 16, kAwPeriodTu);                         // aw_com_length
  putLe16(out + 18, remainingAw);                         // remaining_aw_length
  out[20] = kPresenceMode - 1u;                           // min_ext
  out[21] = kPresenceMode - 1u;                           // max_ext_multicast
  out[22] = kPresenceMode - 1u;                           // max_ext_unicast
  out[23] = kPresenceMode - 1u;                           // max_ext_af
  __builtin_memcpy(out + 24, masterMac, 6);               // master_addr
  out[30] = kPresenceMode;                                // presence_mode = 4
  out[31] = 0u;                                           // reserved
  putLe16(out + 32, nextAwSeq);                           // next_aw_seq
  putLe16(out + 34, nextAwSeq);                           // ap_alignment
  if (buildAwdlChanSeq(out + 36, capacity - 36u, chanNum, opClass) != PIANO_WIFI_AWDL_CHANSEQ_BYTES) return 0u;
  out[74] = 0u;                                           // pad[0]
  out[75] = 0u;                                           // pad[1]
  return PIANO_WIFI_AWDL_TLV4_BYTES;
}

// 24-byte TLV 5 (AWDL_ELECTION_PARAMETERS_TLV, len=21) matching SEEMOO owl frame.h & tx.c:166-186.
inline uint32_t buildAwdlElectionParamsTlv(uint8_t *out, uint32_t capacity, const uint8_t masterMac[6],
                                           uint32_t metric = 60u)
{
  if (!out || !masterMac || capacity < PIANO_WIFI_AWDL_TLV5_BYTES) return 0u;
  out[0] = 5u;                                            // AWDL_ELECTION_PARAMETERS_TLV
  putLe16(out + 1, PIANO_WIFI_AWDL_TLV5_BYTES - 3u);      // length = 21
  out[3] = 0u;                                            // flags
  putLe16(out + 4, 0u);                                   // id
  out[6] = 0u;                                            // distancetop
  out[7] = 0u;                                            // unknown
  __builtin_memcpy(out + 8, masterMac, 6);                // top_master_addr
  putLe32(out + 14, metric);                              // top_master_metric (60 < real Mac ~442)
  putLe32(out + 18, metric);                              // self_metric
  out[22] = 0u;                                           // pad[0]
  out[23] = 0u;                                           // pad[1]
  return PIANO_WIFI_AWDL_TLV5_BYTES;
}

// 44-byte TLV 18 (AWDL_CHAN_SEQ_TLV, len=41) matching SEEMOO owl frame.h & tx.c:149-164.
inline uint32_t buildAwdlChanSeqTlv(uint8_t *out, uint32_t capacity, uint8_t chanNum, uint8_t opClass)
{
  if (!out || capacity < PIANO_WIFI_AWDL_TLV18_BYTES) return 0u;
  out[0] = 18u;                                           // AWDL_CHAN_SEQ_TLV
  putLe16(out + 1, PIANO_WIFI_AWDL_TLV18_BYTES - 3u);     // length = 41
  if (buildAwdlChanSeq(out + 3, capacity - 3u, chanNum, opClass) != PIANO_WIFI_AWDL_CHANSEQ_BYTES) return 0u;
  out[41] = 0u;                                           // pad[0]
  out[42] = 0u;                                           // pad[1]
  out[43] = 0u;                                           // pad[2]
  return PIANO_WIFI_AWDL_TLV18_BYTES;
}

// Safely inspect an Apple AWDL TLV chain {type:1, len:2 LE, value:len} for presence of wantType.
inline bool awdlTlvChainHasType(const uint8_t *tlvs, uint32_t tlvLen, uint8_t wantType)
{
  if (!tlvs || tlvLen < 3u) return false;
  uint32_t pos = 0u;
  while (pos + 3u <= tlvLen) {
    const uint8_t t = tlvs[pos];
    const uint32_t l = uint32_t(tlvs[pos + 1u]) | (uint32_t(tlvs[pos + 2u]) << 8);
    if (pos + 3u + l > tlvLen) break;
    if (t == wantType) return true;
    pos += 3u + l;
  }
  return false;
}

// Privacy-safe sanitized summary of TLV types & lengths ("6:9,24:47,...") — never prints payload bytes or MACs.
inline uint32_t summarizeAwdlTlvChain(const uint8_t *tlvs, uint32_t tlvLen, char *out, uint32_t cap)
{
  if (!out || cap == 0u) return 0u;
  out[0] = '\0';
  if (!tlvs || tlvLen < 3u) return 0u;
  uint32_t pos = 0u;
  uint32_t used = 0u;
  auto appendDec = [&](uint32_t v) {
    char tmp[12];
    uint32_t n = 0;
    do {
      tmp[n++] = char('0' + (v % 10u));
      v /= 10u;
    } while (v && n < sizeof tmp);
    while (n > 0 && used + 1u < cap) out[used++] = tmp[--n];
  };
  uint32_t count = 0u;
  while (pos + 3u <= tlvLen) {
    const uint8_t t = tlvs[pos];
    const uint32_t l = uint32_t(tlvs[pos + 1u]) | (uint32_t(tlvs[pos + 2u]) << 8);
    if (pos + 3u + l > tlvLen) break;
    if (count > 0 && used + 1u < cap) out[used++] = ',';
    appendDec(t);
    if (used + 1u < cap) out[used++] = ':';
    appendDec(l);
    pos += 3u + l;
    ++count;
  }
  if (pos < tlvLen && used + 5u < cap) {
    if (count > 0) out[used++] = ',';
    out[used++] = '+';
    appendDec(tlvLen - pos);
  }
  out[used] = '\0';
  return count;
}

// Assemble a complete wire-compliant IEEE 802.11 Apple AWDL PSF (subtype=0) or MIF (subtype=3)
// Action frame: 802.11 hdr (24 B) + Apple AWDL fixed hdr (16 B) + missing core firmware TLVs
// (TLV 4 SyncParams 76 B + TLV 5 ElectionParams v1 24 B + TLV 18 ChanSeq 44 B) + 151 static TLVs.
inline uint32_t buildAwdlSyncActionFrame(uint8_t *out, uint32_t capacity, const uint8_t localMac[6],
                                         const uint8_t bssid[6], uint32_t channel, uint16_t seqNum,
                                         uint8_t subtype, uint64_t nowUs, const uint8_t *tlvs,
                                         uint32_t tlvLen)
{
  if (!out || !localMac || !bssid || !tlvs || tlvLen == 0 || tlvLen > PIANO_WIFI_AWDL_MAX_TPL_BYTES) return 0u;
  const uint8_t opClass = awdlOpClassForChannel(channel);
  const uint8_t chByte = (channel >= 1u && channel <= 255u) ? static_cast<uint8_t>(channel) : 0u;
  if (!chByte || !opClass) return 0u;

  const bool need4 = !awdlTlvChainHasType(tlvs, tlvLen, 4u);
  const bool need5 = !awdlTlvChainHasType(tlvs, tlvLen, 5u);
  const bool need18 = !awdlTlvChainHasType(tlvs, tlvLen, 18u);
  const uint32_t hdrBytes = PIANO_WIFI_AWDL_DOT11_HDR_BYTES + PIANO_WIFI_AWDL_FIXED_HDR_BYTES;
  const uint32_t synthBytes = (need4 ? uint32_t(PIANO_WIFI_AWDL_TLV4_BYTES) : 0u) +
                              (need5 ? uint32_t(PIANO_WIFI_AWDL_TLV5_BYTES) : 0u) +
                              (need18 ? uint32_t(PIANO_WIFI_AWDL_TLV18_BYTES) : 0u);
  const uint32_t total = hdrBytes + synthBytes + tlvLen;
  if (total > capacity) return 0u;
  // Move caller TLVs to their final offset first so in-place callers (tlvs inside out) never overlap.
  __builtin_memmove(out + hdrBytes + synthBytes, tlvs, tlvLen);

  // 24-byte 802.11 Management Action header
  out[0] = 0xd0;
  out[1] = 0x00;
  out[2] = 0x00;
  out[3] = 0x00;
  for (uint32_t i = 0; i < 6; ++i) out[4 + i] = 0xff;          // Addr1: Broadcast DA
  for (uint32_t i = 0; i < 6; ++i) out[10 + i] = localMac[i];  // Addr2: awdl0 SA
  for (uint32_t i = 0; i < 6; ++i) out[16 + i] = bssid[i];     // Addr3: AWDL BSSID
  const uint16_t seqCtrl = static_cast<uint16_t>((seqNum & 0x0fffu) << 4);
  out[22] = static_cast<uint8_t>(seqCtrl & 0xffu);
  out[23] = static_cast<uint8_t>(seqCtrl >> 8);

  // 16-byte Apple AWDL Action fixed header
  out[24] = 0x7f;
  out[25] = 0x00;
  out[26] = 0x17;
  out[27] = 0xf2;
  out[28] = 0x08;
  out[29] = 0x10;
  out[30] = subtype;
  out[31] = 0x00;
  const uint32_t ts32 = static_cast<uint32_t>(nowUs);
  putLe32(out + 32, ts32);
  putLe32(out + 36, ts32);

  uint32_t off = hdrBytes;
  if (need4) {
    const uint32_t n = buildAwdlSyncParamsTlv(out + off, capacity - off, chByte, opClass, localMac, nowUs);
    if (n != PIANO_WIFI_AWDL_TLV4_BYTES) return 0u;
    off += n;
  }
  if (need5) {
    const uint32_t n = buildAwdlElectionParamsTlv(out + off, capacity - off, localMac);
    if (n != PIANO_WIFI_AWDL_TLV5_BYTES) return 0u;
    off += n;
  }
  if (need18) {
    const uint32_t n = buildAwdlChanSeqTlv(out + off, capacity - off, chByte, opClass);
    if (n != PIANO_WIFI_AWDL_TLV18_BYTES) return 0u;
    off += n;
  }
  off += tlvLen;
  return off;
}

// Assemble a valid IEEE 802.11 Apple AWDL PSF (subtype=0) or MIF (subtype=3) Action frame
// from Apple's 151 setAWDL_SYNC_FRAME_TEMPLATE TLV payload.
inline uint32_t buildAwdlActionFrame(uint8_t *out, uint32_t capacity, const uint8_t localMac[6],
                                     const uint8_t bssid[6], uint16_t seqNum, uint8_t subtype,
                                     uint32_t phyTxUs, uint32_t targetTxUs,
                                     const uint8_t *tlvs, uint32_t tlvLen)
{
  if (!out || !localMac || !bssid || !tlvs || tlvLen == 0 || tlvLen > PIANO_WIFI_AWDL_MAX_TPL_BYTES) return 0;
  const uint32_t hdrBytes = PIANO_WIFI_AWDL_DOT11_HDR_BYTES + PIANO_WIFI_AWDL_FIXED_HDR_BYTES;
  const uint32_t total = hdrBytes + tlvLen;
  if (total > capacity) return 0;

  // 24-byte 802.11 Management Action header (subtype 0xd, type 0 -> 0xd0, flags 0x00)
  out[0] = 0xd0;
  out[1] = 0x00;
  out[2] = 0x00;
  out[3] = 0x00;
  for (uint32_t i = 0; i < 6; ++i) out[4 + i] = 0xff;          // Addr1: Broadcast DA
  for (uint32_t i = 0; i < 6; ++i) out[10 + i] = localMac[i];  // Addr2: awdl0 SA
  for (uint32_t i = 0; i < 6; ++i) out[16 + i] = bssid[i];     // Addr3: AWDL BSSID (00:25:00:ff:94:73)
  const uint16_t seqCtrl = static_cast<uint16_t>((seqNum & 0x0fffu) << 4);
  out[22] = static_cast<uint8_t>(seqCtrl & 0xffu);
  out[23] = static_cast<uint8_t>(seqCtrl >> 8);

  // 16-byte Apple AWDL Action fixed header (bytes 24..39)
  out[24] = 0x7f;  // Vendor-specific Action
  out[25] = 0x00;  // Apple OUI
  out[26] = 0x17;
  out[27] = 0xf2;
  out[28] = 0x08;  // AWDL Type
  out[29] = 0x10;  // AWDL Version 1.0
  out[30] = subtype;
  out[31] = 0x00;
  __builtin_memcpy(out + 32, &phyTxUs, sizeof phyTxUs);
  __builtin_memcpy(out + 36, &targetTxUs, sizeof targetTxUs);

  // Apple TLV payload from 151 setAWDL_SYNC_FRAME_TEMPLATE (bytes 40..40+tlvLen-1)
  __builtin_memcpy(out + hdrBytes, tlvs, tlvLen);
  return total;
}

// Validate an incoming 802.11 Management frame from WMI MGMT RX as an Apple AWDL Action frame.
inline bool isAppleAwdlActionFrame(const uint8_t *frame, uint32_t length, uint8_t &outSubtype)
{
  outSubtype = 0xff;
  if (!frame || length < PIANO_WIFI_AWDL_MIN_RX_BYTES) return false;
  // Unprotected, non-fragmented Management Action with no DS or HT-control header.
  if (frame[0] != 0xd0 || (frame[1] & 0xc7u) != 0 || (frame[22] & 0x0fu) != 0) return false;
  // Apple AWDL Action header at +24: 7f 00 17 f2 08 <ver != 0> <subtype> 00
  if (frame[24] != 0x7f || frame[25] != 0x00 || frame[26] != 0x17 || frame[27] != 0xf2 ||
      frame[28] != 0x08 || frame[29] == 0x00)
    return false;
  outSubtype = frame[30];
  return true;
}

// Populate 26C5035r apple80211_act_frm_hdr (0x48 = 72 bytes) for IO80211VirtualInterface::bpfTapInput(mbuf, 12, hdr, 0x48).
inline bool fillActFrmHdr(uint8_t out[PIANO_WIFI_AWDL_ACT_FRM_HDR_BYTES], const uint8_t *frame,
                          uint32_t length, uint32_t channel, int32_t rssiDbm, uint64_t hostTsUs)
{
  if (!out || !frame || length < PIANO_WIFI_AWDL_MIN_RX_BYTES) return false;
  __builtin_memset(out, 0, PIANO_WIFI_AWDL_ACT_FRM_HDR_BYTES);
  // +0x00: srcMac (Addr2 = frame + 10), +0x06: dstMac (Addr1 = frame + 4)
  __builtin_memcpy(out + 0x00, frame + 10, 6);
  __builtin_memcpy(out + 0x06, frame + 4, 6);
  // +0x10: channel (verified in updateAFStats & determinePeerReachability)
  __builtin_memcpy(out + 0x10, &channel, sizeof channel);
  // +0x18: fw_ts_us, +0x20: host_ts_us
  __builtin_memcpy(out + 0x18, &hostTsUs, sizeof hostTsUs);
  __builtin_memcpy(out + 0x20, &hostTsUs, sizeof hostTsUs);
  // +0x2c: signed RSSI dBm (verified in actionFrameProcessInput & determinePeerReachability)
  __builtin_memcpy(out + 0x2c, &rssiDbm, sizeof rssiDbm);
  return true;
}

// Heap-allocated ring buffer for passing incoming AWDL Action bodies from WMI worker -> bsdLoop_.
struct RxSlot {
#if defined(ERHAI_STA_WCL_JOIN)
  // Apple AirDrop/Continuity MIF Action bodies regularly exceed 768 B (up to ~1.5 KiB);
  // keep full 2048 B body capacity so large MIF frames are never dropped at the ring boundary.
  static constexpr uint32_t kMaxBodyBytes = 2048u;
#else
  static constexpr uint32_t kMaxBodyBytes = PIANO_WIFI_AWDL_MAX_FRAME_BYTES;
#endif
  uint8_t actHdr[PIANO_WIFI_AWDL_ACT_FRM_HDR_BYTES];
  uint8_t body[kMaxBodyBytes];
  uint32_t bodyLen = 0;
};

struct RxRing {
#if defined(ERHAI_STA_WCL_JOIN)
  static constexpr uint32_t kSlots = 32;  // 33 x 2124 B = ~68 KiB heap-allocated (+0 B static __DATA)
#else
  static constexpr uint32_t kSlots = 4;
#endif
  RxSlot slots[kSlots]{};
  RxSlot drainScratch{};  // Heap-resident scratch for bsdLoop_ drain (avoids kernel stack frame bloat)
  uint32_t head = 0, tail = 0, count = 0;
  uint32_t enqueued = 0, dropped = 0;
#if defined(ERHAI_STA_WCL_JOIN)
  uint32_t dropLen = 0, dropFull = 0, maxDropLen = 0;
#endif

  bool push(const uint8_t *frame, uint32_t length, uint32_t channel, int32_t rssiDbm, uint64_t hostTsUs)
  {
    if (!frame || length < PIANO_WIFI_AWDL_MIN_RX_BYTES) {
      ++dropped;
#if defined(ERHAI_STA_WCL_JOIN)
      ++dropLen;
      if (length > maxDropLen) maxDropLen = length;
#endif
      return false;
    }
    const uint32_t bodyLen = length - PIANO_WIFI_AWDL_DOT11_HDR_BYTES;
    if (bodyLen > RxSlot::kMaxBodyBytes) {
      ++dropped;
#if defined(ERHAI_STA_WCL_JOIN)
      ++dropLen;
      if (length > maxDropLen) maxDropLen = length;
#endif
      return false;
    }
    if (count >= kSlots) {
      ++dropped;
#if defined(ERHAI_STA_WCL_JOIN)
      ++dropFull;
#endif
      return false;
    }
    RxSlot &s = slots[tail];
    if (!fillActFrmHdr(s.actHdr, frame, length, channel, rssiDbm, hostTsUs)) {
      ++dropped;
      return false;
    }
    __builtin_memcpy(s.body, frame + PIANO_WIFI_AWDL_DOT11_HDR_BYTES, bodyLen);
    s.bodyLen = bodyLen;
    tail = (tail + 1u) % kSlots;
    ++count;
    ++enqueued;
    return true;
  }

  bool pop(RxSlot &out)
  {
    if (count == 0) return false;
    out = slots[head];
    head = (head + 1u) % kSlots;
    --count;
    return true;
  }
};

// Wrap an Ethernet II frame [DA(6) | SA(6) | etherType(2 BE) | payload] into a complete Raw 802.11 QoS Data
// Apple AWDL frame (matching real 606 B Mac peer AWDL Data frames observed on ch 149):
//   26 B 802.11 QoS Data hdr (FC=0x0088, ToDS=0, FromDS=0, Addr1=DA, Addr2=localMac, Addr3=BSSID, QoS=0x0000/0x0020)
//   + 8 B Apple LLC/SNAP (aa aa 03 00 17 f2 08 00) + 8 B awdl_data (03 04 seqLE 00 00 ethTypeBE) + payload.
inline uint32_t buildAwdlRawQosDataFrame(uint8_t *out, uint32_t capacity, const uint8_t *eth, uint32_t ethLen,
                                         const uint8_t localMac[6], const uint8_t bssid[6],
                                         uint16_t dot11Seq, uint16_t awdlSeq,
                                         const uint8_t *addr1Override = nullptr)
{
  if (!out || !eth || !localMac || !bssid || ethLen < 14u || ethLen > PIANO_WIFI_AWDL_MAX_DATA_ETH_BYTES) return 0u;
  const uint32_t payloadLen = ethLen - 14u;
  constexpr uint32_t kWireHdr =
      PIANO_WIFI_AWDL_DOT11_QOS_HDR_BYTES + PIANO_WIFI_AWDL_DATA_LLC_BYTES + PIANO_WIFI_AWDL_DATA_HDR_BYTES;  // 42 B
  const uint32_t total = kWireHdr + payloadLen;
  if (total > capacity) return 0u;

  const uint8_t *addr1 = addr1Override ? addr1Override : eth + 0;
  const bool mcastAddr1 = (addr1[0] & 1u) != 0u;

  // 26-byte 802.11 QoS Data header (FC=0x0088: QoS Data, ToDS=0, FromDS=0)
  out[0] = 0x88u;
  out[1] = 0x00u;
  out[2] = 0x00u;
  out[3] = 0x00u;
  __builtin_memcpy(out + 4, addr1, 6);        // Addr1: DA (unicast peer MAC or 33:33:... multicast; untouched by RAW TX)
  __builtin_memcpy(out + 10, localMac, 6);    // Addr2: SA (self awdl0 MAC)
  __builtin_memcpy(out + 16, bssid, 6);       // Addr3: AWDL BSSID (00:25:00:ff:94:73)
  const uint16_t seqCtrl = static_cast<uint16_t>((dot11Seq & 0x0fffu) << 4);
  out[22] = static_cast<uint8_t>(seqCtrl & 0xffu);
  out[23] = static_cast<uint8_t>(seqCtrl >> 8);
  // QoS Control: TID=0; Normal Ack (0x00) for unicast, No Ack (0x20) for group-addressed frames
  out[24] = mcastAddr1 ? 0x20u : 0x00u;
  out[25] = 0x00u;

  // 8-byte Apple AWDL LLC/SNAP header: aa aa 03 00 17 f2 08 00
  out[26] = 0xaau;
  out[27] = 0xaau;
  out[28] = 0x03u;
  out[29] = 0x00u;
  out[30] = 0x17u;
  out[31] = 0xf2u;
  out[32] = 0x08u;
  out[33] = 0x00u;

  // 8-byte Apple AWDL data header: head=0x0403 LE, seq LE, pad=0x0000, etherType BE
  out[34] = 0x03u;
  out[35] = 0x04u;
  putLe16(out + 36, awdlSeq);
  out[38] = 0x00u;
  out[39] = 0x00u;
  out[40] = eth[12];
  out[41] = eth[13];

  if (payloadLen > 0u) __builtin_memcpy(out + kWireHdr, eth + 14, payloadLen);
  return total;
}

// Wrap an Ethernet II frame [DA(6) | SA(6) | etherType(2 BE) | payload] into an Apple AWDL 802.11 Native Wi-Fi
// Data frame (SEEMOO owl tx.c:340-402): 24 B 802.11 Data hdr (ToDS=0, FromDS=0, Addr1=DA, Addr2=localMac, Addr3=BSSID)
// + 8 B Apple LLC/SNAP (aa aa 03 00 17 f2 08 00) + 8 B awdl_data (03 04 seqLE 00 00 ethTypeBE) + payload.
inline uint32_t buildAwdlDataFrame(uint8_t *out, uint32_t capacity, const uint8_t *eth, uint32_t ethLen,
                                   const uint8_t localMac[6], const uint8_t bssid[6],
                                   uint16_t dot11Seq, uint16_t awdlSeq,
                                   const uint8_t *addr1Override = nullptr)
{
  if (!out || !eth || !localMac || !bssid || ethLen < 14u || ethLen > PIANO_WIFI_AWDL_MAX_DATA_ETH_BYTES) return 0u;
  const uint32_t payloadLen = ethLen - 14u;
  constexpr uint32_t kWireHdr =
      PIANO_WIFI_AWDL_DOT11_HDR_BYTES + PIANO_WIFI_AWDL_DATA_LLC_BYTES + PIANO_WIFI_AWDL_DATA_HDR_BYTES;  // 40 B
  const uint32_t total = kWireHdr + payloadLen;
  if (total > capacity) return 0u;

  // 24-byte 802.11 Data header (FC=0x0008: Data, ToDS=0, FromDS=0)
  out[0] = 0x08u;
  out[1] = 0x00u;
  out[2] = 0x00u;
  out[3] = 0x00u;
  __builtin_memcpy(out + 4, addr1Override ? addr1Override : eth + 0, 6);  // Addr1: DA (or TDLS peer MAC for NDP NS)
  __builtin_memcpy(out + 10, localMac, 6);   // Addr2: SA (self awdl0 MAC)
  __builtin_memcpy(out + 16, bssid, 6);      // Addr3: AWDL BSSID (00:25:00:ff:94:73)
  const uint16_t seqCtrl = static_cast<uint16_t>((dot11Seq & 0x0fffu) << 4);
  out[22] = static_cast<uint8_t>(seqCtrl & 0xffu);
  out[23] = static_cast<uint8_t>(seqCtrl >> 8);

  // 8-byte Apple AWDL LLC/SNAP header: aa aa 03 00 17 f2 08 00
  out[24] = 0xaau;
  out[25] = 0xaau;
  out[26] = 0x03u;
  out[27] = 0x00u;
  out[28] = 0x17u;
  out[29] = 0xf2u;
  out[30] = 0x08u;
  out[31] = 0x00u;

  // 8-byte Apple AWDL data header: head=0x0403 LE, seq LE, pad=0x0000, etherType BE
  out[32] = 0x03u;
  out[33] = 0x04u;
  putLe16(out + 34, awdlSeq);
  out[36] = 0x00u;
  out[37] = 0x00u;
  out[38] = eth[12];
  out[39] = eth[13];

  if (payloadLen > 0u) __builtin_memcpy(out + kWireHdr, eth + 14, payloadLen);
  return total;
}

inline bool isAwdlDataLlcAndHead(const uint8_t *p)
{
  return p[0] == 0xaau && p[1] == 0xaau && p[2] == 0x03u &&
         p[3] == 0x00u && p[4] == 0x17u && p[5] == 0xf2u &&
         p[6] == 0x08u && p[7] == 0x00u &&
         p[8] == 0x03u && p[9] == 0x04u;
}

// Decode an incoming WCN7860 DP RX buffer (Raw=0, NativeWifi=1, Ethernet=2, or 802.3=3) carrying an
// Apple AWDL Data frame into standard Ethernet II [DA(6) | SA(6) | etherType(2 BE) | payload].
inline bool parseAwdlDataFrame(const uint8_t *buf, uint32_t len, uint32_t decap,
                               uint8_t *ethOut, uint32_t ethCap, uint32_t &ethLen,
                               const uint8_t expectedBssid[6])
{
  ethLen = 0u;
  if (!buf || !ethOut || !expectedBssid || ethCap < 14u) return false;
  if (decap == 0u /* Raw */ || decap == 1u /* NativeWifi */) {
    if (len < 40u) return false;
    // 802.11 Data (type=2 -> bits 3:2 == 0x08), ToDS=0 & FromDS=0 (IBSS/Ad-hoc)
    if ((buf[0] & 0x0cu) != 0x08u || (buf[1] & 0x03u) != 0u) return false;
    // Check BSSID (Addr3 at +16)
    for (uint32_t i = 0; i < 6u; ++i)
      if (buf[16u + i] != expectedBssid[i]) return false;
    const uint32_t baseHdr = 24u + ((buf[0] & 0x80u) ? 2u : 0u);  // QoS Data adds 2 B
    uint32_t llcOff = 0u;
    if (baseHdr + 16u <= len && isAwdlDataLlcAndHead(buf + baseHdr)) {
      llcOff = baseHdr;
    } else if (baseHdr + 18u <= len && isAwdlDataLlcAndHead(buf + baseHdr + 2u)) {
      // QCA NativeWifi may align QoS payload to 4 bytes (+2 B pad)
      llcOff = baseHdr + 2u;
    } else {
      return false;
    }
    const uint32_t payloadOff = llcOff + 16u;
    uint32_t payloadLen = len - payloadOff;
    const uint8_t etHi = buf[llcOff + 14u];
    const uint8_t etLo = buf[llcOff + 15u];
    // WCN7860 HAL_RX_DECAP_RAW (0) retains the 4-byte 802.11 FCS at the tail; trim it cleanly when IPv6 length proves FCS.
    if (decap == 0u && etHi == 0x86u && etLo == 0xddu && payloadLen >= 44u &&
        (buf[payloadOff] >> 4) == 6u) {
      const uint32_t ip6Total =
          40u + ((uint32_t(buf[payloadOff + 4u]) << 8) | uint32_t(buf[payloadOff + 5u]));
      if (payloadLen == ip6Total + 4u) payloadLen = ip6Total;
    }
    if (14u + payloadLen > ethCap) return false;
    __builtin_memcpy(ethOut + 0, buf + 4, 6);   // DA = Addr1
    __builtin_memcpy(ethOut + 6, buf + 10, 6);  // SA = Addr2
    ethOut[12] = etHi;                          // etherType BE high
    ethOut[13] = etLo;                          // etherType BE low
    if (payloadLen > 0u) __builtin_memcpy(ethOut + 14, buf + payloadOff, payloadLen);
    ethLen = 14u + payloadLen;
    return true;
  }
  if (decap == 2u /* Ethernet */ || decap == 3u /* 802.3 */) {
    if (len >= 30u && isAwdlDataLlcAndHead(buf + 14u)) {
      const uint32_t payloadLen = len - 30u;
      if (14u + payloadLen > ethCap) return false;
      __builtin_memcpy(ethOut + 0, buf + 0, 12);
      ethOut[12] = buf[28];
      ethOut[13] = buf[29];
      if (payloadLen > 0u) __builtin_memcpy(ethOut + 14, buf + 30, payloadLen);
      ethLen = 14u + payloadLen;
      return true;
    }
    // If HW stripped SNAP 00:17:f2 leaving Ethernet II with EtherType 0x0800 and awdl_data head 03 04 + pad 00 00 + 86 dd
    if (len >= 22u && buf[12] == 0x08u && buf[13] == 0x00u &&
        buf[14] == 0x03u && buf[15] == 0x04u && buf[18] == 0x00u && buf[19] == 0x00u &&
        buf[20] == 0x86u && buf[21] == 0xddu) {
      const uint32_t payloadLen = len - 22u;
      if (14u + payloadLen > ethCap) return false;
      __builtin_memcpy(ethOut + 0, buf + 0, 12);
      ethOut[12] = buf[20];
      ethOut[13] = buf[21];
      if (payloadLen > 0u) __builtin_memcpy(ethOut + 14, buf + 22, payloadLen);
      ethLen = 14u + payloadLen;
      return true;
    }
  }
  return false;
}

// Pure-C++ helper: lock-free fast-path pre-filter used by piano_wifi_awdl_observe_dp_rx before taking
// gAwdlRadioLock. Rejects ordinary en0 (vdev=0) decap=2 Ethernet II frames without touching locks, while
// letting non-Ethernet (Raw=0 / NativeWifi=1 / 802.3=3) and AWDL-encapsulated Ethernet frames proceed to
// full BSSID (00:25:00:ff:94:73) + Apple AWDL LLC/Head validation.
inline bool awdlFastPathMayMatch(const uint8_t *frame, uint32_t length, uint32_t decap)
{
  if (!frame || length < 14u) return false;
  if (decap != 2u /* kRxDecapEthernet */) return true;
  const bool maybeAwdlSnap = (length >= 30u && isAwdlDataLlcAndHead(frame + 14u));
  const bool maybeAwdlStripped = (length >= 22u && frame[12] == 0x08u && frame[13] == 0x00u &&
                                  frame[14] == 0x03u && frame[15] == 0x04u);
  return maybeAwdlSnap || maybeAwdlStripped;
}

inline bool isAwdlMulticastEth(const uint8_t *eth, uint32_t len)
{
  return eth && len >= 14u && (eth[0] & 1u) != 0u;
}

// Heap-resident 64-slot TX queue for passing Ethernet II frames from Skywalk TX submit -> PianoWifi ladder thread.
struct DataTxSlot {
  uint8_t eth[PIANO_WIFI_AWDL_MAX_DATA_ETH_BYTES];
  uint32_t length = 0;
};

struct DataTxRing {
  static constexpr uint32_t kSlots = 64;
  DataTxSlot slots[kSlots]{};
  uint32_t head = 0, tail = 0, count = 0;

  bool push(const uint8_t *eth, uint32_t length)
  {
    if (!eth || length < 14u || length > PIANO_WIFI_AWDL_MAX_DATA_ETH_BYTES || count >= kSlots) return false;
    __builtin_memcpy(slots[tail].eth, eth, length);
    slots[tail].length = length;
    tail = (tail + 1u) % kSlots;
    ++count;
    return true;
  }

  bool peek(DataTxSlot &out) const
  {
    if (count == 0u) return false;
    out.length = slots[head].length;
    __builtin_memcpy(out.eth, slots[head].eth, out.length);
    return true;
  }

  bool consume()
  {
    if (count == 0u) return false;
    head = (head + 1u) % kSlots;
    --count;
    return true;
  }

  bool pop(DataTxSlot &out)
  {
    if (!peek(out)) return false;
    return consume();
  }
};

// Disjoint 16-bit WMI descId space for AWDL Data-over-WMI (0x07008):
//   0x0001..0x7fff -> WifiSta (bit 15 = 0)
//   0x8000..0xbfff -> AWDL PSF/MIF Action frames (bits 15:14 = 10)
//   0xc000..0xffff -> AWDL Data multi-slot pipeline (bits 15:14 = 11, bits 13:11 = slot 0..7, bits 10:0 = gen)
inline uint32_t makeDataWmiDescId(uint32_t slot, uint16_t gen)
{
  return 0xc000u | ((slot & 0x7u) << 11) | (uint32_t(gen) & 0x07ffu);
}

inline bool isDataWmiDescId(uint32_t descId)
{
  return (descId & 0xc000u) == 0xc000u;
}

inline uint32_t dataWmiDescSlot(uint32_t descId)
{
  return (descId >> 11) & 0x7u;
}

template <uint32_t N>
struct DataWmiPipeline {
  static_assert(N >= 1u && N <= 8u, "slot index fits in 3 bits of descId");
  struct Entry {
    uint8_t inFlight = 0;
    uint8_t kind = 0;       // 1=mcast, 2=unicast/NDP-conv
    uint16_t wireLen = 0;
    uint32_t descId = 0;
    uint64_t sentAt = 0;
  };
  Entry entries[N]{};
  uint32_t nextCursor = 0;

  void reset()
  {
    for (uint32_t i = 0; i < N; ++i) entries[i] = Entry{};
    nextCursor = 0u;
  }

  uint32_t activeCount() const
  {
    uint32_t n = 0u;
    for (uint32_t i = 0; i < N; ++i) n += entries[i].inFlight ? 1u : 0u;
    return n;
  }

  bool findFreeSlot(uint32_t &slotOut) const
  {
    for (uint32_t off = 0; off < N; ++off) {
      const uint32_t idx = (nextCursor + off) % N;
      if (!entries[idx].inFlight) {
        slotOut = idx;
        return true;
      }
    }
    return false;
  }

  bool markInFlight(uint32_t slot, uint32_t descId, uint32_t kind, uint32_t wireLen, uint64_t now)
  {
    if (slot >= N || entries[slot].inFlight) return false;
    entries[slot].inFlight = 1u;
    entries[slot].kind = static_cast<uint8_t>(kind);
    entries[slot].wireLen = static_cast<uint16_t>(wireLen);
    entries[slot].descId = descId & 0xffffu;
    entries[slot].sentAt = now;
    nextCursor = (slot + 1u) % N;
    return true;
  }

  bool complete(uint32_t descId, uint32_t &kindOut, uint32_t &wireLenOut)
  {
    const uint32_t d16 = descId & 0xffffu;
    if (!isDataWmiDescId(d16)) return false;
    const uint32_t slot = dataWmiDescSlot(d16);
    if (slot >= N || !entries[slot].inFlight || entries[slot].descId != d16) return false;
    kindOut = entries[slot].kind ? entries[slot].kind : 1u;
    wireLenOut = entries[slot].wireLen;
    entries[slot] = Entry{};
    return true;
  }

  uint32_t reclaimTimeouts(uint64_t now, uint32_t timeoutMs)
  {
    uint32_t reclaimed = 0u;
    for (uint32_t i = 0; i < N; ++i) {
      if (entries[i].inFlight && now >= entries[i].sentAt + timeoutMs) {
        entries[i] = Entry{};
        ++reclaimed;
      }
    }
    return reclaimed;
  }
};

}  // namespace erhai_awdl_radio
#endif  // __cplusplus

#endif  // PIANO_WIFI_AWDL_RADIO_H
